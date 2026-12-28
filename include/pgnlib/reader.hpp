#ifndef PGNLIB_READER_HPP
#define PGNLIB_READER_HPP

// Bounded streaming reader: one declarative lexy grammar classifies the input
// into ordered *units* (games and strays) and their lexical events; a small
// adapter feeds that grammar a bounded byte window.  The adapter never
// classifies a PGN byte itself.  See spec/reader.md for the full contract.
//
// Syntax summary (details in spec/reader.md):
//   * whitespace: SP, HT, VT, LF, CRLF.  A lone CR, a form feed and NUL are not
//     whitespace.  A UTF-8 BOM is accepted at offset 0 only.
//   * a game is `tag_pair* movetext result`; tag pairs are optional, so `*`,
//     `1-0` and `1. e4 e5 1-0` are games.  Comments ({...}, ;...) and escape
//     lines (% at column one) may stand in the tag section and in movetext.
//   * a stray is a maximal run of comments / column-one escape lines that
//     belongs to no game.
//   * a rejected token ends the stream; there is no recovery.
//
// Bytes, not characters: encodings are never validated.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <variant>

#include "pgnlib/pgnlib_export.hpp"

namespace pgn
{

// A position in the source, in bytes.  `line` increments after LF (a CRLF is
// one terminator whose CR is a column byte).  A UTF-8 BOM at offset 0 takes
// three offsets and no columns.  "Column one" means `column == 1`.  Every
// field is a `size_t`: the reader never lets one wrap (see `read_result`).
struct position
{
    std::size_t offset = 0;
    std::size_t line = 1;
    std::size_t column = 1;

