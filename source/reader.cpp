// The bounded streaming adapter of the lexy reader.  It runs the productions of
// reader_grammar.hpp on a growing byte window and relies on one fact about
// lexy: a parse is deterministic, so if no peek reached the end of the resident
// bytes before the first error, its outcome cannot change with more data.  See
// spec/reader.md.
//
// The adapter contains no PGN syntax.  Whitespace, units, comments and
// attachments are all grammar productions; the adapter only moves bytes, keeps
// the true source position of the window front (offset, line, column: counting
// bytes that left the window is bookkeeping, not classification), and decides
// what to do when a parse needs bytes the window lacks.
//
// An exception that leaves next() (the cancel callback, an allocation) ends the
// stream: the half-finished state of the attempt is never resumed.

#include <algorithm>
#include <cstring>
#include <exception>
#include <istream>
#include <limits>
#include <optional>
#include <string>

#include "pgnlib/reader.hpp"

#include <lexy/input/base.hpp>

#include "position.hpp"
#include "reader_grammar.hpp"

namespace pgn
{
namespace
{
using namespace reader_grammar;

constexpr auto npos = static_cast<std::size_t>(-1);

// ───────────────────── reader that records end-of-window peeks ─────────────
struct probe
{
    bool hit =
        false;  // some peek returned EOF (the window end, or the real end)
};

class eof_reader
{
  public:
    using encoding = lexy::default_encoding;
    using iterator = char const*;
    struct marker
    {
        iterator it;
        [[nodiscard]] auto position() const noexcept -> iterator { return it; }
    };
    eof_reader(iterator b, iterator e, probe* p) noexcept
        : cur_(b)
        , end_(e)
        , p_(p)
    {
    }
    [[nodiscard]] auto peek() const noexcept
    {
        if (cur_ == end_) {
            p_->hit = true;
            return encoding::eof();
        }
        return encoding::to_int_type(*cur_);
    }
    void bump() noexcept { ++cur_; }
    [[nodiscard]] auto position() const noexcept -> iterator { return cur_; }
    [[nodiscard]] auto current() const noexcept -> marker { return {cur_}; }
    void reset(marker m) noexcept { cur_ = m.it; }

  private:
    iterator cur_;
    iterator end_;
    probe* p_;
};

struct eof_input
{
    using encoding = lexy::default_encoding;
    using char_type = char;
    char const* b;
    char const* e;
    probe* p;
    [[nodiscard]] auto reader() const noexcept -> eof_reader
    {
        return {b, e, p};
    }
};

// Error sink: remembers the offset of the first error.  Every rule of the
// grammar rejects fatally (none recovers), so the first error is the only one.
struct first_error
{
    struct sink_t
    {
        using return_type = std::size_t;
        std::ptrdiff_t* pos = nullptr;
        char const* base = nullptr;
        std::size_t n = 0;
        template<typename Input, typename Reader, typename Tag>
        void operator()(lexy::error_context<Input> const&,
                        lexy::error<Reader, Tag> const& e)
        {
            if (n++ == 0)
                *pos = e.position() - base;
        }
        auto finish() && -> std::size_t { return n; }
    };
    std::ptrdiff_t* pos;
    char const* base;
    [[nodiscard]] auto sink() const -> sink_t { return sink_t {pos, base}; }
};

// ───────────────────────────── byte window ───────────────────────────────
class window
{
  public:
    explicit window(std::size_t cap)
        : cap_(cap)
    {
    }
    [[nodiscard]] auto front() const -> char const*
    {
        return buf_.get() + start_;
    }
    [[nodiscard]] auto front() -> char* { return buf_.get() + start_; }
    [[nodiscard]] auto size() const -> std::size_t { return end_ - start_; }
    [[nodiscard]] auto cap() const -> std::size_t { return cap_; }
    [[nodiscard]] auto view(std::size_t from, std::size_t to) const
        -> std::string_view
    {
        return {front() + from, to - from};
    }
    void drop(std::size_t n)
    {
        start_ += n;
        if (start_ == end_)
            start_ = end_ = 0;
    }
    // Room for n more bytes at the tail (size() + n <= cap_ is the caller's
    // contract).
    auto tail(std::size_t n) -> char*
    {
        if (end_ + n > alloc_) {
            auto const need = size() + n;
            if (need <= alloc_ && (start_ >= alloc_ / 4 || alloc_ >= cap_)) {
                std::memmove(buf_.get(), front(), size());
                end_ = size();
                start_ = 0;
            } else {
                auto const na = std::min(cap_, std::max(need, 2 * alloc_));
                std::unique_ptr<char[]> nb(new char[na]);  // not zero-filled
                if (size() != 0)
                    std::memcpy(nb.get(), front(), size());
                end_ = size();
                start_ = 0;
                buf_ = std::move(nb);
                alloc_ = na;
            }
        }
        return buf_.get() + end_;
    }
    void commit(std::size_t n) { end_ += n; }
    // Forget n bytes at window offset `at`; the bytes behind them move down.
    void erase(std::size_t at, std::size_t n)
    {
        auto const rest = size() - at - n;
        if (rest != 0)
            std::memmove(front() + at, front() + at + n, rest);
        end_ -= n;
        if (start_ == end_)
            start_ = end_ = 0;
    }

