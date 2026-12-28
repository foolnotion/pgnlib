#ifndef PGNLIB_READER_HPP
#define PGNLIB_READER_HPP

// Bounded streaming reader: one lexy grammar classifies the input into ordered
// units (games and strays) with their lexical events, over a bounded byte
// window.  The syntax, the limits and every contract below are specified in
// spec/reader.md.  A rejected token ends the stream; there is no recovery.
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
// one terminator).  A UTF-8 BOM at offset 0 takes three offsets and no columns.
// Every field is a `size_t` and never wraps (see `read_result`).
struct position
{
    std::size_t offset = 0;
    std::size_t line = 1;
    std::size_t column = 1;

    friend constexpr bool operator==(position const&,
                                     position const&) = default;
};

// Result of one source call.  `n == 0 && !ec` is the end of the input.  `n > 0
// && ec`: the n bytes are kept, then the stream fails with `ec`.
// Preconditions: `out.size() >= 1`; `n <= out.size()`.  The callback must not
// throw.
//
// BLOCKING: the callback is synchronous and `stream_options::cancel` cannot
// interrupt it.  A source fed by a producer that waits for the reader's output
// MUST return the bytes it has at once (at least one), the end of the input, or
// an error, never wait for the whole request or for a unit to be published:
// that wait blocks the reader.  A source that does not depend on the reader may
// wait for its full request (the `istream` adapter does), at the cost of a
// later `cancel`.  A transient zero is not allowed.
// `stream_options::reparse` only decides how many EXTRA calls follow bytes that
// could decide a unit: under `reparse_policy::amortized` the reader may call
// again BEFORE it parses them, so the source must deliver, end or fail without
// waiting for that unit to be published; `reparse_policy::immediate` makes no
// such call.  Neither limits the size of an ordinary refill
// (`stream_options::read_bytes`) or shortens a call that waits for it
// (spec/reader.md, "Parse work and short reads").
//
// Representability: bytes that would push `start.offset`, `start.line` or
// `start.column` plus the bytes read past `SIZE_MAX` are not accepted.  The
// call keeps the bytes that fit and the stream fails with
// `std::errc::value_too_large`, unless the call returned its own `ec`, which
// is kept instead.
struct read_result
{
    std::size_t n = 0;
    std::error_code ec;
};
// One call per refill; no seek.
using source_fn = std::function<read_result(std::span<char> out)>;

// Sources over a borrowed buffer or stream; the argument must outlive the
// source.  The stream adapter calls `istream::read`, which does not return
// before the request is filled or the stream ends or fails: on a live stream
// it can block for bytes beyond the ones that decide a unit, and `cancel`
// cannot interrupt it.  A producer that waits for the reader needs its own
// `source_fn`.  The adapter follows the stream state, not its exceptions:
// `eofbit` is the end of input, `badbit` or `failbit` without `eofbit` is
// `std::errc::io_error`, and the bytes kept are those `gcount()` reports
// (libstdc++ reports none for a call that throws; spec/reader.md, "Terminal
// path").
PGNLIB_EXPORT auto make_source(std::string_view input) -> source_fn;
PGNLIB_EXPORT auto make_source(std::istream& input) -> source_fn;

// Hard ceiling of `stream_options::max_nesting`: the grammar recurses once per
// variation level, so the native stack stays bounded.
inline constexpr std::size_t max_nesting_ceiling = 1024;

// Hard ceiling of `stream_options::window_bytes`: 2^32-1 (event offsets are 32
// bits), or a quarter of the address space where that is smaller.
inline constexpr std::size_t max_window_bytes =
    std::numeric_limits<std::size_t>::digits > 32
    ? std::size_t {0xFFFFFFFFU}
    : (std::numeric_limits<std::size_t>::max() >> 2);

// What the reader does after a parse attempt that needed bytes the window did
// not hold, once a source call has returned them.  Both policies call the
// source synchronously (see `read_result`).
enum class reparse_policy : std::uint8_t
{
    // Bounded work: an undecided unit is re-parsed at once only while the
    // parse work earned so far pays for it, otherwise the source is called
    // again first.  The parse work of a unit is linear in the bytes delivered.
    // Price: a call may precede a parse of bytes that could already decide the
    // unit, so the source must not wait for that unit to be published.
    amortized,
    // Every call that delivers bytes is followed by a parse of the resident
    // bytes.  Price: no work bound; a source that returns one byte per call
    // makes the parse work of a unit quadratic in its size.
    immediate,
};

