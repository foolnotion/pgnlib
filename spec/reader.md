# Streaming reader

`pgn::record_stream` (`pgnlib/reader.hpp`) reads PGN from a byte source through a **bounded window**
and yields ordered **units** (games and strays) with their lexical **events**. `pgn::build_game`
(`pgnlib/tree.hpp`) optionally turns the events of one game unit into an owning `pgn::game`.

It is additive: `parse_file`, `parse_string` and `game_stream` are unchanged and keep their own
behavior. The reader has **no recovery**: the first rejected unit ends the stream.

## Design

* **One declarative lexy grammar** (`source/reader_grammar.hpp`) classifies everything: whitespace,
  games, tagless games, comments, escape lines, attachments, tokens. A unit is one parse of the
  production `unit_t<ColOne>`; it appends events to one vector and reports a few facts (kind, end
  of the core, end of the last item).
* **The adapter** (`source/reader.cpp`) contains no PGN syntax. It owns a byte window, runs the
  productions on it, keeps the true source position of the window front (offset, line, column —
  bookkeeping of released bytes, never classification), and decides what to do when a parse needs
  bytes the window lacks. The tree builder (`source/tree.cpp`) only reads events.
* **Finality.** lexy parses are deterministic. If no peek reached the end of the resident bytes,
  the outcome cannot change with more bytes; otherwise it is provisional, more bytes are read and
  the production is re-run from the unit start. The window therefore never needs a decision the
  grammar did not make. A decision is also final if the end of the resident bytes is the proven end
  of input.
* **Fatal rejection.** No rule of the grammar recovers from an error (no `dsl::try_`, no
  `dsl::integer`, whose overflow reports an error and goes on). A rejected token ends the parse at
  its anchor, so a later I/O failure cannot mask it. Numbers are bounded by the grammar.

## Syntax

Standard first; extensions are marked **[ext]**.