  private:
    std::unique_ptr<char[]> buf_;
    std::size_t alloc_ = 0;
    std::size_t start_ = 0;
    std::size_t end_ = 0;
    std::size_t cap_;
};

using detail::advance;

// Re-running the grammar after a short read: the grammar restarts at the unit
// start, so repeating it after every byte of a source that returns one byte per
// call would cost the square of the unit size.  Under
// `reparse_policy::amortized` a unit may spend `parse_credit_start` bytes of
// parse work plus `parse_credit_per_byte` for each byte delivered, the bytes
// already resident when its search begins included (`credit` starts at
// `parse_credit_start`, not at its multiple).  An attempt costs the bytes
// it can read (the resident bytes; behind an elided separator, the bytes after
// it).  An undecided attempt that credit does not pay waits for more bytes
// (source calls asking for no more than they take to pay, no parse) unless the
// input has ended, an error is latched or the window is full.  The first
// attempt of a unit is always paid for.  The policy bounds EXTRA calls made
// after a refill; it cannot shorten the refill itself.
constexpr std::size_t parse_credit_start = 4096;
constexpr std::size_t parse_credit_per_byte = 8;
// Bytes that pay for `deficit` credit: each byte earns `per_byte` and adds one
// to the cost of the attempt it waits for.
constexpr std::size_t parse_credit_net = parse_credit_per_byte - 1;

static_assert(max_window_bytes <= static_cast<std::size_t>(
                  std::numeric_limits<std::ptrdiff_t>::max() / 2));
static_assert(max_window_bytes <= static_cast<std::size_t>(
                  std::numeric_limits<std::streamsize>::max() / 2));
static_assert(max_window_bytes <= std::numeric_limits<std::uint32_t>::max());

enum class phase : std::uint8_t
{
    gap,  // no byte of a unit located yet
    unit,  // the unit is being parsed; its core is not accepted
    look_ahead,  // the core is accepted; attachments and the end are undecided
};

// What one run of a production told us.
struct attempt
{
    bool failed = false;
    bool hit = false;  // some peek reached the window end
    std::ptrdiff_t err = -1;  // window offset of the first error
};
}  // namespace

// ─────────────────────────────── the stream ───────────────────────────────
struct record_stream::impl
{
    impl(source_fn s, stream_options opt)
        : src(std::move(s))
        , o(std::move(opt))
        , win(clamp(o))
        , front(o.start)
        , from(o.start)
        , next_front(o.start)
    {
        ev.reserve(256);
        seen.source_offset = o.start.offset;
        // Positions advance by at most one offset, line and column per byte:
        // this many bytes keep all three representable.
        room = std::numeric_limits<std::size_t>::max()
            - std::max({o.start.offset, o.start.line, o.start.column});
    }

    static auto clamp(stream_options& o) -> std::size_t
    {
        o.window_bytes =
            std::clamp<std::size_t>(o.window_bytes, 1, max_window_bytes);
        o.read_bytes = std::max<std::size_t>(o.read_bytes, 1);
        o.max_nesting = std::min(o.max_nesting, max_nesting_ceiling);
        return o.window_bytes;
    }