struct stream_options
{
    // Where the first byte delivered by the source sits.  Resume a stream at
    // the `end` of a committed unit by passing that position (all three
    // fields) and a source positioned at `start.offset`.  A BOM is accepted
    // only if `start.offset == 0`.
    //
    // The reader cannot verify the source position or identity.  A consumer
    // must capture the digest of a committed prefix, and the input length if a
    // committed unit recorded `seen.eof == true`, from the bytes the committing
    // invocation parsed, BEFORE it releases that snapshot or lock; a digest
    // taken after the file changed verifies the wrong bytes.  The resuming
    // invocation must verify that digest and the watermark before its first
    // `next()`, and also that the input length equals the watermark at that
    // `eof` if a committed unit recorded one (otherwise bytes may legitimately
    // follow the prefix), holding its own snapshot FROM THE START of that
    // verification until the stream is done, so the bytes verified are the
    // bytes parsed (spec/reader.md, "Resume, evidence, identity").
    position start {};
    // Cap on RESIDENT bytes, clamped to [1, max_window_bytes].  It bounds one
    // unit plus its look-ahead, never the whitespace between units, the total
    // memory or the read-ahead.  A unit that does not fit stops the stream
    // with `window_exceeded`.
    std::size_t window_bytes = 16U << 20;
    // Minimum bytes requested per refill after an undecided parse.  A request,
    // not a wait: a source that blocks for the full request blocks the reader.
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
    // Polled before every source call, before every parse attempt and at every
    // decision point.  True stops the stream with `canceled`.  An exception
    // thrown by it leaves `next()` and is TERMINAL: every later `next()`
    // rethrows it, with no poll and no I/O.  It cannot interrupt a source call
    // that blocks or a parse that runs.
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

// What a decision rested on.  `source_offset` is an ABSOLUTE EXCLUSIVE offset:
// start.offset plus every byte the reader accepted from the source, including
// bytes returned with an error (never above `SIZE_MAX`).  Both fields are
// OBSERVATIONS at the moment of publication, not facts the decision required:
// they depend on how the source chunks its bytes.  Only in fault-free,
// not canceled, exception-free runs is the sequence of logical units, and the
// `why`, `site`, `resume`, `at`, `begin` and `fragment` of an `eof` or
// `malformed` stop, independent of chunking; with a source error or a
// cancellation, even the reason of a stop can depend on the call schedule
// (spec/reader.md, "Resume, evidence, identity").
struct evidence
{
    std::size_t source_offset = 0;
    // The source had returned `n == 0 && !ec` by the time of publication.
    // False does not mean the input continues.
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
    canceled,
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
    // Diagnostic anchor (spec/reader.md gives it for each reason).
    position at;
    // First non-whitespace byte of the attempted unit; absent if none was
    // located.
    std::optional<position> begin;
    // INCOMPLETE diagnostic bytes starting at `begin`: never an exact unit and
    // never a fallback row.  Borrowed: valid until the stream is destroyed or
    // another stream is move-assigned onto it; a repeated `next()` does not
    // invalidate it.
    std::string_view fragment;
    evidence seen;
    // Non-zero exactly when a source error was latched, whatever `why` is.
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

    // The next unit, or the terminal stop.  An exception from
    // `stream_options::cancel` (or an allocation) leaves the stream terminal:
    // later calls rethrow it.
    //
    // LIFETIME: `unit::bytes`, `unit::events` and `stop::fragment` belong to
    // the stream's implementation, not to the `record_stream` object.  Unit
    // views die at the next call of `next()` (whatever it returns), when the
    // stream is destroyed, or when another stream is move-assigned onto it; a
    // `stop::fragment` dies only at the last two.  Move assignment
    // `a = std::move(b)` ends every view taken from `a`; views taken from `b`
    // stay valid and now belong to `a`, as after move construction.  A
    // moved-from stream may only be destroyed or assigned to.
    [[nodiscard]] auto next() -> step;

  private:
    struct impl;
    std::unique_ptr<impl> impl_;
};

}  // namespace pgn

#endif  // PGNLIB_READER_HPP
