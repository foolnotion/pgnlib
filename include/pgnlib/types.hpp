#ifndef PGNLIB_TYPES_HPP
#define PGNLIB_TYPES_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pgn {

using u8 = std::uint8_t;

enum class result : u8 { white, black, draw, unknown };

struct source_location {
    std::size_t byte_offset = 0;
    std::size_t line = 1;
    std::size_t column = 1;
};

// Kept constructible from the historic enum-like constants so existing callers
// can still compare errors with pgn::parse_error::syntax_error.  New parsers
// additionally report the exact source position that caused the failure.
struct parse_error {
    enum code : u8 {
        file_not_found,
        syntax_error,
        input_limit,
        token_limit,
        tag_limit,
        comment_limit,
        variation_depth_limit,
        variation_count_limit,
        move_limit,
        recovery_limit,
        io_error,
    };

    code value = syntax_error;
    source_location location {};

    constexpr parse_error(code value_ = syntax_error,
                          source_location location_ = {})
        : value(value_), location(location_)
    {}

    friend constexpr bool operator==(parse_error lhs, parse_error rhs)
    {
        return lhs.value == rhs.value
            && lhs.location.byte_offset == rhs.location.byte_offset
            && lhs.location.line == rhs.location.line
            && lhs.location.column == rhs.location.column;
    }
    friend constexpr bool operator==(parse_error lhs, code rhs)
    {
        return lhs.value == rhs;
    }
    friend constexpr bool operator==(code lhs, parse_error rhs)
    {
        return rhs == lhs;
    }
};

struct nag {
    int value;
};

struct tag {
    std::string key;
    std::string value;
    source_location location {};
};

enum class annotation_kind : u8 { comment, nag, variation };

// Annotations are retained in source order.  variation_index refers to the
// corresponding entry in move_node::variations.
struct annotation {
    annotation_kind kind;
    std::string comment;
    nag nag_value {0};
    std::size_t variation_index = 0;
    source_location location {};
};

struct comment {
    std::string text;
    source_location location {};
};

// Forward-declared so variation and move_node can reference each other.
struct move_node;

struct variation {
    std::vector<move_node> moves;
    std::vector<comment> leading_comments;
};

struct move_node {
    int number;                        // 0 when no explicit move number present
    std::string san;                   // exact SAN token, including punctuation
    std::optional<std::string> comment; // compatibility view of all comments
    std::vector<nag> nags;
    std::vector<variation> variations;
    std::vector<annotation> annotations;
    source_location location {};
};

struct game {
    std::vector<tag> tags;
    std::vector<move_node> moves;
    result result {result::unknown};
    std::vector<comment> leading_comments;
    std::vector<comment> trailing_comments;
    source_location location {};
};

} // namespace pgn

#endif // PGNLIB_TYPES_HPP
