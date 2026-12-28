#ifndef PGNLIB_TREE_HPP
#define PGNLIB_TREE_HPP

// Optional owning tree built from the events of one reader unit.  The reader
// itself never builds a tree: a consumer that wants `pgn::game` values calls
// `build_game` on each framed game unit, and may keep the verbatim
// `unit::bytes` when it fails.

#include <cstdint>

#include <tl/expected.hpp>

#include "pgnlib/pgnlib_export.hpp"
#include "pgnlib/reader.hpp"
#include "pgnlib/types.hpp"

namespace pgn
{

struct build_error
{
    enum code : std::uint8_t
    {
        not_a_game,  // the unit is a stray
        events_truncated,  // the unit holds more events than
                           // stream_options::max_events
        orphan_nag,  // a NAG with no move to own it
        orphan_variation,  // a variation with no move to own it
    };

    code value = not_a_game;
    // Location of the offending token (the unit start when the unit has none).
    source_location location {};
};

// Builds the owning tree of a game unit.
//
// PRECONDITION: `u` is the unit most recently returned by
// `record_stream::next()` with every field unmodified, and its views are still
// valid: the stream has not called `next()` since, has not been destroyed, and
// its implementation has not been replaced by move-assignment (moving the
// stream keeps the views valid; see `record_stream::next()`).  The events are
// trusted to be the reader's, so a hand-built or edited unit is undefined
// behavior and nothing is validated.
//
// Ownership follows pgnlib's existing model:
//   * comments before the first move of a line go to `leading_comments` of the
//     game or variation (comments in the tag section included); later ones
//     annotate the last move; comments after the result go to
//     `trailing_comments`;
//   * `%` escape lines are ignored;
//   * a move's `number` is the last move number before it (0 if none); a glued
//     `1.e4` is located at its number;
//   * tag values are decoded (\" and \\); comment text is copied verbatim.
PGNLIB_EXPORT auto build_game(unit const& u) -> tl::expected<game, build_error>;

}  // namespace pgn

#endif  // PGNLIB_TREE_HPP
