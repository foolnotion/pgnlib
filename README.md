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
  in the streaming profile, per the PGN standard
- **UTF-8** — full code-point support in tag values (player names, sites)
- **Streaming** — `game_stream` lazily yields one game at a time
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
| `;` line comments | rejected | parsed, placed like `{...}` comments |
| annotation order | one comment slot before and after each NAG list, concatenated | source order preserved per move |
| game-level comments | none | leading and trailing comments kept |
| `%` escape lines | skipped after any whitespace | recognized at column one only, per the PGN standard |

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