    source_fn src;
    stream_options o;
    window win;
    position front;  // true position of the first resident byte
    position from;  // end of the last published unit
    position next_front;  // position of the window front once the published
                          // unit is released
    position end_pos;  // end position of the unit under construction (set when
                       // whitespace is elided)
    position
        hole_pos;  // position of the first byte behind the elided whitespace
    std::size_t hole = npos;  // window offset of the unit end behind which
                              // whitespace was elided
    std::size_t pending =
        0;  // window bytes of the published unit, released by the next call
    evidence seen;
    std::error_code io_ec;
    std::exception_ptr failure;  // an exception that left next(): terminal
    std::size_t credit = 0;  // parse work the unit under construction may spend
    std::size_t room = 0;  // bytes that may still be accepted from the source
    bool eof = false;
    bool io_failed = false;
    char probe_byte = 0;
    bool have_probe = false;
    bool bom = false;
    phase ph = phase::gap;
    head_kind ukind = head_kind::none;
    std::size_t core_end = npos;
    std::vector<event> ev;
    bool ovf = false;
    facts f;
    std::optional<stop> latched;

    // ── helpers ────────────────────────────────────────────────────────────
    [[nodiscard]] auto polled() const -> bool { return o.cancel && o.cancel(); }

    // Position of the resident byte at window offset `off`.
    [[nodiscard]] auto locate(std::size_t off) const -> position
    {
        if (hole != npos && off >= hole)
            return advance(hole_pos, win.view(hole, off));
        return advance(front, win.view(0, off));
    }

    [[nodiscard]] auto make_stop(stop_reason why, stop_site site) const -> stop
    {
        stop s;
        s.why = why;
        s.site = site;
        s.resume = from;
        s.at = front;
        s.seen = seen;
        s.ec = io_ec;
        return s;
    }
    // The stop for an attempt that stands in the current phase (no outcome was
    // decided).
    [[nodiscard]] auto phase_stop(stop_reason why) const -> stop
    {
        switch (ph) {
            case phase::gap:
                return make_stop(why, stop_site::gap);
            case phase::unit: {
                auto s = make_stop(why, stop_site::unit);
                s.begin = front;
                return s;
            }
            case phase::look_ahead:
                break;
        }
        auto s = make_stop(why, stop_site::attachment);
        s.begin = front;
        s.at = advance(front, win.view(0, core_end));
        return s;
    }
    // The stop of a full window: the resident bytes were all the grammar could
    // hold.
    [[nodiscard]] auto exceeded_stop(std::size_t opener) const -> stop
    {
        if (ph == phase::gap) {
            auto s = make_stop(stop_reason::window_exceeded, stop_site::gap);
            s.at = locate(win.size());
            return s;
        }
        if (ph == phase::unit) {
            auto s = make_stop(stop_reason::window_exceeded, stop_site::unit);
            s.begin = front;
            s.at = locate(win.size());
            s.fragment = win.view(0, win.size());
            return s;
        }
        auto s = make_stop(stop_reason::window_exceeded, stop_site::attachment);
        s.begin = front;
        s.at = opener != npos ? locate(opener) : locate(win.size());
        s.fragment = win.view(0, core_end);
        return s;
    }

    // Every outcome ends here: one final poll, then the stop is latched and
    // returned.
    auto conclude(stop s) -> step
    {
        if (s.why != stop_reason::canceled && polled()) {
            s.why = stop_reason::canceled;
            s.fragment = {};
        }
        latched = s;
        return s;
    }

    // One call of the source, with the cancellation poll in front of it.
    // Returns false when canceled (nothing was called).  Bytes returned
    // together with an error are kept.
    auto call_source(std::span<char> out, std::size_t& got) -> bool
    {
        if (polled())
            return false;
        auto r = src(out);
        if (r.n > out.size()) {  // contract violation: refuse the bytes, report
                                 // the error
            r = read_result {0,
                             std::make_error_code(std::errc::invalid_argument)};
        } else if (r.n > room) {  // the positions would wrap: keep what fits
            r.n = room;
            if (!r.ec)
                r.ec = std::make_error_code(std::errc::value_too_large);
        }
        room -= r.n;
        got += r.n;
        seen.source_offset += r.n;
        if (r.ec) {
            io_failed = true;
            io_ec = r.ec;
        } else if (r.n == 0) {
            eof = true;
            seen.eof = true;
        }
        return true;
    }

    // Reads into the free window space, at most `limit` bytes.  false:
    // canceled before the call.  `credit` grows with the bytes delivered.
    auto refill(std::size_t limit = npos) -> bool
    {
        auto const size = win.size();
        auto const want =
            std::min({win.cap() - size, std::max(o.read_bytes, size), limit});
        auto* dst = win.tail(want);
        std::size_t got = 0;
        if (have_probe) {  // a byte read ahead to test for the end of input at
                           // a full window
            *dst = probe_byte;
            have_probe = false;
            got = 1;
        }
        auto ok = true;
        if (got < want && !eof && !io_failed)
            ok = call_source({dst + got, want - got}, got);
        win.commit(got);
        earn(got);
        return ok;
    }

