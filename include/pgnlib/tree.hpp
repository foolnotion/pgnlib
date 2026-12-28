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
// PRECONDITION: `u` is the unit most recently returned by `record_stream::next()`
// with every field unmodified, and its views are still valid.  The views
// belong to the stream's implementation, which moves with the stream: the
// stream that holds it has not called `next()` since and has not been
// destroyed, and that implementation has not been replaced by move-assigning
// onto its stream.  Moving the stream (construction, or assignment onto
// another one) keeps the views valid, and destroying a moved-from stream does
// not end them.  Its `bytes` and `events` are borrowed
// from the stream (see `record_stream::next()`); the events are trusted to be
// the reader's (balanced, in source order, a tag event followed by its key and
// value, every span inside `bytes`).
// A hand-built or edited unit (for instance one holding only a `tag` event)
// violates this: the behavior is undefined, and nothing is validated.
//
// Ownership follows pgnlib's existing model:
//   * comments before the first move of a line go to `leading_comments` of the
//   game /
//     variation (comments in the tag section included); later ones annotate the
//     last move; comments after the result go to `trailing_comments`;
//   * `%` escape lines are ignored;
//   * a move's `number` is the last move number before it (0 if none; an
//   explicit `0` is a number, a bare run of periods is not); a glued `1.e4`
//     or `0.e4` is located at its number;
//   * tag values are decoded (\" and \\); comment text is copied verbatim (the
//   bytes
//     between the braces, or after the ';'), without validating an encoding.
PGNLIB_EXPORT auto build_game(unit const& u) -> tl::expected<game, build_error>;

}  // namespace pgn

#endif  // PGNLIB_TREE_HPP
