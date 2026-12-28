# pgnlib

PGN parser library for chess applications, built on
[foonathan/lexy](https://lexy.foonathan.net/).

Produces `pgn::game` structs with raw SAN strings — no chess logic dependency.
SAN validation is the consumer's responsibility.

## Features

- **Lexy grammar** — tags, SAN tokens, NAGs (`$0`–`$255`), result tokens
- **Recursive variations** — tested to depth ≥ 10
- **Comments** — `{text}` blocks and `;` rest-of-line comments; the streaming
  profile also keeps game-level leading/trailing comments and annotation order
- **Null moves** — `--`
- **`%` escape lines** — Lichess `%clk` annotations; recognized at column one
  in the streaming profile, per the PGN standard; like `;` comments they end
  at the next line ending — LF, CRLF, or a bare CR — or at EOF
- **UTF-8** — full code-point support in tag values (player names, sites)
- **Streaming** — `game_stream` lazily yields one game at a time; `record_stream` is the
  bounded, lexy-only unit reader with exact byte extents and resume
- **Error recovery** — malformed games are skipped with `parse_error`; stream continues

## API

```cpp
#include <pgnlib/pgnlib.hpp>

// Eager — parse everything at once
auto games = pgn::parse_file("games.pgn");   // -> tl::expected<vector<game>, parse_error>
auto games = pgn::parse_string(pgn_text);    // -> tl::expected<vector<game>, parse_error>

// Streaming — one game at a time, constant memory
for (auto& eg : pgn::game_stream{"games.pgn"}) {
    if (eg) process(*eg);
    else    log_error(eg.error());
}
```

## Parser profiles

Two parsing profiles share the same `pgn::game` data model:

- **Eager** — `parse_file` / `parse_string`: the lexy grammar, for batch use.
- **Full fidelity** — `game_stream`: a hand-rolled incremental parser that
  keeps everything the eager grammar collapses.

The full-fidelity profile stores annotations in source order (`{comment}`,
`$nag` and `(variation)` interleaved freely), keeps game-level leading and
trailing comments, parses `;` rest-of-line comments with the same placement as
`{...}` comments, and preserves SAN tokens and `--` null moves verbatim —
including move numbers glued to the SAN (`1.d4`, `23...Qd6`).

Both profiles reject the same malformed input with `syntax_error`:

- junk movetext tokens — `...`, `<junk>`, `>>`, `e4.`, `0-0`, `??`, …
- tag keys that are not identifiers, and tag escapes other than `\"` and `\\`
- NAGs outside `$0`–`$255`

Intentional profile differences — use `game_stream` when fidelity matters:

| | Eager | Full fidelity (`game_stream`) |
|---|---|---|
| `;` line comments | skipped as whitespace | parsed, placed like `{...}` comments |
| annotation order | one comment slot before and after each NAG list, concatenated | source order preserved per move |
| game-level comments | none | leading and trailing comments kept |
| `%` escape lines | skipped after any whitespace | recognized at column one only, per the PGN standard |

## Upgrading to 0.2

0.2.0 is an intentional ABI break: the public structs (`game`, `tag`,
`move_node`, …) and `parse_error` changed layout. Rebuild all downstream code
against 0.2; do not mix 0.1 binaries or headers with a 0.2 library. The shared
library `SOVERSION` is now `1`, and the CMake package version check uses
`SameMinorVersion`, so an installed 0.2 package does not satisfy
`find_package(pgnlib 0.1)`. CMake target names are unchanged.

`parse_error` is now a struct, not a plain enum. Switch on `error.value`:

```cpp
switch (error.value) {
case pgn::parse_error::syntax_error: /* ... */ break;
default: break;
}
```

`error == pgn::parse_error::syntax_error` comparisons still compile.
`game_stream` also validates UTF-8 in tag values and comments, rejecting
malformed sequences with a positioned `syntax_error`.

## Streaming recovery

`game_stream` normally frames records only at top-level boundaries, so a closed
brace comment always retains tag-like text and blank lines. If EOF arrives with
an unclosed brace comment, it additionally may restart after a blank line only
when the following bytes contain one complete syntactically valid tag pair:
an identifier key, a quoted UTF-8 value using only `\"` and `\\` escapes, and
its closing `]`. Invalid candidates are skipped in favor of a later valid pair;
an `Event` tag or roster is not required. This PGN-specific first-right-brace
rule preserves the priority of a later `}`: if one closes the comment, normal
framing wins instead.

The fallback is necessarily ambiguous. A malformed comment can contain text
that looks like a valid next game's tag pair, and an actual next game with an
incomplete first tag pair cannot be recognized. It is EOF-only and bounded by
the normal stream limits; oversized-record recovery and `import_stream` use
their existing framing behavior.

## Bounded streaming reader

`pgn::record_stream` (`pgnlib/reader.hpp`) reads from a byte source through a bounded window and
yields ordered *units* — games (tagless ones included) and strays (comments and `%` escape lines
that belong to no game) — with their exact source bytes, positions and lexical *events*. One
declarative lexy grammar classifies everything; the adapter only moves bytes. A rejected token ends
the stream (there is no recovery); explicit stops report why, where and with what incomplete
fragment. `stream_options` has a window size, a read size, an event limit, a variation-nesting limit,
a cancel callback and a `reparse` policy (`amortized`, the default, bounds parse work and may call the
source again before it parses bytes that already decide a unit; `immediate` parses after every call and
makes no such extra call). The source callback is synchronous: neither policy shortens a call, and
`cancel` cannot interrupt one, so a producer that waits for the reader's output (a pipe, a socket, a
live `std::istream`, whose `read` fills its request) needs a callback that returns the bytes it has
available. `stream_options::start` resumes at the end of a unit the caller committed. The caller
saves a digest of the committed prefix from the bytes the committing invocation parsed, while they
were stable, and verifies it before resuming; the source bytes must then stay unchanged from that
verification until the stream is done (a shared file handle does not give that, see "Resume,
evidence, identity" in the spec).
Unit views (`unit::bytes`, `events`) are borrowed from the stream and die at its next `next()`, at
its destruction, or when another stream is move-assigned onto it. `stop::fragment` dies only at the
last two; a repeated `next()` returns the latched stop and leaves it alone. Chunking leaves the
logical units and positions unchanged only in runs that are fault-free, not canceled and in which
no `source` or `cancel` call throws; `stop::ec` and the evidence fields are observations that depend
on the call schedule.

```cpp
#include <pgnlib/reader.hpp>
#include <pgnlib/tree.hpp>   // optional: owning pgn::game from the events of one unit

pgn::stream_options options;
options.window_bytes = 1U << 20;     // resident bytes: one unit plus look-ahead
options.max_nesting = 64;            // variation depth; 0 forbids variations
options.max_events = 1U << 16;       // stored events per unit
pgn::record_stream stream {pgn::make_source(std::string_view {text}), options};
for (;;) {
    auto step = stream.next();
    if (auto* unit = std::get_if<pgn::unit>(&step)) {
        // unit->bytes, unit->events are valid until the next call, the stream's
        // destruction, or a move assignment onto it
        if (unit->kind == pgn::unit_kind::game)
            if (auto game = pgn::build_game(*unit)) use(*game);
        continue;
    }
    auto const& stop = std::get<pgn::stop>(step);  // eof, malformed, window_exceeded, ...
    break;
}
```

The syntax, the window bound, the stop table and the resume rules are in
[spec/reader.md](spec/reader.md).

## Building

See [BUILDING.md](BUILDING.md) for full instructions.

Quick start with Nix:

```sh
nix develop
cmake -B build -Dpgnlib_DEVELOPER_MODE=ON
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

## License

[MIT](LICENSE)