    void earn(std::size_t bytes)
    {
        constexpr auto top = std::numeric_limits<std::size_t>::max();
        auto const gain = bytes > top / parse_credit_per_byte
            ? top
            : bytes * parse_credit_per_byte;
        credit = credit > top - gain ? top : credit + gain;
    }
    // Bytes the next attempt reads: the resident ones, or, once the separator
    // behind the core is elided and only the opener probe runs, those behind
    // it.
    [[nodiscard]] auto cost(bool probing) const -> std::size_t
    {
        return probing ? win.size() - hole : win.size();
    }
    // One parse attempt reading `bytes` is about to run.
    void spend(std::size_t bytes) { credit -= std::min(credit, bytes); }

    // At a full window: one byte tells whether the input continues.  The byte
    // is never parsed in this attempt.  false: canceled before the call.
    auto probe_input() -> bool
    {
        if (have_probe || eof || io_failed)
            return true;
        std::size_t got = 0;
        if (!call_source({&probe_byte, 1}, got))
            return false;
        have_probe = got == 1;
        return true;
    }

    // ── productions ────────────────────────────────────────────────────────
    template<typename P>
    auto run(std::size_t off, facts& fct) -> attempt
    {
        probe pr;
        attempt a;
        auto const* b = win.front();
        state const s {
            &ev, b, o.max_events, o.max_nesting, &ovf, &fct, &pr.hit};
        auto const res =
            lexy::parse<P>(eof_input {b + off, b + win.size(), &pr},
                           s,
                           first_error {&a.err, b});
        a.failed = !res.is_success();
        a.hit = pr.hit;
        return a;
    }

    // Length of the whitespace the grammar accepts at `off` (a BOM first at
    // offset 0).
    auto whitespace(std::size_t off, bool first, bool& hit, bool& has_bom)
        -> std::size_t
    {
        probe pr;
        std::ptrdiff_t err = -1;
        facts fct;
        auto const* b = win.front();
        state const s {
            &ev, b, o.max_events, o.max_nesting, &ovf, &fct, &pr.hit};
        eof_input const in {b + off, b + win.size(), &pr};
        auto const* end = first
            ? lexy::parse<ws_run_first>(in, s, first_error {&err, b}).value()
            : lexy::parse<ws_run>(in, s, first_error {&err, b}).value();
        hit = pr.hit;
        has_bom = fct.bom;
        return static_cast<std::size_t>(end - (b + off));
    }

    auto run_unit() -> attempt
    {
        f = {};
        ev.clear();
        ovf = false;
        return front.column == 1 ? run<unit_t<true>>(0, f)
                                 : run<unit_t<false>>(0, f);
    }

    // The attachment look-ahead behind elided whitespace.
    auto run_opener(facts& pf) -> attempt
    {
        auto const col_one = hole_pos.column == 1;
        if (ukind == head_kind::stray)
            return col_one ? run<opener_probe<true, true>>(hole, pf)
                           : run<opener_probe<true, false>>(hole, pf);
        return run<opener_probe<false, false>>(hole, pf);
    }

    // Look-ahead whitespace behind the unit end does not fit: forget what the
    // grammar accepts there (its position is accounted for).  false: nothing to
    // forget.
    auto elide() -> bool
    {
        auto const at =
            hole != npos ? hole : static_cast<std::size_t>(f.content_end);
        bool hit = false;
        bool has_bom = false;
        auto const n = whitespace(at, /*first=*/false, hit, has_bom);
        if (n == 0)
            return false;
        spend(win.size() - at);  // the scan above read the bytes behind `at`
        if (hole == npos) {
            end_pos = advance(front, win.view(0, at));
            hole_pos = end_pos;
            hole = at;
        }
        hole_pos = advance(hole_pos, win.view(at, at + n));
        win.erase(at, n);
        return true;
    }

    // ── the steps of next() ────────────────────────────────────────────────
    auto release_previous() -> void
    {
        if (pending != 0) {
            win.drop(pending);
            pending = 0;
        }
        front = next_front;
        hole = npos;
    }

    // What a visible opener behind an elided separator means: a limit, unless a
    // latched source error outranks it (the attachment cannot be parsed either
    // way, but the environment failed first).
    auto opener_stop(std::ptrdiff_t opener) -> stop
    {
        if (io_failed)
            return phase_stop(stop_reason::source_error);
        return exceeded_stop(static_cast<std::size_t>(opener));
    }

