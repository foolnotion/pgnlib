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

namespace pgn
{

// Overloads with a diagnostics argument append error text; others are silent.

PGNLIB_EXPORT auto parse_file(std::filesystem::path const& path)
    -> tl::expected<std::vector<game>, parse_error>;

PGNLIB_EXPORT auto parse_file(std::filesystem::path const& path,
                              std::string& diagnostics)
    -> tl::expected<std::vector<game>, parse_error>;

PGNLIB_EXPORT auto parse_string(std::string_view input)
    -> tl::expected<std::vector<game>, parse_error>;

PGNLIB_EXPORT auto parse_string(std::string_view input,
                                std::string& diagnostics)
    -> tl::expected<std::vector<game>, parse_error>;

struct PGNLIB_EXPORT parse_options
{
    // Nonzero read-buffer size, representable as std::streamsize.
    std::size_t input_buffer_bytes = 64U * 1024U;
    // Inclusive limits. Oversized records are not parsed.
    std::size_t max_game_bytes = 16U * 1024U * 1024U;
    std::size_t max_token_bytes = 1U * 1024U * 1024U;
    std::size_t max_tag_bytes = 1U * 1024U * 1024U;
    std::size_t max_comment_bytes = 4U * 1024U * 1024U;
    std::size_t max_variation_depth = 256U;
    std::size_t max_variations = 100'000U;
    std::size_t max_moves = 1'000'000U;
    // Nonzero search budget after max_game_bytes. Exhaustion stops the stream.
    std::size_t max_recovery_bytes = 16U * 1024U * 1024U;
};

// Single-pass range of games or parse errors. Advancing invalidates the current
// item.
class PGNLIB_EXPORT game_stream
{
    struct impl;

  public:
    // Reads the whole file.
    explicit game_stream(std::filesystem::path const& path);
    // Borrows input; the backing bytes must outlive the range.
    explicit game_stream(std::string_view input);
    // Reads incrementally with bounded lookahead. input must outlive the range.
    explicit game_stream(std::istream& input, parse_options options = {});

    ~game_stream();
    game_stream(game_stream&&) noexcept;
    game_stream& operator=(game_stream&&) noexcept;

    game_stream(game_stream const&) = delete;
    game_stream& operator=(game_stream const&) = delete;

    struct PGNLIB_EXPORT iterator
    {
        using value_type = tl::expected<game, parse_error>;
        using difference_type = std::ptrdiff_t;
        using iterator_category = std::input_iterator_tag;
        using pointer = value_type*;
        using reference = value_type&;

        iterator() = default;

        reference operator*() noexcept;
        pointer operator->() noexcept;
        iterator& operator++();
        void operator++(int) { ++(*this); }
        bool operator==(std::default_sentinel_t) const noexcept;

        // Source byte offset of the current record's start.
        std::size_t byte_offset() const noexcept;

      private:
        friend class game_stream;
        impl* impl_ = nullptr;
        explicit iterator(impl* p) noexcept
            : impl_(p)
        {
        }
    };

    iterator begin();
    std::default_sentinel_t end() const noexcept { return {}; }

  private:
    std::unique_ptr<impl> impl_;
};

}  // namespace pgn

#endif  // PGNLIB_PGNLIB_HPP
