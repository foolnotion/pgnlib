#ifndef PGNLIB_PGNLIB_HPP
#define PGNLIB_PGNLIB_HPP

#include <cstddef>
#include <filesystem>
#include <iosfwd>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <tl/expected.hpp>

#include "pgnlib/pgnlib_export.hpp"
#include "pgnlib/types.hpp"

namespace pgn {

// ── Eager parsers ─────────────────────────────────────────────────────────────
//
// The two-argument overloads append human-readable lexy diagnostics to
// `diagnostics` on failure (and are silent on success).  The single-argument
// overloads are fully silent — no output is written to stderr or anywhere else.

PGNLIB_EXPORT auto parse_file(std::filesystem::path const& path)
    -> tl::expected<std::vector<game>, parse_error>;

PGNLIB_EXPORT auto parse_file(std::filesystem::path const& path, std::string& diagnostics)
    -> tl::expected<std::vector<game>, parse_error>;

PGNLIB_EXPORT auto parse_string(std::string_view input)
    -> tl::expected<std::vector<game>, parse_error>;

PGNLIB_EXPORT auto parse_string(std::string_view input, std::string& diagnostics)
    -> tl::expected<std::vector<game>, parse_error>;

// ── Streaming parser ──────────────────────────────────────────────────────────

struct PGNLIB_EXPORT parse_options {
    // Size of the temporary read buffer used by the istream overload.  It is
    // allocated once when the stream is constructed and reused for every
    // read; it must be non-zero and must fit in a std::streamsize.
    std::size_t input_buffer_bytes = 64U * 1024U;
    // Limits are inclusive.  Reaching a limit produces one error item with the
    // offending byte location, then scanning resumes at the next game.
    // max_game_bytes additionally caps a whole game record: a larger record is
    // never parsed or retained — see max_recovery_bytes for how scanning
    // resumes after one.
    std::size_t max_game_bytes = 16U * 1024U * 1024U;
    std::size_t max_token_bytes = 1U * 1024U * 1024U;
    std::size_t max_tag_bytes = 1U * 1024U * 1024U;
    std::size_t max_comment_bytes = 4U * 1024U * 1024U;
    std::size_t max_variation_depth = 256U;
    std::size_t max_variations = 100'000U;
    std::size_t max_moves = 1'000'000U;
    // Recovery budget, separate from the game budget.  Once a record has
    // grown past max_game_bytes it is not parsed. Within the recovery budget
    // the splitter prefers a normal boundary; if framing remains incomplete,
    // it can fall back to a blank line followed by an opening tag bracket,
    // even inside an unterminated comment or quote. It yields one input_limit
    // item at the oversized record's start and resumes at that boundary.
    // If no boundary is found before the budget expires, it yields one
    // terminal recovery_limit error at the byte where the game limit was
    // crossed. If EOF arrives first without a boundary, it yields input_limit.
    // Memory is bounded by the game, recovery, and read-buffer limits.
    // It must be non-zero.
    std::size_t max_recovery_bytes = 16U * 1024U * 1024U;
};

// game_stream is an input range that yields one tl::expected<game,parse_error>
// at a time.  The file overload reads the whole file into an internal buffer
// (simple and fast); the string_view overload borrows the caller's buffer
// (must outlive the stream).  In both cases only one parsed game object
// exists at a time — previous games are released when the iterator advances.
//
// Records are framed by the shared splitter: the next game's tag section
// starts a record after a top-level result or a blank-line recovery boundary.
// Escape lines in a blank-line gap may be indented; inside a record only
// column-one '%' lines are escape lines. Normal framing does not split
// inside brace comments, quoted tag values or ';' notes. At EOF, an
// unclosed brace comment may recover at a blank-line candidate only after a
// complete valid tag pair; a later '}' always keeps the comment intact. All
// constructors produce identical results for the same bytes, whatever chunk
// boundaries the istream sees.
//
// Usage:
//   for (auto& eg : pgn::game_stream{path}) {
//       if (eg) process(*eg);
//   }

class PGNLIB_EXPORT game_stream {
    struct impl; // forward-declared before iterator so iterator can hold impl*

public:
    explicit game_stream(std::filesystem::path const& path);
    explicit game_stream(std::string_view input);

    // Reads incrementally and retains only the current game plus bounded
    // lookahead — at most max_game_bytes + max_recovery_bytes plus one read
    // buffer (see parse_options).  The stream must outlive game_stream.
    explicit game_stream(std::istream& input,
                         parse_options options = {});

    ~game_stream();
    game_stream(game_stream&&) noexcept;
    game_stream& operator=(game_stream&&) noexcept;

    game_stream(game_stream const&)            = delete;
    game_stream& operator=(game_stream const&) = delete;

    struct PGNLIB_EXPORT iterator {
        using value_type        = tl::expected<game, parse_error>;
        using difference_type   = std::ptrdiff_t;
        using iterator_category = std::input_iterator_tag;
        using pointer           = value_type*;
        using reference         = value_type&;

        iterator() = default;

        reference   operator*()  noexcept;
        pointer     operator->() noexcept;
        iterator&   operator++();
        void        operator++(int) { ++(*this); }
        bool        operator==(std::default_sentinel_t) const noexcept;

        // Byte offset of the current game's opening '[' in the source buffer.
        // Useful for logging parse errors with file positions and for
        // recording resume-points in long imports.
        std::size_t byte_offset() const noexcept;

    private:
        friend class game_stream;
        impl* impl_ = nullptr;      // non-owning; game_stream owns the impl
        explicit iterator(impl* p) noexcept : impl_(p) {}
    };

    iterator begin();
    std::default_sentinel_t end() const noexcept { return {}; }

private:
    std::unique_ptr<impl> impl_;
};

} // namespace pgn

#endif // PGNLIB_PGNLIB_HPP
