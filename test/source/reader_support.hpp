#ifndef PGNLIB_TEST_READER_SUPPORT_HPP
#define PGNLIB_TEST_READER_SUPPORT_HPP

// Shared helpers of the reader tests.  Expectations in the tests are counted by
// hand from spec/reader.md; the helpers here are independent of the reader (own
// whitespace and position definitions).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include "pgnlib/reader.hpp"

namespace rt
{

using namespace pgn;

inline auto const eio = std::make_error_code(std::errc::io_error);

struct unit_copy
{
    unit_kind kind;
    bool bom;
    bool truncated;
    position from;
    position begin;
    position end;
    evidence seen;
    std::string bytes;
    std::vector<event> events;
};

struct stop_copy
{
    stop_reason why;
    stop_site site;
    position resume;
    position at;
    std::optional<position> begin;
    std::string fragment;
    evidence seen;
    std::error_code ec;
};

struct outcome
{
    std::vector<unit_copy> units;
    stop_copy end;
};

inline auto copy_of(unit const& u) -> unit_copy
{
    return {u.kind,
            u.bom,
            u.events_truncated,
            u.from,
            u.begin,
            u.end,
            u.seen,
            std::string {u.bytes},
            std::vector<event> {u.events.begin(), u.events.end()}};
}
inline auto copy_of(stop const& s) -> stop_copy
{
    return {s.why,
            s.site,
            s.resume,
            s.at,
            s.begin,
            std::string {s.fragment},
            s.seen,
            s.ec};
}

// Reads at most `max_units` units (all by default) and the terminal stop that
// follows.
inline auto drain(record_stream& rs,
                  std::size_t max_units = static_cast<std::size_t>(-1))
    -> outcome
{
    outcome o;
    for (;;) {
        auto s = rs.next();
        if (auto* u = std::get_if<unit>(&s)) {
            o.units.push_back(copy_of(*u));
            if (o.units.size() == max_units) {
                o.end = {};
                return o;
            }
            continue;
        }
        o.end = copy_of(std::get<stop>(s));
        return o;
    }
}

// ── sources ──────────────────────────────────────────────────────────────
struct source_log
{
    std::size_t calls = 0;
    std::size_t bytes = 0;  // every byte returned, with or without an error
    std::size_t largest_request = 0;
    bool after_end = false;  // a call after the end of input or after an error
};

// Returns bytes from `data`; the size of call number k is `plan(k, requested)`
// (clamped to [1, requested]).  Optionally the call that returns the last byte
// also returns `ec`.
using call_plan =
    std::function<std::size_t(std::size_t call, std::size_t requested)>;

inline auto whole() -> call_plan
{
    return [](std::size_t, std::size_t requested) { return requested; };
}
inline auto fixed(std::size_t n) -> call_plan
{
    return [n](std::size_t, std::size_t requested)
    { return std::min(n, requested); };
}
inline auto seeded(std::uint64_t seed, std::size_t max_size) -> call_plan
{
    auto rng = std::make_shared<std::mt19937_64>(seed);
    return [rng, max_size](std::size_t, std::size_t requested)
    {
        return std::min(requested,
                        static_cast<std::size_t>((*rng)() % max_size) + 1);
    };
}

inline auto chunked(std::string const& data,
                    call_plan plan,
                    source_log& log,
                    std::error_code final_ec = {},
                    bool error_with_bytes = true) -> source_fn
{
    auto pos = std::make_shared<std::size_t>(0);
    auto ended = std::make_shared<bool>(false);
    return [&data,
            plan = std::move(plan),
            &log,
            pos,
            ended,
            final_ec,
            error_with_bytes](std::span<char> out) -> read_result
    {
        if (*ended)
            log.after_end = true;
        ++log.calls;
        log.largest_request = std::max(log.largest_request, out.size());
        auto const left = data.size() - *pos;
        if (left == 0) {
            *ended = true;
            return {0, final_ec};
        }
        auto n =
            std::min({std::max<std::size_t>(plan(log.calls - 1, out.size()), 1),
                      out.size(),
                      left});
        std::copy_n(data.data() + *pos, n, out.data());
        *pos += n;
        log.bytes += n;
        if (*pos == data.size() && final_ec && error_with_bytes) {
            *ended = true;
            return {n, final_ec};
        }
        return {n, {}};
    };
}

// One scripted call per element: the bytes, and an error returned together with
// them.
struct call_step
{
    std::string bytes;
    std::error_code ec;
    std::function<void()> on_call;  // runs inside the call
};

inline auto scripted(std::vector<call_step> steps, source_log& log) -> source_fn
{
    auto st = std::make_shared<std::vector<call_step>>(std::move(steps));
    auto idx = std::make_shared<std::size_t>(0);
    auto off = std::make_shared<std::size_t>(0);
    auto ended = std::make_shared<bool>(false);
    return [st, idx, off, ended, &log](std::span<char> out) -> read_result
    {
        if (*ended)
            log.after_end = true;
        ++log.calls;
        if (*idx == st->size()) {
            *ended = true;
            return {0, {}};
        }
        auto& step = (*st)[*idx];
        if (*off == 0 && step.on_call)
            step.on_call();
        auto const left = step.bytes.size() - *off;
        auto const n = std::min(left, out.size());
        std::copy_n(step.bytes.data() + *off, n, out.data());
        *off += n;
        log.bytes += n;
        if (*off == step.bytes.size()) {
            auto ec = step.ec;
            ++*idx;
            *off = 0;
            if (ec)
                *ended = true;
            return {n, ec};
        }
        return {n, {}};
    };
}

// ── independent definitions ───────────────────────────────────────────────
inline auto is_space(std::string_view s, std::size_t i) -> std::size_t
{
    // Length of the whitespace token at i (0 if none): SP, HT, VT, LF, or CR
    // LF.
    if (i >= s.size())
        return 0;
    if (s[i] == ' ' || s[i] == '\t' || s[i] == '\v' || s[i] == '\n')
        return 1;
    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n')
        return 2;
    return 0;
}

// Position of absolute offset `off` for data that starts at `start`.
inline auto position_at(std::string_view data, position start, std::size_t off)
    -> position
{
    position p = start;
    std::size_t i = 0;
    std::size_t const n = off - start.offset;
    if (start.offset == 0 && data.starts_with("\xEF\xBB\xBF") && n >= 3) {
        p.offset = 3;
        i = 3;
    }
    for (; i < n; ++i) {
        ++p.offset;
        if (data[i] == '\n') {
            ++p.line;
            p.column = 1;
        } else
            ++p.column;
    }
    return p;
}

inline auto to_crlf(std::string_view s) -> std::string
{
    std::string out;
    for (auto c : s) {
        if (c == '\n')
            out += '\r';
        out += c;
    }
    return out;
}

inline auto read_file(std::filesystem::path const& p) -> std::string
{
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

// A document: a name and its bytes.
struct doc
{
    std::string name;
    std::string text;
};

// Equal ignoring `seen` (the watermark depends on call sizes).
inline auto same_unit(unit_copy const& a, unit_copy const& b) -> bool
{
    auto eq = [](event const& x, event const& y)
    {
        return x.begin == y.begin && x.end == y.end && x.value == y.value
            && x.kind == y.kind;
    };
    return a.kind == b.kind && a.bom == b.bom && a.truncated == b.truncated
        && a.from == b.from && a.begin == b.begin && a.end == b.end
        && a.bytes == b.bytes && std::ranges::equal(a.events, b.events, eq);
}
inline auto same_stop(stop_copy const& a, stop_copy const& b) -> bool
{
    return a.why == b.why && a.site == b.site && a.resume == b.resume
        && a.at == b.at && a.begin == b.begin && a.fragment == b.fragment
        && a.ec == b.ec;
}
inline auto same_outcome(outcome const& a, outcome const& b) -> bool
{
    return a.units.size() == b.units.size()
        && std::equal(
               a.units.begin(), a.units.end(), b.units.begin(), same_unit)
        && same_stop(a.end, b.end);
}
inline auto same_prefix(outcome const& whole_run, outcome const& small) -> bool
{
    if (small.units.size() > whole_run.units.size())
        return false;
    return std::equal(small.units.begin(),
                      small.units.end(),
                      whole_run.units.begin(),
                      same_unit);
}

inline auto run(std::string const& data,
                stream_options o = {},
                call_plan plan = whole()) -> outcome
{
    source_log log;
    record_stream rs(chunked(data, std::move(plan), log), std::move(o));
    return drain(rs);
}

inline auto with_window(std::size_t w) -> stream_options
{
    stream_options o;
    o.window_bytes = w;
    return o;
}

}  // namespace rt

#endif  // PGNLIB_TEST_READER_SUPPORT_HPP