    friend constexpr bool operator==(position const&,
                                     position const&) = default;
};

// Result of one source call.  `n == 0 && !ec` is the end of the input (a
// source must block or retry rather than return a transient zero).  `n > 0 &&
// ec`: the n bytes are kept, then the stream fails with `ec`.  Preconditions:
// `out.size() >= 1`; `n <= out.size()`.  The callback must not throw.
//
// A source that returns fewer bytes than asked is legal, and a source that is
// fed by a producer waiting for the reader's output MUST do so: the callback is
// synchronous, so a call that waits for the full request blocks the reader (and
// cannot be cancelled) however the options are set.  It has to return the
// bytes it has at once (at least one), the end of the input, or an error.
// `stream_options::reparse` only decides how many EXTRA calls the reader makes
// once a call has returned bytes that could decide a unit: by default
// (`reparse_policy::amortized`) it may call the source again BEFORE it parses
// them, so the source must deliver, end or fail without waiting for the
// reader to publish a unit; `reparse_policy::immediate` makes no such call.
// Neither limits the size of an ordinary refill (`stream_options::read_bytes`)
// or shortens a call that waits for it.  See spec/reader.md, "Parse work and
// short reads".
//
// Representability: offsets, lines and columns are `size_t`.  Bytes that would
// make `start.offset`, `start.line` or `start.column` plus the bytes read
// exceed `SIZE_MAX` are never accepted: the call keeps the bytes that fit
// (only those enter `evidence::source_offset`) and the stream fails with
// `std::errc::value_too_large` (a source error), unless the same call returned
// its own `ec`: that error is kept, the clipping is not reported over it.  A
// stream that starts at `SIZE_MAX` can read no byte.
struct read_result
{
    std::size_t n = 0;
    std::error_code ec;
};
// One call per refill; no seek.
using source_fn = std::function<read_result(std::span<char> out)>;

// Source over a borrowed buffer / stream; the argument must outlive the source.
// The stream adapter calls `istream::read`, which does not return before the
// request is filled or the stream ends or fails: on a live stream (a pipe, a
// socket, a producer that waits for the reader) it can block for bytes beyond
// the ones that would decide a unit, and `stream_options::cancel` cannot
// interrupt it.  Such a producer needs its own `source_fn` that returns the
// bytes available.
// The stream adapter follows the stream state, not its exceptions: `eofbit` is
// the end of input (an enabled exception mask does not make it throw), `badbit`
// or `failbit` without `eofbit` is an error (`std::errc::io_error`).  It keeps
// exactly the bytes `istream::gcount()` reports for the failed call: those of
// earlier calls, and those a call that ended with `eofbit` read.  The bytes a
// stream buffer copied during a call that THROWS (from `underflow`, say) are
// kept only if the standard library reports them through `gcount()`; libstdc++
// does not, so a call that fails this way reports `n == 0` however many bytes it
// had copied.  A consumer that needs those bytes must supply its own source,
// which can return `{n, ec}`.
PGNLIB_EXPORT auto make_source(std::string_view input) -> source_fn;
PGNLIB_EXPORT auto make_source(std::istream& input) -> source_fn;

// Hard ceiling of `stream_options::max_nesting`: the grammar recurses once per
// variation level, so the depth is bounded to keep the native stack bounded.
inline constexpr std::size_t max_nesting_ceiling = 1024;

// Hard ceiling of `stream_options::window_bytes`: 2^32-1 (event offsets are 32
// bits), or a quarter of the address space where that is smaller, so that the
// sum or the doubling of two window-bounded sizes, and a window size as a
// `ptrdiff_t` or `streamsize`, never wrap.
inline constexpr std::size_t max_window_bytes =
    std::numeric_limits<std::size_t>::digits > 32
    ? std::size_t {0xFFFFFFFFU}
    : (std::numeric_limits<std::size_t>::max() >> 2);

// What the reader does after a parse attempt that needed bytes the window did
// not hold, once a source call has returned them (see spec/reader.md, "Parse
// work and short reads").  Both policies call the source synchronously: they
// bound the EXTRA calls made after bytes that could decide a unit are
// resident, not the length of any call, so neither lets a source wait for the
// reader's output (see `read_result`).
enum class reparse_policy : std::uint8_t
{
    // Bounded work.  An undecided unit is re-parsed at once only while the
    // parse work earned so far pays for it (4096 bytes plus 8 per byte
    // delivered); otherwise the source is called again, for at most the bytes
    // that would pay, before the grammar restarts.  The parse work of a unit
    // is linear in the bytes delivered however short the reads are.  Price: a
    // call may precede a parse of bytes that could already decide the unit, so
    // the source must not wait for that unit to be published.
    amortized,
    // Bounded extra calls.  Every call that delivers bytes is followed by a
    // parse of the resident bytes: once a call has returned the bytes that
    // decide a unit, no further call is made before the unit is published.  A
    // call can still deliver bytes beyond the deciding one (it asks for up to
    // `read_bytes` or the resident size), and it can block until it has them
    // unless the source returns what it has.  Price: no work bound; a source
    // that returns one byte per call makes the parse work of a unit quadratic
    // in its size (at most the window size per call).
    immediate,
};

struct stream_options
{
    // Where the first byte delivered by the source sits.  Resume a stream at
    // the `end` of a committed unit by passing that position (all three
    // fields) and a source positioned at `start.offset`.  A BOM is recognised
    // only if `start.offset == 0`.
    //
    // The reader cannot verify the source position or identity; that is the
    // consumer's job (spec/reader.md, "Resume, evidence, identity").  The
    // digest and end-of-input length it saves for a committed prefix must be
    // captured from the very bytes the committing invocation parsed, while
    // they are still stable, before the snapshot or lock is released.  The
    // resuming invocation must verify that digest, the watermark and the
    // end-of-input length against the current bytes before its first `next()`,
    // and keep the bytes STABLE from the first byte of that verification until
    // the stream is done (the terminal stop is returned or the stream is
    // destroyed).  The same open file handle gives no such guarantee, since a
    // write through another handle changes what this one reads.  Hold an
    // immutable snapshot (a private copy, a copy-on-write snapshot, an
    // immutable file) or exclude writers by a lock that every writer obeys;
    // an advisory lock does not stop a writer that ignores it, and a check
    // repeated after the parse can detect a change, not prevent it.  The file
    // may change BETWEEN invocations, subject to those checks.  A digest
    // recorded after such a change describes the new bytes and verifies
    // against them.  Bytes that change during an invocation give units that no
    // uninterrupted read of any one version of the source yields.
    position start {};
    // Cap on RESIDENT bytes, clamped to [1, max_window_bytes].  It bounds one
    // unit plus its look-ahead (see spec/reader.md for a sufficient size),
    // never the whitespace between units.  It bounds neither the total memory
    // (growth briefly holds two buffers) nor the read-ahead.
    std::size_t window_bytes = 16U << 20;
    // Minimum bytes requested per source call that follows an undecided
    // parse; such a refill asks for max(read_bytes, resident bytes) up to the
    // free window space.  (A call that only gathers bytes to pay for a re-parse
    // asks for no more than that needs; see `reparse`.)  It is a request, not a
    // wait: a source that returns fewer bytes is read again only as `reparse`
    // says, and a source that blocks for the full request blocks the reader.
    std::size_t read_bytes = 64U << 10;
    // See `reparse_policy`.
    reparse_policy reparse = reparse_policy::amortized;
    // Stored events per unit (16 bytes each, outside `window_bytes`).  A unit
    // with more events is still framed; it reports `events_truncated` and an
    // empty `events` span.
    std::size_t max_events = 1U << 20;
    // Variation nesting limit, clamped to [0, max_nesting_ceiling].  A game
    // nested deeper stops the stream with `nesting_exceeded`.
    std::size_t max_nesting = 256;
    // Polled before every source call, before every parse attempt and once at
    // every decision point.  True stops the stream with `cancelled`.  An
    // exception thrown by it leaves `next()` and is TERMINAL: the stream stores
    // it and every later `next()` rethrows it, with no poll and no I/O.  It
    // cannot interrupt a source call that blocks or a parse that runs: a
    // cancellation takes effect at the next poll, which is at most one call or
    // one attempt away.
    std::function<bool()> cancel;
};

enum class token : std::uint8_t
{
    esc,  // % line (column one); span excludes the line terminator
    semi,  // ; comment; span excludes the line terminator
    cmt,  // {comment}; span includes the braces
    tag,  // [Key "value"] as a whole; its trivia events come first, then tag,
          // key, val
    key,  // tag name
    val,  // tag value with its quotes, escapes undecoded
    num,  // move number: digits and adjacent periods; value = number.  A bare
          // period run (after whitespace, or alone) has value 0 and starts with
          // '.'; a number, zero included (`0`, `00.`), starts with a digit
    san,  // move symbol (with a !/? suffix), or the null move "--"
    nag,  // $n, value = n (0..255)
    open,  // (
    close,  // )
    res,  // result; value 0 = 1-0, 1 = 0-1, 2 = 1/2-1/2, 3 = *
};

// Offsets are relative to `unit::begin.offset`.
struct event
{
    std::uint32_t begin;
    std::uint32_t end;
    std::uint32_t value;
    token kind;
};
static_assert(sizeof(event) == 16);

// What a decision rested on.  `source_offset` is an ABSOLUTE EXCLUSIVE offset
// at the callback boundary: start.offset plus every byte the reader ACCEPTED
// from the calls, including bytes returned together with an error and the
// one-byte probe at a full window.  It is the number of bytes returned except
// where a call returned more than positions can represent (see `read_result`):
// the bytes cut there are not counted, so it never exceeds `SIZE_MAX`.
//
// Both fields are OBSERVATIONS at the moment the unit (or stop) was published,
// not facts the decision required: they depend on how the source chunks its
// bytes, and `eof` may be true or false for the same bytes, the same units and
// the same positions.  Under `reparse_policy::amortized` a call that gathers
// bytes to pay for a re-parse can reach the end of the input before the unit
// is published even though a larger read had already decided it.
//
// They are not the only chunk-dependent fields.  Only in runs that are
// fault-free (every call returns bytes, then `n == 0` with no error at the
// end), not cancelled (no `cancel` poll returns true) AND free of exceptions
// (no `source` or `cancel` call throws) does chunking leave
// alone the sequence of LOGICAL units (kind, bytes, events, positions) and the
// `why`, `site`, `resume`, `at`, `begin` and `fragment` of an `eof` or
// `malformed` stop.  `seen` and `stop::ec` stay observations even then.  With
// a source error that is not so: `stop::ec` records whether a call that
// reported the error was made, which depends on the call schedule, and so can
// the reason of the stop.  `)*` returned with an error in one call stops as
// `malformed` with `ec` set (the bytes and the error arrived together); `)`
// returned alone, with the error on a later call, stops as `malformed` with
// `ec` clear, because the reader rejects `)` without making that call.
// Cancellation depends on the call and poll schedule: the polls fall between
// calls and attempts, so a `cancel` that reads what the source has seen (the
// end of input, say) can fire under one chunking before a unit that another
// chunking publishes.
struct evidence
{
    std::size_t source_offset = 0;
    // The source had returned `n == 0 && !ec` (at `source_offset`) by the time
    // of publication.  False does not mean the input continues.
    bool eof = false;
};

// What a consumer persists with the rows a unit covers: the unit end it
// committed and its evidence.  Only `end` is a resume point.
struct commit_point
{
    position end;
    evidence seen;
};

enum class unit_kind : std::uint8_t
{
    game,
    stray
};

// Borrowed from the stream that returned it: `bytes` and `events` stay valid
// until the next call of `next()` on that stream, its destruction, or move
// assignment onto it; see `record_stream`.
struct unit
{
    unit_kind kind = unit_kind::game;
    // More than `max_events` events: `events` is empty, `kind` is still exact.
    bool events_truncated = false;
    // The gap starts with a BOM (only when `from.offset == 0`).
    bool bom = false;
    // End of the previous unit (`stream_options::start` first): the resume
    // point.
    position from;
    // [begin, end) are the unit bytes; [from, begin) is the gap (BOM and
    // whitespace), whose bytes are never delivered.
    position begin;
    position end;
    evidence seen;
    // Verbatim source bytes of [begin, end), interior whitespace included.
    std::string_view bytes;
    std::span<event const> events;
};

enum class stop_reason : std::uint8_t
{
    eof,
    // environment
    source_error,
    cancelled,
    // resource limits: the input may be valid PGN this reader will not hold
    window_exceeded,
    nesting_exceeded,
    // syntax: not PGN under spec/reader.md
    malformed
};

// Where the attempt stood.
enum class stop_site : std::uint8_t
{
    none,
    gap,
    unit,
    attachment
};

// Terminal.  Every later `next()` repeats it with no poll and no I/O.
struct stop
{
    stop_reason why = stop_reason::eof;
    stop_site site = stop_site::none;
    // End of the last PUBLISHED unit (`start` if none).  Not a commit.
    position resume;
    // Diagnostic anchor (see spec/reader.md for each reason).
    position at;
    // First non-whitespace byte of the attempted unit; absent if none was
    // located.
    std::optional<position> begin;
    // INCOMPLETE diagnostic bytes starting at `begin`: never an exact unit and
    // never a fallback row.  Borrowed: valid until the stream is destroyed or
    // another stream is move-assigned onto it.  A repeated `next()` returns the
    // latched stop and does not invalidate it.
    std::string_view fragment;
    evidence seen;
    // Non-zero iff a source error was latched, whatever `why` is.
    std::error_code ec;
};

using step = std::variant<unit, stop>;

class PGNLIB_EXPORT record_stream
{
  public:
    explicit record_stream(source_fn source, stream_options options = {});
    ~record_stream();
    record_stream(record_stream&&) noexcept;
    // Invalidates every view borrowed from the destination (see `next()`).
    record_stream& operator=(record_stream&&) noexcept;
    record_stream(record_stream const&) = delete;
    record_stream& operator=(record_stream const&) = delete;

    // The next unit, or the terminal stop.  The returned views of a unit die
    // at the next call.  An exception from `stream_options::cancel` (or an
    // allocation) leaves the stream terminal: later calls rethrow it.
    //
    // LIFETIME of borrowed views (`unit::bytes`, `unit::events`,
    // `stop::fragment`): they belong to the stream's implementation, not to the
    // `record_stream` object.  Unit views die at the next call of `next()`
    // (whatever it returns), when the stream is destroyed, or when another
    // stream is move-assigned onto it.  A `stop::fragment` dies only at the
    // last two: a repeated `next()` returns the latched stop without touching
    // it.  Move assignment `a = std::move(b)` ends every view taken from `a`
    // (the object lives on, its old implementation does not); views taken from
    // `b` stay valid and now belong to `a`, as they do after move construction.
    // A moved-from stream may only be destroyed or assigned to.
    [[nodiscard]] auto next() -> step;

  private:
    struct impl;
    std::unique_ptr<impl> impl_;
};

}  // namespace pgn

#endif  // PGNLIB_READER_HPP