    // Whitespace before a unit (and a BOM at offset 0) is released as the
    // grammar recognizes it. Returns the terminal step when the stream must
    // stop.
    auto gap() -> std::optional<step>
    {
        ph = phase::gap;
        for (;;) {
            if (polled())
                return conclude(phase_stop(stop_reason::canceled));
            if (win.size() == 0 && !eof) {
                if (io_failed)
                    return conclude(phase_stop(stop_reason::source_error));
                if (!refill())
                    return conclude(phase_stop(stop_reason::canceled));
                continue;
            }
            bool hit = false;
            bool has_bom = false;
            auto const n = whitespace(0, front.offset == 0, hit, has_bom);
            if (!hit || eof) {
                bom = bom || has_bom;
                front = advance(front, win.view(0, n));
                win.drop(n);
                return std::nullopt;
            }
            if (n > 0) {  // whitespace, and the grammar wants to look further:
                          // what it accepted is final
                bom = bom || has_bom;
                front = advance(front, win.view(0, n));
                win.drop(n);
                continue;
            }
            // Nothing releasable and the grammar needs more bytes (a BOM or
            // CRLF cut by the window end).
            if (io_failed)
                return conclude(phase_stop(stop_reason::source_error));
            if (win.size() >= win.cap()) {
                if (!probe_input())
                    return conclude(phase_stop(stop_reason::canceled));
                if (eof)
                    continue;  // the next attempt is final
                if (io_failed)
                    return conclude(phase_stop(stop_reason::source_error));
                return conclude(exceeded_stop(npos));
            }
            if (!refill())
                return conclude(phase_stop(stop_reason::canceled));
        }
    }

    auto publish(std::size_t end) -> step
    {
        unit u;
        u.kind = ukind == head_kind::game ? unit_kind::game : unit_kind::stray;
        u.events_truncated = ovf;
        u.bom = bom;
        u.from = from;
        u.begin = front;
        u.end = hole != npos ? end_pos : advance(front, win.view(0, end));
        u.seen = seen;
        u.bytes = win.view(0, end);
        if (!ovf)
            u.events = {ev.data(), ev.size()};
        if (polled()) {  // the outcome is decided but unpublished
            auto s = make_stop(stop_reason::canceled, stop_site::unit);
            s.begin = front;
            s.at = u.end;
            latched = s;
            return s;
        }
        pending = end;
        next_front = hole != npos ? hole_pos : u.end;
        from = u.end;
        return u;
    }

    auto malformed(attempt const& a) -> step
    {
        auto const err =
            static_cast<std::size_t>(std::max<std::ptrdiff_t>(a.err, 0));
        if (f.nesting_at >= 0) {
            auto const at = static_cast<std::size_t>(f.nesting_at);
            auto s = make_stop(stop_reason::nesting_exceeded, stop_site::unit);
            s.begin = front;
            s.at = locate(at);
            s.fragment = win.view(0, at);
            return conclude(s);
        }
        auto s = make_stop(
            stop_reason::malformed,
            f.core_end >= 0 ? stop_site::attachment : stop_site::unit);
        s.begin = front;
        s.at = locate(err);
        s.fragment = win.view(0, err);
        return conclude(s);
    }