| Token | Rule |
|---|---|
| whitespace | SP, HT, LF, CRLF; VT **[ext]**. A lone CR, a form feed and NUL are not whitespace. |
| symbol | a letter or digit, then `A-Za-z0-9_+#=:-`, maximal. Classified as a whole, never split. |
| move number | a digit-only symbol whose value is at most 2147483647 (`int`, as pgnlib's eager parser), with adjacent periods (`12`, `12.`, `12...`). The spelling is free: `0000000001` is 1 and any number of leading zeros is accepted; `0`, `00.` are the number 0. A larger value is one rejected symbol, anchored at its first byte (`2147483648`, `10000000000`). A period run after whitespace, or alone, is a separate `num` event with value 0 **[ext]**; it starts with `.`, a number with a digit, which is how the two zero-valued events are told apart. |
| result | exactly `1-0`, `0-1`, `1/2-1/2`, `*`. The first three end at the first non-symbol byte, so a following symbol character makes one rejected symbol, anchored at its first byte (`1/2-1/2x`, `1/2-1/21-0`, `1-0e4`); `*` is self-terminating, as is every non-symbol byte that follows (`1-0*` and `1/2-1/2*` are two games, `1/2-1/2{c}` is a draw with an attached comment). |
| move | a letter-led symbol, with an optional final `!`, `?`, `!!`, `!?`, `?!`, `??`; or `--` **[ext]**. Shape is checked, never legality. |
| any other symbol | one rejected symbol, anchored at its first byte (`1e4`, `0-0`, `1-0e4`, `1-0-`). |
| NAG | `$` and decimal digits ending at the first non-digit; value 0..255; leading zeros accepted. `$1e5` is `$1` then `e5`. `$256` and a bare `$` are rejected at the `$`. |
| comments | `{...}` (no nesting), `;` to the end of the line. |
| escape | `%` **at column one** (position-true; see below), to the end of the line. A `%` anywhere else is a rejected byte. |
| tag pair | `[name "value"]`, trivia allowed between its tokens. A name is `[A-Za-z0-9_]+` and a whole symbol (`A-B` is rejected at `A`); a leading `_` is **[ext]**. A value allows `\"` and `\\` only and no raw line break. |

Bytes are never validated as an encoding.

### Games and strays

* A **game** is `tag_pair* movetext result`. The tag section may be empty and the movetext may be
  empty: `*`, `1-0`, `1. e4 e5 1-0` and `[A "x"]⏎⏎*` are games. A game starts at the first
  non-whitespace byte that is not trivia: `[`, a symbol start, `$`, `(`, `*` or `--`. `.`, `)`, `]`,
  `<`, `>`, `"`, a mid-line `%` and a lone CR never start a game.
* A **stray** is a maximal run of comments and column-one escape lines that belongs to no game.
* **Ownership.** A `{}` or `;` comment after a result belongs to that game across any whitespace,
  blank lines included. A column-one `%` line after a result starts a stray, which owns the
  comments after it. A comment before the first game, or after a stray, is a stray: `{intro}⏎1. e4 *`
  is a stray and a tagless game. A header-only game followed by another header is one game with
  two tags. A stray run is one unit.
* Events are **lexical**: a leading `$1` or `(` with no owning move is accepted. The tree builder
  rejects it (`orphan_nag`, `orphan_variation`).

### Column context

"Column one" is a fact about the true source position (`column == 1`), never inferred from the
window. A BOM at offset 0 takes three offsets and no columns, so the byte after it is column one.
The grammar receives the column at every production entry (`ColOne`), tracks the line breaks it
consumes itself, and recognizes `%` only right after a line break or at an entry in column one. A
small window therefore never classifies differently from a large one.

## Units, bytes, ownership

Whitespace is never a unit or an event. Every input byte lies in a **gap** (BOM and whitespace,
never delivered), in a **unit**, or in the unpublished tail after a stop.

A unit's `bytes` are the exact slice `[begin, end)`, interior whitespace included. A game ends at
its result or at the end of the last attached comment; a stray ends at the end of its last item.
The **core** is what the head production accepted (a game through its result, a stray's first
item); an **attachment** is a further comment (game or stray) or column-one `%` line (stray only)
after a separator of whitespace.

A unit above `max_events` is still framed (`events_truncated`, `events` empty, `kind` exact). A
**stop** is anything else: its extent is unknown, nothing is published, and its `fragment` is an
explicitly incomplete diagnostic that is never a fallback row.

`events`: `tag` spans the pair and is followed by `key` and `val` (quotes included, escapes
undecoded); trivia inside a pair comes first, in pgnlib's completion order. `num.value` is the
integer (0 for a bare period run and for an explicit zero; the span's first byte tells them apart),
`nag.value` the NAG, `res.value` 0/1/2/3 for `1-0`/`0-1`/draw/`*`.
Offsets are relative to `unit.begin.offset`.

## Window, release, limits

`window_bytes` counts **resident** bytes. It bounds neither total memory (growth briefly holds two
buffers), nor read-ahead; `evidence::source_offset` is the only exact account. `max_events` bounds
stored events outside the window.

**Representability.** `window_bytes` is clamped to `[1, max_window_bytes]`: 2^32-1 (event offsets
are 32 bits), or a quarter of the address space where that is smaller (32-bit `size_t`). Below that
ceiling the sum of two window-bounded sizes, the doubling of the buffer, and the window as a
`ptrdiff_t` or `streamsize` cannot wrap, so none of that arithmetic is checked. Absolute positions
are `size_t`: the reader accepts at most `SIZE_MAX - max(start.offset, start.line, start.column)`
source bytes (each byte advances the offset, and at most the line and the column, by one). A call
that returns more is cut to what fits and latched as a source error with `std::errc::value_too_large`
(`stop::ec`), like any other error that arrives with bytes: a decision the kept bytes allow still
outranks it. If the same call returned its own error, that error is kept and the clipping is not
reported over it (the bytes are cut all the same). The cut bytes are not counted in
`seen.source_offset`: the watermark is the bytes the reader **accepted**, which are the bytes
returned except for such a cut (a callback that returns
three bytes where two fit is counted as two, so the watermark never exceeds `SIZE_MAX`; the unit's
`end` is the resume cursor either way). A source that ends exactly at the limit is a clean `eof`, and
`start.offset == SIZE_MAX` can read no byte. The bound is conservative for lines and columns (a
line needs a line feed to advance), never lax.

**Parse work and short reads.** The grammar restarts at the unit start, so an undecided parse is
repeated when bytes arrive. One attempt reads at most its **cost**: the resident bytes, or, behind an
elided separator (see Release), the bytes after it (the core is not read again). Work and latency
pull against each other, so `stream_options::reparse` (`reparse_policy`) lets the consumer choose
which bound it gets:

* `amortized` (the default) bounds the **work**. A unit's credit starts at `4096` plus `8` for every
  byte already resident when its search begins (so its first attempt is always paid for) and grows
  by `8` for every byte delivered; an attempt spends its cost, and so does the scan that elides a
  separator. An undecided attempt that the credit does not pay waits: after the usual refill the
  reader calls the source again, each call preceded by a cancel poll, asking for **no more than
  `ceil((cost - credit) / 7)` bytes** (each byte earns 8 and adds 1 to the cost), until the credit
  suffices, the input has ended, an error is latched or the window is full; then it parses. The
  attempts the credit does not pay are those at a full window and at the end of the input or after an
  error, and each reads at most the resident bytes (behind an elided separator: the bytes delivered
  since it was elided), so the grammar reads about `4096 + 8 (R + D) + 2 D + 2 window_bytes` bytes
  for one unit (`R` resident when its search began, `D` delivered since), however short the reads. A
  source that fills every request is re-parsed at once, as is any unit below about 90 bytes.
  **Extra calls**: once a refill has returned the bytes that decide the unit, the reader may still
  call the source again before it parses them (gathering), asking for at most
  `ceil((cost - credit) / 7)`, so at most `ceil(resident / 7)`, bytes beyond the deciding one. That
  bound is on the gathering calls only; the refill that returned the deciding byte is not limited by
  it (see "Call sizes" below). **Producer progress**: every call, a gathering one included, must
  return bytes, the end of the input or an error without waiting for the reader to publish a unit.
  A source that cannot, for instance one that answers a request/response protocol, blocks the
  reader, and cancellation cannot interrupt a blocked call; it needs `immediate`, and still the
  call-size rule below.
* `immediate` bounds the **extra calls**. Every call that delivers bytes is followed by a parse of
  the resident bytes, and the source is called only after a parse found them undecided: once a call
  has returned the byte that decides a unit, no further call is made before that unit is published.
  There is no work bound: a source that returns one byte per call makes the parse work of a unit the
  sum of its resident sizes, at most `window_bytes` per call.

**Call sizes.** Neither policy bounds the length of a call or the number of bytes a refill reads
beyond the deciding one: a refill asks for `max(read_bytes, resident bytes)` up to the free window,
so a single 4,096-byte refill of `*` bytes returns 4,094 bytes beyond the one that decides the first
unit, under either policy, and `immediate` with `read_bytes = 1` asks for 1, 1, then 2 bytes for the
input `* *` (the third byte decides, the third call asks for two). The callback is synchronous: if
it waits until the request is filled, it blocks the reader at that call, whatever `reparse` says. A
producer that is back-pressured by the reader's output (a pipe, a socket, a live `istream`:
`make_source(std::istream&)` calls `istream::read`, which fills its request or fails) therefore needs
a callback that returns the bytes it has available (at least one) rather than waiting for the
request; `reparse` does not substitute for that. The reader makes no timing guarantee about a call.

Both policies read the source only when the parse is undecided (or in the gap, or for the one-byte
probe at a full window), never past a full window, and never after the end of input or an error; the
resident bytes stay within `window_bytes` and the buffer grows as for any refill. A call that returns
an error, or the end of input, ends the gathering at once and the attempt runs on the resident bytes
(a decision they allow still outranks the error, as in the precedence list below). The credit is
internal; the observable effects are the call pattern, the size of each request,
`seen.source_offset` and the cancellation polls (one before each call and each attempt).
**Cancellation limits**: `cancel` is a poll, not an interrupt. It cannot end a source call that
blocks or a parse that runs; after it turns true the stream makes no further call and no further
attempt, so the delay is at most one call or one attempt. How long a call takes is the source's:
the reader bounds what a gathering call asks for (at most `ceil(resident / 7)` bytes under
`amortized`), not how long a callback waits to fill it.

**Release.** Bytes leave the window in two places only: in the **gap** before a unit (complete
whitespace tokens the grammar recognized: SP, HT, VT, LF, a CR **together with** its LF, the three
bytes of a BOM at offset 0), and as **elision** in the look-ahead behind an accepted core, when the
window is full and no opener is visible yet. Whitespace inside a unit, and any byte of
`[begin, at)` of a `malformed` stop, is never released before the decision. Once an opener is
visible the separator before it is retained; if the separator was elided when the opener arrives,
the stream stops with `window_exceeded` (site `attachment`, `at` = the opener) and never parses the
attachment from a compacted window.

**A sufficient window.** For a stream in which every unit is framed and no error, cancel, `malformed`
or `nesting_exceeded` occurs, the stream delivers every unit and a clean `eof` if

    window_bytes >= max(U + 2, 2 if a CRLF occurs, 3 if a BOM occurs)

where `U` is the largest `end.offset - begin.offset` over all units, strays included, interior
separators and attached comments counted. The `+2` is one byte to see what follows and a CR whose LF
is not yet read. This is a sufficient bound, not a necessary one (`U` can do when the input ends at
once; `U + 1` when only a line feed follows). A larger window never turns success into failure.
*Evidence:* `reader_test.cpp` ("a window of the unit plus two bytes always suffices") runs every
window from 1 to 24 and around the bound for 19 documents (the real fixtures in LF and CRLF, a BOM
document, long-gap documents), under three chunkings for the short ones: a window at or above the
bound always succeeds and equals the unbounded run; a smaller window stops with `window_exceeded`
after a prefix of the same units; and the set of succeeding windows is upward closed.
**Unfinished attachments are outside the bound**: a `{` without its `}` has no extent. It is
`malformed` (site `attachment`) only if the core, the separator and everything from the opener to
the end of input are resident and the end of input is proven; otherwise `window_exceeded`, which says
nothing about whether the comment would have closed.

Whitespace *between* units never counts toward the window (100,000 line feeds cost a window of 64).

**Nesting and events are options.** `stream_options::max_nesting` (default 256, clamped to
`max_nesting_ceiling` = 1024; 0 forbids variations) bounds variation depth: the first excess `(`
stops the stream with `nesting_exceeded` (site `unit`, `at` that `(`, `fragment` = `[begin, at)`).
The ceiling exists because the grammar recurses once per level; both bounds are tested, the ceiling
under the default stack and under AddressSanitizer. `max_events` (default 2^20, 16 bytes per event)
turns an over-long unit into a framed unit with `events_truncated`. Neither limit says anything
about the validity of the input.

| Condition | Class | Outcome |
|---|---|---|
| not PGN under this document, a rejected token, an unterminated `{` at proven end of input, a mid-line `%`, a lone CR | syntax | `malformed` |
| resident bytes exceed `window_bytes` | limit | `window_exceeded`, site `gap`, `unit` or `attachment` |
| nesting beyond `max_nesting` | limit | `nesting_exceeded` |
| more than `max_events` events in a framed unit | limit of storage | framed unit, `events_truncated` |
| symbol, string and line lengths of the standard | none | not enforced |
| source error, cancel | environment | `source_error`, `canceled` |

## Terminal path

Every outcome (a unit, `eof`, or a stop) is decided at one point, passes **one final poll**, then
is returned or latched. After a latch `next()` repeats the same `stop` with no poll, no source call
and no parse. The `fragment` is not touched by those calls and stays valid until the stream is
destroyed or another stream is move-assigned onto it; the views of a unit die at the next `next()`.

**Exceptions are terminal.** `cancel` may throw (so may an allocation). An exception that leaves
`next()` ends the stream: it is stored, and every later `next()` rethrows that exception with no
poll, no source call and no parse. The half-finished attempt is never resumed, so a retry cannot
publish a unit at shifted offsets. A source callback still must not throw.

`cancel` is polled before every source call (including the one-byte probe and a call that only
gathers a short read), before every parse attempt (including the elision parse), and once at the
final point. Cancellation cannot interrupt a blocked call or a running parse; bytes returned before
the next poll count in `seen.source_offset`.

At a full window the stream makes one source call for **one probe byte** to learn whether input
continues. That byte, and its error if any, is watermark-only: counted in `seen.source_offset`,
latched if it carried an error, never parsed in that attempt.

**Precedence** at one decision point, highest first:

1. a latched terminal: repeated;
2. `cancel` true: `canceled` (nothing is published after a true poll, not even `eof`);
3. a final parse outcome: the unit, `eof`, `malformed` or `nesting_exceeded` — decided by resident
   bytes alone, so an earlier-latched error does not change it;
4. a latched source error with an undecided parse: `source_error`;
5. no window space for the undecided parse: `window_exceeded`.

A **core** counts as accepted only if no peek that decided it reached the end of the resident bytes:
`1-0` or `1/2-1/2` at the window end may still become the symbol `1-0x`, and a `;` line without its line break
may continue. Until then the attempt is *unit parse undecided* (site `unit`), so a latched error
there is a `source_error` at site `unit`, not at `attachment`, and a full window is a `unit`-site
limit. Rule 4 also holds behind an elided separator: a visible opener whose attachment cannot be
parsed is a `source_error` if an error is latched, and only otherwise `window_exceeded`.

`stop::ec` is non-zero exactly when a source error was latched, whatever `why` is. An error is never turned
into end of input, and the source is never called again after an error or EOF. A source that returns
more bytes than it was given is treated as a latched error (`std::errc::invalid_argument`); a source
must not throw. `make_source(std::istream&)` follows the stream state, not its exceptions: `badbit`
or `failbit` without `eofbit` is an error (`std::errc::io_error`), `eofbit` is the end of input
(also with an exception mask, where the ordinary short final read would throw), and an exception
thrown by the stream is translated into the same report. It keeps the bytes `gcount()` reports for
the call, no more: the bytes of earlier calls, and those of a call that ended with `eofbit`. It
blocks like any `istream::read` on a live stream until the request is filled or the stream ends. A stream
buffer that copies bytes and then throws inside one `read` (from `underflow`, say) loses that call's
bytes, because libstdc++ assigns `gcount()` only after `sgetn` returns; the adapter then reports
`{0, io_error}` even if those bytes would have decided a unit. A consumer that needs them supplies
its own source, which can return `{n, ec}` (`reader_test.cpp`, "the istream adapter reports what
gcount() reports").

| `why`, `site` | `begin` | `at` | `fragment` |
|---|---|---|---|
| `eof`, none | absent | end of input, final gap included | empty |
| `malformed`, unit | first non-whitespace byte of the attempt | first byte of the rejected token or symbol; end of input where something was missing; for a tag line inside movetext, column one of that line | `[begin, at)` |
| `malformed`, attachment | unit start | end of input (an unterminated `{`) | `[begin, at)` |
| `window_exceeded`, gap | absent | first byte that did not fit | empty |
| `window_exceeded`, unit | first non-whitespace byte | first byte that did not fit | the resident bytes |
| `window_exceeded`, attachment | unit start | the opener, if its separator was elided before it arrived; otherwise the first byte that did not fit | the accepted core only |
| `nesting_exceeded`, unit | first non-whitespace byte | the first excess `(` | `[begin, at)` |
| `source_error`, `canceled` | by phase | by phase | empty |

Phase anchors for `source_error` and `canceled`: *no byte of a unit located* (including a cancel
before the parse of an empty tail): site `gap`, `begin` absent, `at` the first unreleased byte; *unit
parse undecided*: site `unit`, `at` = `begin`; *core accepted, look-ahead undecided*: site
`attachment`, `begin` the unit start, `at` the end of the core; *outcome decided but unpublished*
(cancel at the final poll): the outcome's own site, `begin` and `at`.

## Resume, evidence, identity

Resuming: position the source at `P.offset` and pass `stream_options::start = P`, where `P` is
`start` or the `end` of a unit the consumer committed. All three fields are needed. The stream cannot
verify the source position; a mismatch gives wrong offsets, not an error (resuming `*%x⏎` at
`(1,1,2)` rejects `%`; at `(1,1,1)` it recognizes an escape).

**Stable source bytes.** The reader parses whatever bytes the callback returns, at the time of each
call. Verification of a committed prefix and the parse that follows are only meaningful if the source
bytes do not change between them: the bytes must be stable from the first byte of the verification
until the invocation is over (the terminal stop is returned or the stream is destroyed). The file
may change **between** invocations, subject to the prefix and end-of-input checks below; it must not
change **during** one. The same open handle alone gives no such guarantee: a write through another
handle is visible to both the verification and the parse. Resuming `** *` at offset 1 after verifying
all four bytes, with the source then overwritten in place by `*{}*` before the tail is read, yields a
stray `{}` and a game `*`, while an uninterrupted read of `*{}*` yields the game `*{}` (`reader_test.cpp`,
R3).

**The saved digest is part of the commit.** The digest of `[O, W)` (and the length at a committed
`seen.eof`) must be computed from the bytes the committing invocation parsed, while they are still
stable: before its snapshot is dropped or its lock released, not at the start of the next
invocation. A digest taken after the file changed describes the new bytes, so the next invocation
verifies successfully against them. In the example above, if `** *` becomes `*{}*` before the
consumer records the digest, the digest verifies, and the resumption yields `{}` then `*` although
the committed unit came from `** *`. Capturing the digest is the consumer's responsibility; the
reader cannot detect a late one.

What a consumer can realistically do, and what it cannot:

* An **immutable snapshot** (a private copy, a copy-on-write or filesystem snapshot, an immutable or
  sealed file, a buffer it owns) gives the guarantee; verify and parse from the same snapshot.
* **Excluding writers** with a lock works only against writers that take it: an advisory lock does
  not stop one that ignores it, and a lock held between the verification and the first `next()` but
  released before the last is no guarantee.
* **Re-verifying after the parse** (digest of `[O, W')` again) detects a change that left a different
  prefix; it prevents nothing, and cannot see a change that was undone, nor one beyond `W'`.
* An append-only source is no exception: bytes appended during the invocation are a change of the
  input (a committed `*` at the then-end becomes `* {late}`), which `evidence::eof` can only report
  as an observation made earlier.

Once a callback call has returned, the reader works on its own window copy of those bytes, so a
later change cannot make it read outside them; the consequence of a change between calls is units
that no read of any single version of the source yields. What the callback itself reads is the
consumer's: a buffer written concurrently with the callback's copy (the `memcpy` of
`make_source(std::string_view)` over a borrowed view, say) is a data race the reader cannot prevent.

Three facts are kept apart: the **committed cursor** (`commit_point::end`, the only resume point;
`stop::resume` is the last *published* end), the **read watermark** (`evidence::source_offset`: the
bytes the reader accepted from the source, which depends on call sizes and is not chunk-independent,
and which is never a resume point) and the **end-of-input fact** (`evidence::eof`: a
committed `*` at end of input becomes `* {late}` if the source grows, a different unit over an
unchanged prefix).

Both evidence fields are **observations at publication**, not facts the decision needed, and both
depend on how the source chunks its bytes, as does `stop::ec` (whether a call that reported the
error was made). Only in runs that are fault-free (every call returns bytes, then `n == 0` with no
error), **not canceled** (no `cancel` poll returns true) **and free of exceptions** (no `source`
or `cancel` call throws) do the logical units (kind, bytes,
events, positions) and the `why`, `site`, `resume`, `at`, `begin` and `fragment` of an `eof` or
`malformed` stop not depend on chunking. With a source error they can. Input `)*` returned
together with `io_error` in one call stops as `malformed` at `(0,1,1)` with `ec == io_error` and
`seen.source_offset == 2`; `)` returned alone, with `io_error` on the next call, stops as
`malformed` at the same place with `ec` clear and `seen.source_offset == 1`, because the reader
rejects `)` without making the second call (`reader_test.cpp`, "a stop's error code depends on the
call schedule"). For
`*{` + 95 × `x` + `}*` under `amortized`, a single 99-byte read decides the first unit without
observing the end of input (`seen.source_offset == 99`, `seen.eof == false`), while one-byte reads
reach byte 99 with a credit of 37 against a cost of 99, gather before parsing, observe the end of
input, and publish the same unit with the same positions and `seen.source_offset == 99` but
`seen.eof == true`. A consumer must read `eof == true` as "the input had ended at that watermark",
and `eof == false` as "not observed", never as "the input continues".

Cancellation is a schedule dependence of its own. The polls fall between calls and attempts, so a
`cancel` that reads what the source has seen can fire under one chunking and not another. If the
source of the 99-byte input above sets a flag when it returns the end of input and `cancel` returns
that flag, the single 99-byte read publishes the first unit before the end of input is ever asked
for, while one-byte reads under `amortized` observe it, poll true before publishing, and stop as
`canceled` with no unit (`reader_test.cpp`, "a cancel that follows the source's end of input").

**Identity is the consumer's.** The reader holds no path, handle or hash. A consumer that cannot
hold a stable snapshot may verify a prefix *only* as follows: the origin `O` is the `start` of the
**first** invocation of the import, never replaced; the cumulative watermark `W` is the maximum
`seen.source_offset` over every unit committed across all invocations; before the first `next()` of
a resume the bytes `[O, W)` must be unchanged and, if any committed `seen.eof` was true, the source
length must equal the watermark at that `eof`. The check and the parse must read the same stable
bytes (above): a snapshot, or a handle with writers excluded; the same handle alone is not enough. A
per-invocation check over `[start, W)` misses a changed committed game; `reader_test.cpp` (R1, R2) shows both failures against
the evidence fields.

## Differences from the proposed contract

The implementation follows the reader contract it was built from, with these decisions and
revisions:

* The options struct is `stream_options` (`options` would be too generic next to `parse_options`).
* Nesting depth is **configurable** (`max_nesting`, ceiling 1024), not a fixed 256 (contract
  decision 10); the check is a runtime option inside a scan production over a depth counter, because
  lexy's own `max_recursion_depth` is a compile-time constant.
* A refill after an undecided parse requests `max(read_bytes, resident bytes)` up to the free space
  (geometric), so a long unit costs a logarithmic number of re-parses when the source can fill the
  request; `read_bytes` is a minimum, and the request is not a wait (see "Call sizes"). A source
  that returns less is, under `amortized`, read again
  (asking only for what pays) before the grammar restarts, so the parse work stays linear in the
  bytes delivered; under `immediate` it is parsed at once (`reparse_policy`).
* A move number is limited by its value (at most 2147483647), not by its spelling (the contract was
  silent); a larger digit-only symbol is rejected whole.
* `record_stream` is movable (pimpl); a moved-from stream is not usable. The borrowed views of a
  stream (`unit::bytes`, `unit::events`, `stop::fragment`) belong to its implementation: move
  assignment destroys the destination's old implementation, so every view borrowed from the
  destination dies at the assignment (views from the source stay valid and pass to the destination;
  `reader_test.cpp`, "move assignment"). An exception out of
  `next()` is terminal (above). A throwing source is
  undefined (decision 6); `n > out.size()` is a source error.
* Decision 1: stop at `malformed`. 2: a failed attachment makes the whole attempt a stop with
  unknown extent. 3: the ownership policies above. 5: `0-0` is rejected; `_`-led tag names, `--`,
  VT and NAG leading zeros are accepted. 7: the glued `1.e4` yields a `num` and a `san` event (both
  spans); the tree builder locates the move at the number, like the pinned parser. 4 and 9 are not
  offered (ordinals are the consumer's; a per-record maximum that skips an oversize record needs a
  second mechanism).
* The contract's `window` hypotheses F9–F12 and A1–A4 are tested as written; the sufficient bound is
  now tested as above.

## Not verified

* One toolchain (clang 21.1.8, lexy 2025.05.0, libstdc++).
* Throughput, cancellation latency and peak allocation were not measured as properties; a
  synthetic repetition of the real fixtures was only used as a sanity check.
* No full-size corpus (TWIC or similar) was run.
* The sufficient window bound is tested on 19 documents, not proven; sampled windows between 25 and
  the bound are not run for the long documents.
* No test runs a blocked live producer. That `make_source(std::istream&)` waits for its whole request
  is shown with a stream buffer that records a read past its data, and the call pattern of both
  policies is shown with sources that record each request (`reader_test.cpp`, "neither policy bounds
  the size of the refill", "the istream adapter waits for its whole request").
* The constants of the work credit (4096, 8) are not tuned; the work bound and the latency bound are
  tested, a throughput figure is not. The work bound is an argument from the accounting above, checked
  through call patterns and poll counts, not through a counter of grammar steps.
* The representability limits are tested on a 64-bit target only; the 32-bit ceiling of
  `max_window_bytes` is by construction (a `static_assert` ties it to `ptrdiff_t` and `streamsize`).
* `build_game` trusts its unit: it does not validate event structure, and a hand-built unit is
  undefined behavior (see `pgnlib/tree.hpp`).
* The tree builder enforces none of libscid's per-token, tag, comment, move or variation limits; it
  copies what the framed unit holds.