    auto unit_step() -> step
    {
        // With no resident byte no unit byte was located: the end of input.
        ph = win.size() == 0 ? phase::gap : phase::unit;
        core_end = npos;
        ukind = head_kind::none;
        // The allowance is `parse_credit_start` itself (not per byte), plus
        // what the bytes already resident were delivered for.
        credit = parse_credit_start;
        earn(win.size());
        bool probing = false;  // the unit parse is complete up to `hole`; only
                               // the opener probe runs
        for (;;) {
            if (polled())
                return conclude(phase_stop(stop_reason::canceled));
            facts pf;
            attempt a;
            spend(cost(probing));
            if (probing) {
                a = run_opener(pf);
            } else {
                a = run_unit();
                if (f.kind != head_kind::none)
                    ukind = f.kind;
                // The core is accepted only if no peek that decided it reached
                // the window end: `1-0` may still become the symbol `1-0x`.
                if (f.core_end >= 0 && !f.core_provisional) {
                    core_end = static_cast<std::size_t>(f.core_end);
                    ph = phase::look_ahead;
                }
            }
            if (!a.hit || eof) {  // final
                if (probing) {
                    if (pf.opener_at
                        >= 0)  // an attachment follows the elided separator
                        return conclude(opener_stop(pf.opener_at));
                    return publish(hole);
                }
                if (a.failed)
                    return malformed(a);
                if (f.kind == head_kind::none) {  // end of input
                    auto s = make_stop(stop_reason::eof, stop_site::none);
                    return conclude(s);
                }
                return publish(static_cast<std::size_t>(f.content_end));
            }
            // Undecided: the grammar needs bytes the window does not hold.
            if (probing && pf.opener_at >= 0)  // final: the opener is resident
                return conclude(opener_stop(pf.opener_at));
            if (io_failed)
                return conclude(phase_stop(stop_reason::source_error));
            if (win.size() >= win.cap()) {
                if (core_end != npos && !a.failed
                    && (!probing || pf.opener_at < 0))
                {
                    if (polled())  // the elision parse is a parse attempt
                        return conclude(phase_stop(stop_reason::canceled));
                    if (elide()) {
                        probing = true;
                        continue;
                    }
                }
                if (!probe_input())
                    return conclude(phase_stop(stop_reason::canceled));
                if (eof)
                    continue;  // the next attempt is final
                if (io_failed)
                    return conclude(phase_stop(stop_reason::source_error));
                return conclude(exceeded_stop(npos));
            }
            if (!refill())
                return conclude(phase_stop(stop_reason::canceled));
            // A short read: gather the bytes that pay for the next attempt
            // before the grammar restarts, unless the parse work earned so far
            // already does.  No more than they take is asked for.
            while (o.reparse == reparse_policy::amortized && !eof && !io_failed
                   && win.size() < win.cap() && credit < cost(probing))
            {
                auto const deficit = cost(probing) - credit;
                if (!refill((deficit + parse_credit_net - 1)
                            / parse_credit_net))
                    return conclude(phase_stop(stop_reason::canceled));
            }
        }
    }

    auto next() -> step
    {
        if (latched)
            return *latched;
        if (failure)
            std::rethrow_exception(failure);
        try {
            release_previous();
            bom = false;
            if (auto s = gap())
                return *s;
            return unit_step();
        } catch (...) {
            failure = std::current_exception();
            throw;
        }
    }
};

record_stream::record_stream(source_fn source, stream_options options)
    : impl_(std::make_unique<impl>(std::move(source), std::move(options)))
{
}
record_stream::~record_stream() = default;
record_stream::record_stream(record_stream&&) noexcept = default;
record_stream& record_stream::operator=(record_stream&&) noexcept = default;

auto record_stream::next() -> step
{
    return impl_->next();
}

auto make_source(std::string_view input) -> source_fn
{
    return [input](std::span<char> out) mutable
    {
        auto const n = std::min(out.size(), input.size());
        if (n != 0) {  // an empty view may hold a null pointer
            std::memcpy(out.data(), input.data(), n);
            input.remove_prefix(n);
        }
        return read_result {n, {}};
    };
}

// The stream's state is the report: an exception mask must not turn the
// ordinary short final read into a throw, and a failed stream is never the end
// of input.  `gcount()` survives an exception thrown by the final setstate, but
// not one thrown inside `sgetn` by the stream buffer: the standard library sets
// it only when `sgetn` returns, so the bytes that call had copied are lost.
auto make_source(std::istream& input) -> source_fn
{
    return [&input](std::span<char> out) -> read_result
    {
        using io = std::ios_base;
        auto const failed = [](std::size_t n)
        { return read_result {n, std::make_error_code(std::errc::io_error)}; };
        auto state = input.rdstate();
        if ((state & io::badbit) != io::goodbit)
            return failed(0);
        if ((state & io::eofbit) != io::goodbit)  // an earlier short read
            return {0, {}};  // reached the end
        if ((state & io::failbit) != io::goodbit)
            return failed(0);
        auto threw = false;
        try {
            input.read(out.data(), static_cast<std::streamsize>(out.size()));
        } catch (...) {
            threw = true;  // the stream state says what happened
        }
        auto const n = static_cast<std::size_t>(input.gcount());
        state = input.rdstate();
        if ((state & io::badbit) != io::goodbit)
            return failed(n);
        auto const ended = (state & io::eofbit) != io::goodbit;
        auto const failbit = (state & io::failbit) != io::goodbit;
        if ((failbit && !ended) || (threw && !ended && !failbit)
            || (n == 0 && !ended))
            return failed(n);
        return {n, {}};
    };
}

}  // namespace pgn
