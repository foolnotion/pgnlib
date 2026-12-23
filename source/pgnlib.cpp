#include <filesystem>
#include <fstream>
#include <istream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pgnlib/pgnlib.hpp"

#include <lexy/action/parse.hpp>
#include <lexy/input/file.hpp>
#include <lexy/input/string_input.hpp>
#include <lexy_ext/report_error.hpp>

#include "grammar.hpp"
#include "pgnlib/import.hpp"

// ── Silent error sink
// ─────────────────────────────────────────────────────────
//
// lexy requires a non-void sink return type (validate.hpp static_assert), so
// lexy::noop cannot be used directly.  This sink counts errors silently.

namespace
{
struct silent_errors
{
    struct sink_t
    {
        std::size_t count = 0;
        using return_type = std::size_t;
        template<typename Input, typename Reader, typename Tag>
        void operator()(lexy::error_context<Input> const&,
                        lexy::error<Reader, Tag> const&)
        {
            ++count;
        }
        std::size_t finish() && { return count; }
    };
    constexpr auto sink() const { return sink_t {}; }
};
constexpr silent_errors no_stderr_errors;
}  // namespace

// ── Internal helper
// ───────────────────────────────────────────────────────────

namespace
{

struct fidelity_parser
{
    std::string_view text;
    pgn::parse_options const& options;
    pgn::source_location start;
    std::size_t index = 0;
    std::size_t line = start.line;
    std::size_t column = start.column;
    std::size_t moves = 0;
    std::size_t variations = 0;

    [[nodiscard]] pgn::source_location location() const
    {
        return {start.byte_offset + index, line, column};
    }
    [[nodiscard]] auto failure(pgn::parse_error::code code) const
        -> tl::expected<pgn::game, pgn::parse_error>
    {
        return tl::unexpected(pgn::parse_error {code, location()});
    }
    bool at_end() const { return index == text.size(); }
    char peek() const { return at_end() ? '\0' : text[index]; }
    char take()
    {
        auto c = text[index++];
        // A bare CR ends the line like an LF; the CR of a CRLF pair leaves
        // the line count to its LF so the pair counts once.
        if (c == '\n' || (c == '\r' && peek() != '\n')) {
            ++line;
            column = 1;
        } else if (c == '\r') {
            column = 1;
        } else {
            ++column;
        }
        return c;
    }
    void skip_space()
    {
        for (;;) {
            while (!at_end()
                   && (peek() == ' ' || peek() == '\t' || peek() == '\r'
                       || peek() == '\n'))
                take();
            // % escape lines apply at column one only, per the PGN standard;
            // a bare CR starts a line, so a '%' right after one is column
            // one.  A mid-line '%' is junk input, rejected by the token
            // rules.  The line ends at any line ending, left behind as
            // whitespace for the caller.
            if (peek() != '%' || column != 1)
                return;
            while (!at_end() && peek() != '\n' && peek() != '\r')
                take();
        }
    }
    bool take_if(char c)
    {
        if (peek() != c)
            return false;
        take();
        return true;
    }
    static bool is_space(char c)
    {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }
    static bool is_boundary(char c)
    {
        return c == '\0' || is_space(c) || c == '"' || c == '[' || c == ']'
            || c == '{' || c == '}' || c == '(' || c == ')' || c == '$'
            || c == '%' || c == ';';
    }
    static bool is_alpha(char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    }
    static bool is_digit(char c) { return c >= '0' && c <= '9'; }
    // Tag keys are identifiers, as in grammar.hpp tag_key.
    static bool is_tag_key(std::string_view key)
    {
        if (key.empty() || !(is_alpha(key[0]) || key[0] == '_'))
            return false;
        for (char c : key.substr(1))
            if (!(is_alpha(c) || is_digit(c) || c == '_'))
                return false;
        return true;
    }
    // SAN token shape, as in grammar.hpp san_move: the null move "--" or an
    // identifier starting with a letter and continuing with letters, digits
    // and - + # = ! ?.  The token text is preserved verbatim.
    static bool is_san_token(std::string_view token)
    {
        if (token == "--")
            return true;
        if (token.empty() || !is_alpha(token[0]))
            return false;
        for (char c : token.substr(1)) {
            if (!(is_alpha(c) || is_digit(c) || c == '-' || c == '+' || c == '#'
                  || c == '=' || c == '!' || c == '?'))
                return false;
        }
        return true;
    }
    // Move numbers glued directly to the SAN ("1.d4", "23...Qd6") — accepted
    // by the eager grammar and the import scanner.  nullopt when not glued.
    static std::optional<std::pair<int, std::string_view>> split_glued_move(
        std::string_view token)
    {
        auto dot = token.find('.');
        if (dot == std::string_view::npos || dot == 0)
            return std::nullopt;
        int number = 0;
        for (char c : token.substr(0, dot)) {
            if (!is_digit(c))
                return std::nullopt;
            if (number > (std::numeric_limits<int>::max() - (c - '0')) / 10)
                return std::nullopt;
            number = number * 10 + (c - '0');
        }
        auto san = token.substr(dot + 1);
        while (!san.empty() && san.front() == '.')
            san.remove_prefix(1);
        if (!is_san_token(san))
            return std::nullopt;
        return std::pair {number, san};
    }
    // Length of the well-formed UTF-8 sequence starting at text[index], or 0
    // if malformed: bad lead byte, overlong form, surrogate, scalar above
    // U+10FFFF, or truncation (the set lexy's code_point rejects).
    [[nodiscard]] std::size_t utf8_length() const
    {
        auto const byte = [&](std::size_t i) -> unsigned
        {
            return index + i < text.size()
                ? static_cast<unsigned char>(text[index + i])
                : 0U;
        };
        auto const lead = byte(0);
        std::size_t len = 0;
        unsigned lo = 0x80;
        unsigned hi = 0xBF;
        if (lead >= 0xC2 && lead <= 0xDF) {
            len = 2;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            len = 3;
            if (lead == 0xE0)
                lo = 0xA0;
            if (lead == 0xED)
                hi = 0x9F;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            len = 4;
            if (lead == 0xF0)
                lo = 0x90;
            if (lead == 0xF4)
                hi = 0x8F;
        } else {
            return 0;
        }
        if (index + len > text.size() || byte(1) < lo || byte(1) > hi)
            return 0;
        for (std::size_t i = 2; i != len; ++i)
            if (byte(i) < 0x80 || byte(i) > 0xBF)
                return 0;
        return len;
    }
    // Appends the next character (a whole UTF-8 sequence if non-ASCII) to
    // `value`.  Fails with `limit_code` once `value` would exceed `limit`
    // bytes, and with syntax_error at the lead byte on malformed UTF-8.
    [[nodiscard]] auto take_text_char(std::string& value,
                                      std::size_t limit,
                                      pgn::parse_error::code limit_code)
        -> std::optional<pgn::parse_error>
    {
        std::size_t len = 1;
        if (static_cast<unsigned char>(peek()) >= 0x80) {
            len = utf8_length();
            if (len == 0)
                return pgn::parse_error {pgn::parse_error::syntax_error,
                                         location()};
        }
        if (value.size() + len > limit)
            return pgn::parse_error {limit_code, location()};
        for (std::size_t i = 0; i != len; ++i)
            value.push_back(take());
        return std::nullopt;
    }
    auto parse_comment() -> tl::expected<pgn::comment, pgn::parse_error>
    {
        auto where = location();
        take();
        std::string value;
        while (!at_end() && peek() != '}') {
            if (auto err = take_text_char(value,
                                          options.max_comment_bytes,
                                          pgn::parse_error::comment_limit))
                return tl::unexpected(*err);
        }
        if (!take_if('}'))
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error, location()});
        return pgn::comment {std::move(value), where};
    }
    // ; rest-of-line comment: ends at the next line terminator (LF, CRLF,
    // or bare CR — none consumed), so a bare-CR file does not lose the
    // line after a note.  The terminator left behind is whitespace to the
    // caller, and CRLF text no longer leaks a \r into the value.
    auto parse_line_comment() -> tl::expected<pgn::comment, pgn::parse_error>
    {
        auto where = location();
        take();
        std::string value;
        while (!at_end() && peek() != '\n' && peek() != '\r') {
            if (auto err = take_text_char(value,
                                          options.max_comment_bytes,
                                          pgn::parse_error::comment_limit))
                return tl::unexpected(*err);
        }
        return pgn::comment {std::move(value), where};
    }
    auto parse_token()
        -> tl::expected<std::pair<std::string, pgn::source_location>,
                        pgn::parse_error>
    {
        auto where = location();
        std::string value;
        while (!is_boundary(peek())) {
            if (value.size() == options.max_token_bytes)
                return tl::unexpected(pgn::parse_error {
                    pgn::parse_error::token_limit, location()});
            value.push_back(take());
        }
        if (value.empty())
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error, where});
        return std::pair {std::move(value), where};
    }
    auto parse_tag() -> tl::expected<pgn::tag, pgn::parse_error>
    {
        auto where = location();
        take();
        skip_space();
        auto key = parse_token();
        if (!key)
            return tl::unexpected(key.error());
        if (!is_tag_key(key->first))
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error, key->second});
        skip_space();
        if (!take_if('"'))
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error, location()});
        std::string value;
        while (!at_end() && peek() != '"') {
            if (static_cast<unsigned char>(peek()) >= 0x80) {
                if (auto err = take_text_char(value,
                                              options.max_tag_bytes,
                                              pgn::parse_error::tag_limit))
                    return tl::unexpected(*err);
                continue;
            }
            if (value.size() == options.max_tag_bytes)
                return tl::unexpected(
                    pgn::parse_error {pgn::parse_error::tag_limit, location()});
            auto c = take();
            if (c == '\\') {
                if (at_end())
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, location()});
                c = take();
                if (c != '"' && c != '\\')  // only \" and \\ are valid escapes
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, location()});
            }
            value.push_back(c);
        }
        if (!take_if('"'))
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error, location()});
        skip_space();
        if (!take_if(']'))
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error, location()});
        return pgn::tag {std::move(key->first), std::move(value), where};
    }
    static std::optional<pgn::result> result_of(std::string_view token)
    {
        if (token == "1-0")
            return pgn::result::white;
        if (token == "0-1")
            return pgn::result::black;
        if (token == "1/2-1/2")
            return pgn::result::draw;
        if (token == "*")
            return pgn::result::unknown;
        return std::nullopt;
    }
    static std::optional<int> move_number_of(std::string_view token)
    {
        auto dot = token.find('.');
        if (dot == std::string_view::npos || dot == 0)
            return std::nullopt;
        for (auto c : token.substr(0, dot))
            if (c < '0' || c > '9')
                return std::nullopt;
        for (auto c : token.substr(dot))
            if (c != '.')
                return std::nullopt;
        int value = 0;
        for (auto c : token.substr(0, dot)) {
            if (value > (std::numeric_limits<int>::max() - (c - '0')) / 10)
                return std::nullopt;
            value = value * 10 + (c - '0');
        }
        return value;
    }
    void add_comment(pgn::move_node& move, pgn::comment const& comment)
    {
        move.annotations.push_back({pgn::annotation_kind::comment,
                                    comment.text,
                                    {},
                                    0,
                                    comment.location});
        if (move.comment)
            *move.comment += " " + comment.text;
        else
            move.comment = comment.text;
    }
    auto parse_sequence(bool in_variation,
                        std::size_t variation_depth,
                        std::vector<pgn::comment>& leading,
                        std::vector<pgn::comment>* trailing = nullptr)
        -> tl::expected<
            std::pair<std::vector<pgn::move_node>, std::optional<pgn::result>>,
            pgn::parse_error>
    {
        std::vector<pgn::move_node> sequence;
        std::optional<pgn::result> game_result;
        int next_number = 0;
        for (;;) {
            skip_space();
            if (at_end()) {
                if (in_variation)
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, location()});
                return std::pair {std::move(sequence), game_result};
            }
            if (peek() == ')') {
                if (!in_variation)
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, location()});
                take();
                return std::pair {std::move(sequence), game_result};
            }
            if (peek() == '{') {
                auto comment = parse_comment();
                if (!comment)
                    return tl::unexpected(comment.error());
                if (sequence.empty())
                    leading.push_back(std::move(*comment));
                else
                    add_comment(sequence.back(), *comment);
                continue;
            }
            if (peek() == ';') {
                auto comment = parse_line_comment();
                if (!comment)
                    return tl::unexpected(comment.error());
                if (sequence.empty())
                    leading.push_back(std::move(*comment));
                else
                    add_comment(sequence.back(), *comment);
                continue;
            }
            if (peek() == '(') {
                auto where = location();
                if (sequence.empty())
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, where});
                if (++variations > options.max_variations)
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::variation_count_limit, where});
                if (variation_depth == options.max_variation_depth)
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::variation_depth_limit, where});
                take();
                std::vector<pgn::comment> child_leading;
                auto child =
                    parse_sequence(true, variation_depth + 1, child_leading);
                if (!child)
                    return tl::unexpected(child.error());
                if (child->second)
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, where});
                auto& node = sequence.back();
                node.variations.push_back(
                    {std::move(child->first), std::move(child_leading)});
                node.annotations.push_back({pgn::annotation_kind::variation,
                                            {},
                                            {},
                                            node.variations.size() - 1,
                                            where});
                continue;
            }
            if (peek() == '$') {
                auto where = location();
                take();
                auto number = parse_token();
                if (!number || sequence.empty())
                    return tl::unexpected(
                        number
                            ? pgn::parse_error {pgn::parse_error::syntax_error,
                                                where}
                            : number.error());
                int nag = 0;
                for (auto c : number->first) {
                    if (c < '0' || c > '9'
                        || nag > (std::numeric_limits<int>::max() - (c - '0'))
                                / 10)
                        return tl::unexpected(pgn::parse_error {
                            pgn::parse_error::syntax_error, where});
                    nag = nag * 10 + (c - '0');
                }
                if (nag > 255)  // NAGs are 0..255, as in grammar.hpp nag_rule
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, where});
                sequence.back().nags.push_back({nag});
                sequence.back().annotations.push_back(
                    {pgn::annotation_kind::nag, {}, {nag}, 0, where});
                continue;
            }
            auto token = parse_token();
            if (!token)
                return tl::unexpected(token.error());
            if (auto res = result_of(token->first)) {
                if (in_variation)
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, token->second});
                game_result = *res;
                skip_space();
                while (!at_end() && (peek() == '{' || peek() == ';')) {
                    auto comment =
                        peek() == '{' ? parse_comment() : parse_line_comment();
                    if (!comment)
                        return tl::unexpected(comment.error());
                    if (trailing != nullptr)
                        trailing->push_back(std::move(*comment));
                    else
                        return tl::unexpected(pgn::parse_error {
                            pgn::parse_error::syntax_error, comment->location});
                    skip_space();
                }
                if (!at_end())
                    return tl::unexpected(pgn::parse_error {
                        pgn::parse_error::syntax_error, location()});
                return std::pair {std::move(sequence), game_result};
            }
            if (auto number = move_number_of(token->first)) {
                next_number = *number;
                continue;
            }
            if (++moves > options.max_moves)
                return tl::unexpected(pgn::parse_error {
                    pgn::parse_error::move_limit, token->second});
            if (auto glued = split_glued_move(token->first)) {
                next_number = glued->first;
                sequence.push_back({next_number,
                                    std::string {glued->second},
                                    std::nullopt,
                                    {},
                                    {},
                                    {},
                                    token->second});
            } else if (is_san_token(token->first)) {
                sequence.push_back({next_number,
                                    std::move(token->first),
                                    std::nullopt,
                                    {},
                                    {},
                                    {},
                                    token->second});
            } else {
                // Malformed SAN shape (e.g. "<junk>", "...", "0-0") — reject
                // instead of silently storing junk as a move.
                return tl::unexpected(pgn::parse_error {
                    pgn::parse_error::syntax_error, token->second});
            }
            next_number = 0;
        }
    }
    auto parse() -> tl::expected<pgn::game, pgn::parse_error>
    {
        if (text.size() > options.max_game_bytes)
            return failure(pgn::parse_error::input_limit);
        pgn::game game;
        game.location = location();
        skip_space();
        while (peek() == '[') {
            auto tag = parse_tag();
            if (!tag)
                return tl::unexpected(tag.error());
            game.tags.push_back(std::move(*tag));
            skip_space();
            // A ';' comment in the tag section becomes a leading comment
            // and must not end the tag loop while more tag pairs follow.
            // A '{...}' comment there is not accepted at all: it ends the
            // tag loop and the following tag pair fails, on both parsers.
            // The '{...}' placement parity exists only in the movetext
            // region, where parse_sequence treats the two alike.  The eager
            // grammar skips ';' as whitespace between tag_list items.
            while (peek() == ';') {
                auto comment = parse_line_comment();
                if (!comment)
                    return tl::unexpected(comment.error());
                game.leading_comments.push_back(std::move(*comment));
                skip_space();
            }
        }
        if (game.tags.empty())
            return failure(pgn::parse_error::syntax_error);
        auto moves_result = parse_sequence(
            false, 0, game.leading_comments, &game.trailing_comments);
        if (!moves_result)
            return tl::unexpected(moves_result.error());
        if (!moves_result->second)
            return failure(pgn::parse_error::syntax_error);
        game.moves = std::move(moves_result->first);
        game.result = *moves_result->second;
        return game;
    }
};

static auto parse_one_game(std::string_view slice,
                           pgn::parse_options const& options = {},
                           pgn::source_location start = {})
    -> tl::expected<pgn::game, pgn::parse_error>
{
    return fidelity_parser {slice, options, start}.parse();
}

}  // namespace

// ── Eager parsers
// ─────────────────────────────────────────────────────────────

auto pgn::parse_file(std::filesystem::path const& path)
    -> tl::expected<std::vector<pgn::game>, pgn::parse_error>
{
    auto file = lexy::read_file<lexy::utf8_encoding>(path.c_str());
    if (!file)
        return tl::unexpected(parse_error {parse_error::file_not_found});

    auto result =
        lexy::parse<pgn::grammar::pgn_file>(file.buffer(), no_stderr_errors);

    if (!result.has_value() || result.error_count() > 0)
        return tl::unexpected(parse_error {parse_error::syntax_error});

    return std::move(result).value();
}

auto pgn::parse_file(std::filesystem::path const& path,
                     std::string& diagnostics)
    -> tl::expected<std::vector<pgn::game>, pgn::parse_error>
{
    auto file = lexy::read_file<lexy::utf8_encoding>(path.c_str());
    if (!file)
        return tl::unexpected(parse_error {parse_error::file_not_found});

    auto sink = lexy_ext::report_error.path(path.c_str())
                    .to(std::back_inserter(diagnostics));
    auto result = lexy::parse<pgn::grammar::pgn_file>(file.buffer(), sink);

    if (!result.has_value() || result.error_count() > 0)
        return tl::unexpected(parse_error {parse_error::syntax_error});

    return std::move(result).value();
}

auto pgn::parse_string(std::string_view input)
    -> tl::expected<std::vector<pgn::game>, pgn::parse_error>
{
    auto in =
        lexy::string_input<lexy::utf8_encoding>(input.data(), input.size());

    auto result = lexy::parse<pgn::grammar::pgn_file>(in, no_stderr_errors);

    if (!result.has_value() || result.error_count() > 0)
        return tl::unexpected(parse_error {parse_error::syntax_error});

    return std::move(result).value();
}

auto pgn::parse_string(std::string_view input, std::string& diagnostics)
    -> tl::expected<std::vector<pgn::game>, pgn::parse_error>
{
    auto in =
        lexy::string_input<lexy::utf8_encoding>(input.data(), input.size());

    auto sink = lexy_ext::report_error.to(std::back_inserter(diagnostics));
    auto result = lexy::parse<pgn::grammar::pgn_file>(in, sink);

    if (!result.has_value() || result.error_count() > 0)
        return tl::unexpected(parse_error {parse_error::syntax_error});

    return std::move(result).value();
}

// ── Game-boundary splitter (shared by game_stream and import_stream)
// ──────────
//
// Splits the next game record off the front of `sv`.  A record ends at the
// first plausible inter-game boundary:
//
//   • a blank line (LF, CRLF, or mixed endings) followed, after inter-game
//     gap content, by a tag pair '[' at column one, or
//   • a line break directly followed by '[' at column one once the record's
//     movetext result token (1-0, 0-1, 1/2-1/2, *) has been seen — this
//     splits adjacent games that share no blank separator line.
//
// A blank line followed by '[' at column one ends the record even inside an
// unclosed '(' variation: valid movetext never has a bare '[' outside a
// comment or quote, so this only recovers malformed games. At EOF only, an
// unclosed brace comment has a narrower fallback: the restart must begin
// after a blank line with one complete syntactically valid tag pair. This is
// deliberately a recovery heuristic, not proof that the brace was malformed.
//
// The inter-game gap may contain whitespace and '%' escape lines; those are
// never part of either game slice (leniently, they may be indented).  Inside
// a record only column-one '%' lines are escape lines — column one follows
// any line ending, LF, CRLF, or a bare CR — matching the grammar's percent
// profile.  Splitting never happens inside brace comments, quoted tag
// values, ';' rest-of-line comments, or '%' escape lines.
//
// pgn_split_scan() is resumable: `st` carries the scan position plus the
// comment/quote/line-skip context, so callers feeding the buffer one chunk
// at a time never rescan bytes they already examined.  With raw=true the
// comment/quote/';' suppression is switched off and only the blank-line
// boundary is honored; that is the bounded resynchronization mode
// game_stream uses once a record has outgrown max_game_bytes (the data is
// known-unframeable there, so a plausible restart wins over strict
// correctness).  pgn_split_game() is the one-shot wrapper kept for
// import_stream.

namespace
{

struct split_scan
{
    std::size_t pos = 0;  // next byte to examine (offset into sv)
    bool in_line_skip = false;  // inside a ';' note or '%' escape line
    bool in_brace = false;  // inside { ... }
    bool in_quote = false;  // inside " ..."
    bool quote_escape = false;  // inside "..." right after a backslash
    bool in_gap = false;  // after a blank line, inside the gap
    bool in_token = false;  // continue a non-result token across reads
    bool seen_result = false;  // top-level result token seen in this record
    std::size_t variation_depth = 0;
    std::size_t gap_slice_end = 0;  // record end once the gap confirms
    std::size_t unclosed_from = 0;  // where the open comment/quote began

    // EOF-only recovery candidate inside an open brace comment. The complete
    // tag pair requirement avoids treating arbitrary '[' comment text as a
    // new record. A closing '}' discards the candidate so normal framing wins.
    enum class tag_candidate_state
    {
        none,
        whitespace,
        key,
        after_key,
        value,
        escape,
        after_value,
        complete,
        invalid,
    };
    bool brace_newline = false;  // previous line was empty so far (\n [\r]*)
    bool brace_gap = false;  // after a blank line inside the brace
    std::size_t brace_gap_end = 0;  // slice end once the candidate confirms
    std::size_t brace_candidate_slice_end = 0;
    std::size_t brace_candidate_boundary = 0;
    tag_candidate_state brace_tag = tag_candidate_state::none;
    bool brace_tag_percent = false;
    bool brace_tag_line_start = false;
    unsigned brace_utf8_remaining = 0;
    unsigned brace_utf8_lo = 0x80;
    unsigned brace_utf8_hi = 0xBF;
    bool brace_hit_found = false;
    std::size_t brace_hit_slice_end = 0;
    std::size_t brace_hit_boundary = 0;

    bool unclosed() const { return in_brace || in_quote || in_line_skip; }
};

struct split_result
{
    bool found = false;
    std::size_t slice_end = 0;  // end of the record slice within sv
    std::size_t boundary = 0;  // start of the next record within sv
};

constexpr std::size_t result_undecided = static_cast<std::size_t>(-1);

bool is_frame_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool is_tag_key_start(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool is_tag_key_continue(char c)
{
    return is_tag_key_start(c) || (c >= '0' && c <= '9');
}

// Incrementally validate one tag pair with the same lexical rules as
// grammar::tag_pair: identifier key, quoted UTF-8 value, and only \" or \\.
// It consumes each byte once while the splitter scans the unterminated brace.
void scan_brace_tag_candidate(split_scan& st, char c)
{
    using state = split_scan::tag_candidate_state;
    if (st.brace_tag == state::none || st.brace_tag == state::complete
        || st.brace_tag == state::invalid)
        return;
    if (st.brace_tag_percent) {
        if (c == '\n' || c == '\r') {
            st.brace_tag_percent = false;
            st.brace_tag_line_start = true;
        } else {
            st.brace_tag_line_start = false;
        }
        return;
    }
    auto whitespace = [&](state next)
    {
        if (is_frame_space(c)) {
            st.brace_tag = next;
            st.brace_tag_line_start = c == '\n';
            return true;
        }
        if (c == '%' && st.brace_tag_line_start) {
            st.brace_tag = next;
            st.brace_tag_percent = true;
            st.brace_tag_line_start = false;
            return true;
        }
        return false;
    };
    if (st.brace_tag == state::whitespace) {
        if (whitespace(state::whitespace))
            return;
        st.brace_tag = is_tag_key_start(c) ? state::key : state::invalid;
    } else if (st.brace_tag == state::key) {
        if (is_tag_key_continue(c)) {
            st.brace_tag_line_start = false;
            return;
        }
        if (whitespace(state::after_key))
            return;
        st.brace_tag = c == '"' ? state::value : state::invalid;
    } else if (st.brace_tag == state::after_key) {
        if (whitespace(state::after_key))
            return;
        st.brace_tag = c == '"' ? state::value : state::invalid;
    } else if (st.brace_tag == state::escape) {
        st.brace_tag = (c == '"' || c == '\\') ? state::value : state::invalid;
    } else if (st.brace_tag == state::after_value) {
        if (whitespace(state::after_value))
            return;
        st.brace_tag = c == ']' ? state::complete : state::invalid;
    } else {  // value
        auto const byte = static_cast<unsigned char>(c);
        if (st.brace_utf8_remaining != 0) {
            if (byte < st.brace_utf8_lo || byte > st.brace_utf8_hi) {
                st.brace_tag = state::invalid;
                return;
            }
            --st.brace_utf8_remaining;
            st.brace_utf8_lo = 0x80;
            st.brace_utf8_hi = 0xBF;
            st.brace_tag_line_start = false;
            return;
        }
        if (c == '"') {
            st.brace_tag = state::after_value;
        } else if (c == '\\') {
            st.brace_tag = state::escape;
        } else if (byte >= 0x80) {
            st.brace_utf8_lo = 0x80;
            st.brace_utf8_hi = 0xBF;
            if (byte >= 0xC2 && byte <= 0xDF) {
                st.brace_utf8_remaining = 1;
            } else if (byte >= 0xE0 && byte <= 0xEF) {
                st.brace_utf8_remaining = 2;
                st.brace_utf8_lo = byte == 0xE0 ? 0xA0 : 0x80;
                st.brace_utf8_hi = byte == 0xED ? 0x9F : 0xBF;
            } else if (byte >= 0xF0 && byte <= 0xF4) {
                st.brace_utf8_remaining = 3;
                st.brace_utf8_lo = byte == 0xF0 ? 0x90 : 0x80;
                st.brace_utf8_hi = byte == 0xF4 ? 0x8F : 0xBF;
            } else {
                st.brace_tag = state::invalid;
            }
        }
    }
    st.brace_tag_line_start = c == '\n';
}

// Characters that terminate a movetext token for framing purposes.
bool is_token_special(char c)
{
    return is_frame_space(c) || c == '"' || c == '{' || c == '}' || c == '('
        || c == ')' || c == '[' || c == ']' || c == ';';
}

// True where a '%' escape line may start: at the beginning of the scanned
// data or right after a line ending.  CRLF endings are covered by their LF;
// the sv[pos - 1] == '\r' case exists only in files with bare-CR lines.
bool is_line_start(std::string_view sv, std::size_t pos)
{
    return pos == 0 || sv[pos - 1] == '\n' || sv[pos - 1] == '\r';
}

// Length of the result token at sv[pos] (1, 3 or 7), 0 when the byte cannot
// start one, or result_undecided when the delimiter is still beyond the
// buffer end (the caller then stops and resumes once more data arrived).
std::size_t result_token_len(std::string_view sv, std::size_t pos)
{
    auto const c = sv[pos];
    if (c != '1' && c != '0' && c != '*')
        return 0;
    for (auto lit : {"1/2-1/2", "1-0", "0-1", "*"}) {
        auto const token = std::string_view {lit};
        if (token.front() != c)
            continue;
        auto const avail = sv.size() - pos;
        if (avail < token.size() + 1) {
            auto const visible = avail < token.size() ? avail : token.size();
            if (sv.substr(pos, visible) == token.substr(0, visible))
                return result_undecided;
            continue;
        }
        if (sv.substr(pos, token.size()) != token)
            continue;
        return is_token_special(sv[pos + token.size()]) ? token.size() : 0;
    }
    return 0;
}

split_result pgn_split_scan(std::string_view sv, split_scan& st, bool raw)
{
    auto const size = sv.size();
    while (st.pos < size) {
        auto const pos = st.pos;
        auto const c = sv[pos];

        // A ';' note or a '%' escape line ends at the newline itself or at
        // a bare CR, either of which then falls through to the boundary
        // checks below.
        if (st.in_line_skip && c != '\n' && c != '\r') {
            ++st.pos;
            continue;
        }
        st.in_line_skip = false;

        if (!raw && st.in_brace) {
            if (c == '}') {
                st.in_brace = false;
                st.brace_newline = st.brace_gap = false;
                st.brace_tag = split_scan::tag_candidate_state::none;
                st.brace_hit_found = false;
            } else {
                bool starts_tag_candidate = false;
                if (st.brace_gap) {
                    if (c == '[') {
                        st.brace_tag =
                            split_scan::tag_candidate_state::whitespace;
                        st.brace_tag_percent = false;
                        st.brace_tag_line_start = false;
                        st.brace_utf8_remaining = 0;
                        st.brace_candidate_slice_end = st.brace_gap_end;
                        st.brace_candidate_boundary = pos;
                        st.brace_gap = false;
                        starts_tag_candidate = true;
                    } else if (!is_frame_space(c)) {
                        st.brace_gap = false;
                    }
                } else if (c == '\n') {
                    if (st.brace_newline) {
                        st.brace_gap = true;
                        st.brace_gap_end = pos + 1;
                        st.brace_newline = false;
                    } else {
                        st.brace_newline = true;
                    }
                } else if (c != '\r') {
                    st.brace_newline = false;
                }
                if (!starts_tag_candidate)
                    scan_brace_tag_candidate(st, c);
                if (st.brace_tag == split_scan::tag_candidate_state::complete
                    && !st.brace_hit_found)
                {
                    st.brace_hit_found = true;
                    st.brace_hit_slice_end = st.brace_candidate_slice_end;
                    st.brace_hit_boundary = st.brace_candidate_boundary;
                }
            }
            ++st.pos;
            continue;
        }
        if (!raw && st.in_quote) {
            if (st.quote_escape) {
                st.quote_escape = false;
            } else if (c == '\\') {
                st.quote_escape = true;
            } else if (c == '"') {
                st.in_quote = false;
            }
            ++st.pos;
            continue;
        }
        if (st.in_gap) {
            if (is_frame_space(c)) {
                ++st.pos;
                continue;
            }
            if (c == '%') {  // lenient: gap escape lines may be indented
                st.in_line_skip = true;
                st.unclosed_from = pos;
                ++st.pos;
                continue;
            }
            if (c == '[')
                return {true, st.gap_slice_end, pos};
            st.in_gap = false;  // not a boundary after all
            continue;
        }
        if (st.in_token) {
            if (!is_token_special(c)) {
                ++st.pos;
                continue;
            }
            st.in_token = false;
        }
        if (!raw && st.seen_result && c == '[' && st.variation_depth == 0)
            return {true, pos, pos};
        if (c == '\n') {
            if (pos + 1 >= size)
                return {};  // need more data to decide
            auto b1 = pos + 1;
            if (sv[b1] == '\r') {
                if (b1 + 1 >= size)
                    return {};
                ++b1;
            }
            if (sv[b1] == '\n') {  // blank line: the inter-game gap starts here
                st.in_gap = true;
                st.gap_slice_end = b1 + 1;
                st.pos = b1 + 1;
                continue;
            }
            ++st.pos;
            continue;
        }
        if (is_frame_space(c)) {
            ++st.pos;
            continue;
        }

        if (raw) {
            // Resynchronization: no comment/quote tracking, no result
            // tokens — just the blank-line boundary handled above.
            if (c == '%' && is_line_start(sv, pos)) {
                st.in_line_skip = true;
                st.unclosed_from = pos;
                ++st.pos;
                continue;
            }
            if (is_token_special(c)) {
                ++st.pos;
                continue;
            }
            while (st.pos < size && !is_token_special(sv[st.pos]))
                ++st.pos;  // no retreat: raw rescans make no token decisions
            continue;
        }
        if (c == '{') {
            st.in_brace = true;
            st.unclosed_from = pos;
            ++st.pos;
            continue;
        }
        if (c == '"') {
            st.in_quote = true;
            st.unclosed_from = pos;
            ++st.pos;
            continue;
        }
        if (c == ';') {
            st.in_line_skip = true;
            st.unclosed_from = pos;
            ++st.pos;
            continue;
        }
        if (c == '%' && is_line_start(sv, pos)) {
            st.in_line_skip = true;  // column-one escape lines only
            st.unclosed_from = pos;
            ++st.pos;
            continue;
        }
        if (is_token_special(c)) {
            if (c == '(')
                ++st.variation_depth;
            else if (c == ')' && st.variation_depth != 0)
                --st.variation_depth;
            ++st.pos;
            continue;
        }
        auto const len = result_token_len(sv, pos);
        if (len == result_undecided)
            return {};  // need more data to decide
        if (len != 0) {
            if (st.variation_depth == 0)
                st.seen_result = true;
            st.pos = pos + len;
            continue;
        }
        st.in_token = true;
        ++st.pos;
    }
    return {};  // no boundary in the data buffered so far
}

}  // namespace

// import_stream rescans the buffered window after each refill. The one-shot
// scanner keeps no state between calls and only accepts confirmed boundaries.
//
// This recognizes the normal framing grammar only.  In particular, it does
// not apply the EOF-only unterminated-brace recovery heuristic; that belongs to
// game_stream, whose error/recovery limits require it.
static std::optional<std::pair<std::string_view, std::string_view>>
pgn_split_game_fast(std::string_view sv)
{
    // Most imported databases use a plain LF blank line between games. Probe
    // only this fixed-size prefix: an absent LF delimiter must not make each
    // istream refill search the complete unconsumed archive (notably CRLF
    // archives). Anything outside the prefix, or any ambiguity within it,
    // falls through to the one-shot scanner on the original view.
    constexpr std::size_t probe_bytes = 4096;
    auto const probe =
        sv.substr(0, sv.size() < probe_bytes ? sv.size() : probe_bytes);
    auto const boundary = probe.find("\n\n[");
    if (boundary == std::string_view::npos)
        return std::nullopt;

    // Inspect no farther than the candidate. A carriage return may introduce
    // a CRLF or mixed-ending boundary which this LF-only proof cannot order.
    // Braces, line comments, variations, and percent escapes likewise need
    // the scanner's state before this hit can be trusted.
    auto const prefix = probe.substr(0, boundary);
    if (prefix.find('\r') != std::string_view::npos)
        return std::nullopt;
    auto const first_gap = prefix.find("\n\n");
    auto const last_bracket = prefix.rfind('[');
    bool possible_result = false;
    for (std::size_t pos = 0; pos < prefix.size();) {
        auto const hit = prefix.find_first_of("\"\\\\{;(%[", pos);
        if (hit == std::string_view::npos)
            break;
        // An earlier '[' can start a game after a gap or a result token,
        // including on the same line. Ignore result-like bytes inside quotes.
        if (last_bracket != std::string_view::npos && pos < last_bracket
            && prefix.substr(pos, hit - pos).find_first_of("01*")
                != std::string_view::npos)
            possible_result = true;
        if (prefix[hit] == '[') {
            if (hit > first_gap || possible_result)
                return std::nullopt;
            pos = hit + 1;
        } else if (prefix[hit] == '"') {
            pos = hit + 1;
            for (;;) {
                auto const end = prefix.find_first_of("\"\\\\", pos);
                if (end == std::string_view::npos)
                    return std::nullopt;
                if (prefix[end] == '"') {
                    pos = end + 1;
                    break;
                }
                pos = end
                    + 2;  // skip the escaped byte, not the next special byte
            }
        } else {
            return std::nullopt;
        }
    }
    // End the slice at the first blank line in the trailing whitespace run,
    // not at the final delimiter. The probe includes that delimiter, so the
    // search always succeeds, even if the earlier blank line overlaps it.
    auto run_start = prefix.size();
    while (run_start > 0 && is_frame_space(prefix[run_start - 1]))
        --run_start;
    auto const slice_end = probe.find("\n\n", run_start) + 2;
    return std::pair {sv.substr(0, slice_end), sv.substr(boundary + 2)};
}

static std::pair<std::string_view, std::string_view> pgn_split_game(
    std::string_view sv)
{
    if (auto const fast = pgn_split_game_fast(sv))
        return *fast;

    auto const size = sv.size();
    auto result_at = [&](std::size_t pos)
    {
        auto const follows_token = [&](std::size_t len)
        { return pos + len < size && is_token_special(sv[pos + len]); };
        if (sv[pos] == '*' && follows_token(1))
            return true;
        if (sv[pos] == '1') {
            if (pos + 3 <= size && sv.substr(pos, 3) == "1-0"
                && follows_token(3))
                return true;
            if (pos + 7 <= size && sv.substr(pos, 7) == "1/2-1/2"
                && follows_token(7))
                return true;
        }
        return sv[pos] == '0' && pos + 3 <= size && sv.substr(pos, 3) == "0-1"
            && follows_token(3);
    };

    bool in_brace = false;
    bool in_quote = false;
    bool quote_escape = false;
    bool in_line_skip = false;
    bool in_token = false;
    bool seen_result = false;
    std::size_t variation_depth = 0;

    for (std::size_t pos = 0; pos < size;) {
        auto const c = sv[pos];
        // ';' notes and '%' escape lines end at CR or LF.
        if (in_line_skip) {
            if (c != '\n' && c != '\r') {
                ++pos;
                continue;
            }
            in_line_skip = false;
        }
        if (in_brace) {
            if (c == '}')
                in_brace = false;
            ++pos;
            continue;
        }
        if (in_quote) {
            if (quote_escape)
                quote_escape = false;
            else if (c == '\\')
                quote_escape = true;
            else if (c == '"')
                in_quote = false;
            ++pos;
            continue;
        }
        if (in_token) {
            if (!is_token_special(c)) {
                ++pos;
                continue;
            }
            in_token = false;
        }
        if (seen_result && variation_depth == 0 && c == '[')
            return {sv.substr(0, pos), sv.substr(pos)};
        if (c == '\n') {
            auto next = pos + 1;
            if (next < size && sv[next] == '\r')
                ++next;
            if (next < size && sv[next] == '\n') {
                auto const slice_end = next + 1;
                ++next;
                for (;;) {
                    while (next < size && is_frame_space(sv[next]))
                        ++next;
                    if (next == size || sv[next] != '%')
                        break;
                    while (next < size && sv[next] != '\n' && sv[next] != '\r')
                        ++next;
                    if (next < size)
                        ++next;
                }
                if (next < size && sv[next] == '[')
                    return {sv.substr(0, slice_end), sv.substr(next)};
                pos = next;  // Do not reinterpret escape lines from the gap.
                continue;
            }
            ++pos;
            continue;
        }
        if (is_frame_space(c)) {
            ++pos;
            continue;
        }
        if (c == '{') {
            in_brace = true;
            ++pos;
            continue;
        }
        if (c == '"') {
            in_quote = true;
            ++pos;
            continue;
        }
        if (c == ';' || (c == '%' && is_line_start(sv, pos))) {
            in_line_skip = true;
            ++pos;
            continue;
        }
        if (is_token_special(c)) {
            if (c == '(')
                ++variation_depth;
            else if (c == ')' && variation_depth != 0)
                --variation_depth;
            ++pos;
            continue;
        }
        if (result_at(pos)) {
            if (variation_depth == 0)
                seen_result = true;
            while (pos < size && !is_token_special(sv[pos]))
                ++pos;
            continue;
        }
        in_token = true;
        ++pos;
    }
    return {sv, {}};
}

// ── game_stream
// ───────────────────────────────────────────────────────────────

struct pgn::game_stream::impl
{
    // ── Data window ────────────────────────────────────────────────
    // istream mode retains owned_buf[buf_start, end); the path and
    // string_view modes borrow their bytes via src/remaining.

    std::string owned_buf;
    std::size_t buf_start = 0;
    std::string read_chunk;  // reused: no allocation per read
    std::istream* input = nullptr;
    bool input_eof = false;
    parse_options options {};

    std::string_view src;
    std::string_view remaining;
    source_location located_at {0, 1, 1};  // location of src[located_upto]
    std::size_t located_upto = 0;
    source_location buffer_location {0, 1, 1};  // location of pending()[0]
    // True when the last consumed byte was a CR at the window edge: the
    // refill that follows decides whether it ended a line of its own.
    bool cr_pending = false;

    // ── Framing scan ────────────────────────────────────────────────
    bool leading_gap = true;
    bool escape_line = false;
    split_scan scan;  // record scan; resumes across reads
    split_scan rescan;  // recovery rescan (raw mode)
    split_result recovery_hit;  // fallback if normal framing cannot finish
    bool recovering = false;
    source_location recovery_loc {};

    std::size_t current_offset {0};
    tl::expected<game, parse_error> current;
    bool done = false;
    bool last_item = false;  // visible until the iterator advances

    [[nodiscard]] std::string_view pending() const
    {
        if (input != nullptr)
            return std::string_view {owned_buf}.substr(buf_start);
        return remaining;
    }

    [[nodiscard]] source_location record_location() const
    {
        return input != nullptr ? buffer_location : located_at;
    }

    // Drops `count` bytes from the front of the window, tracking the exact
    // line/column of the new front; total work stays linear in the stream.
    void consume(std::size_t count)
    {
        if (input == nullptr) {
            // The whole input is visible, so a CR at the end of it is bare.
            for (std::size_t i = 0; i != count; ++i) {
                auto const c = src[located_upto];
                if (c == '\n'
                    || (c == '\r'
                        && (located_upto + 1 == src.size()
                            || src[located_upto + 1] != '\n')))
                {
                    ++located_at.line;
                    located_at.column = 1;
                } else if (c == '\r') {
                    located_at.column = 1;
                } else {
                    ++located_at.column;
                }
                ++located_upto;
            }
            located_at.byte_offset = located_upto;
            remaining = remaining.substr(count);
            return;
        }
        auto const p = std::string_view {owned_buf}.substr(buf_start);
        // A CR consumed at the window edge could not be classified yet; the
        // byte after it may have arrived with the latest refill.  The call
        // may carry zero new consumed bytes — the gap skip can also break
        // with nothing to consume once the first record byte shows up.
        if (cr_pending && !p.empty()) {
            if (p[0] != '\n')
                ++buffer_location.line;  // the CR was a bare line ending
            cr_pending = false;
        }
        for (std::size_t i = 0; i != count; ++i) {
            auto const c = p[i];
            ++buffer_location.byte_offset;
            if (c == '\n') {
                ++buffer_location.line;
                buffer_location.column = 1;
            } else if (c == '\r') {
                if (i + 1 < p.size()) {
                    if (p[i + 1] != '\n')
                        ++buffer_location.line;  // a bare CR
                } else {
                    cr_pending = true;  // decide when the next byte arrives
                }
                buffer_location.column = 1;
            } else {
                ++buffer_location.column;
            }
        }
        buf_start += count;
        // Amortized compaction: erase the consumed prefix only once it is at
        // least half the buffer, so each byte is moved O(1) times overall.
        if (buf_start >= 4096 && buf_start * 2 >= owned_buf.size()) {
            owned_buf.erase(0, buf_start);
            buf_start = 0;
        }
    }

    bool read_more()
    {
        if (input == nullptr || input_eof)
            return false;
        auto const n = static_cast<std::streamsize>(read_chunk.size());
        input->read(read_chunk.data(), n);
        auto const count = input->gcount();
        if (count > 0) {
            owned_buf.append(read_chunk.data(),
                             static_cast<std::size_t>(count));
            return true;
        }
        input_eof = true;
        // No byte can follow a window-edge CR any more, so it was a bare
        // line ending.  Nothing observable comes after the remaining gap,
        // but the io_error location stays exact.
        if (cr_pending) {
            ++buffer_location.line;
            cr_pending = false;
        }
        return false;
    }

    void reset_record_scan()
    {
        scan = split_scan {};
        rescan = split_scan {};
        recovery_hit = split_result {};
        recovering = false;
    }

    // Leading whitespace, escape lines and ';' comments need not be kept
    // in the window.
    bool skip_leading_gap()
    {
        for (;;) {
            auto const p = pending();
            std::size_t n = 0;
            for (; n < p.size(); ++n) {
                auto const c = p[n];
                // Both line kinds end at any line ending.
                if (escape_line) {
                    escape_line = c != '\n' && c != '\r';
                } else if (c == '%' || c == ';') {
                    escape_line = true;
                } else if (!is_frame_space(c)) {
                    leading_gap = false;
                    break;
                }
            }
            consume(n);
            if (!leading_gap)
                return true;
            if (!read_more())
                return false;
        }
    }

    [[nodiscard]] bool input_failed() const
    {
        return input != nullptr && input->fail() && !input->eof();
    }

    // Recovery bookkeeping for an oversized record: where the raw rescan
    // starts, and the exact byte/line/column where the game budget ran out.
    void begin_recovery(std::string_view p, source_location record_start)
    {
        recovering = true;
        rescan.pos =
            scan.unclosed() ? scan.unclosed_from : options.max_game_bytes;
        auto loc = record_start;
        auto const limit = options.max_game_bytes;
        std::size_t last_newline = 0;
        bool any_newline = false;
        for (std::size_t i = 0; i != limit; ++i) {
            // A bare CR ends the line like an LF; a CRLF counts at its LF.
            if (p[i] == '\n' || (p[i] == '\r' && p[i + 1] != '\n')) {
                ++loc.line;
                last_newline = i;
                any_newline = true;
            }
        }
        if (any_newline)
            loc.column = limit - last_newline;
        else
            loc.column = record_start.column + limit;
        loc.byte_offset += limit;
        recovery_loc = loc;
    }

    // An oversized record is never parsed or retained; one input_limit item
    // at the record's opening '[' says all there is to say about it.
    void yield_oversized(source_location start)
    {
        current = tl::unexpected(parse_error {parse_error::input_limit, start});
    }
    void advance()
    {
        if (last_item) {
            done = true;
            return;
        }
        if (done)
            return;
        if (leading_gap && !skip_leading_gap()) {
            if (input_failed()) {
                current_offset = record_location().byte_offset;
                current = tl::unexpected(
                    parse_error {parse_error::io_error, record_location()});
                last_item = true;
            } else {
                done = true;
            }
            return;
        }
        auto const budget = options.max_game_bytes + options.max_recovery_bytes;
        for (;;) {
            auto const p = pending();
            // Include the byte at each boundary so a '[' there can be seen.
            auto const window = p.size() > budget ? p.substr(0, budget + 1) : p;
            if (!recovering && p.size() > options.max_game_bytes) {
                // Save the framing state at a fixed offset, not at whichever
                // byte the last read happened to end on.
                auto const prefix =
                    window.substr(0, options.max_game_bytes + 1);
                auto const r = pgn_split_scan(prefix, scan, false);
                if (!r.found)
                    begin_recovery(prefix, record_location());
            }
            auto const r = pgn_split_scan(window, scan, false);

            if (r.found) {
                auto const slice = p.substr(0, r.slice_end);
                auto const start = record_location();
                if (slice.size() > options.max_game_bytes)
                    yield_oversized(start);
                else
                    current = parse_one_game(slice, options, start);
                current_offset = start.byte_offset;
                consume(r.boundary);
                reset_record_scan();
                return;
            }

            if (recovering && !recovery_hit.found)
                recovery_hit = pgn_split_scan(window, rescan, true);

            // Give normal framing priority through the bounded window. A
            // raw hit can be tag-like text in a comment that closes later.
            auto const budget_exhausted = p.size() > budget;
            if (!budget_exhausted && read_more())
                continue;
            if (recovery_hit.found && !input_failed()
                && (budget_exhausted || scan.in_brace || scan.in_quote))
            {
                auto const start = record_location();
                yield_oversized(start);
                current_offset = start.byte_offset;
                consume(recovery_hit.boundary);
                reset_record_scan();
                return;
            }
            if (budget_exhausted) {
                current_offset = record_location().byte_offset;
                current = tl::unexpected(
                    parse_error {parse_error::recovery_limit, recovery_loc});
                last_item = true;
                return;
            }

            // Data ended inside a brace comment that never closed: restart
            // only at the first blank-line candidate with a complete valid
            // tag pair. The preceding slice is parsed normally and reports
            // its syntax error.
            if (!recovering && scan.in_brace && scan.brace_hit_found
                && !input_failed())
            {
                auto const start = record_location();
                current = parse_one_game(
                    p.substr(0, scan.brace_hit_slice_end), options, start);
                current_offset = start.byte_offset;
                consume(scan.brace_hit_boundary);
                reset_record_scan();
                return;
            }

            auto const start = record_location();
            current_offset = start.byte_offset;
            if (input_failed()) {
                current =
                    tl::unexpected(parse_error {parse_error::io_error, start});
            } else {
                auto const slice_end =
                    scan.in_gap ? scan.gap_slice_end : p.size();
                if (slice_end == 0) {
                    done = true;
                    return;
                }
                auto const slice = p.substr(0, slice_end);
                if (slice.size() > options.max_game_bytes)
                    yield_oversized(start);
                else
                    current = parse_one_game(slice, options, start);
            }
            last_item = true;
            return;
        }
    }
};

// ── Constructors / destructor
// ─────────────────────────────────────────────────

pgn::game_stream::game_stream(std::filesystem::path const& path)
    : impl_(std::make_unique<impl>())
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        impl_->current =
            tl::unexpected(parse_error {parse_error::file_not_found});
        impl_->last_item = true;
        return;
    }
    auto pos = f.tellg();
    if (pos < 0) {
        impl_->current =
            tl::unexpected(parse_error {parse_error::file_not_found});
        impl_->last_item = true;
        return;
    }
    auto size = static_cast<std::size_t>(pos);
    impl_->owned_buf.resize(size);
    f.seekg(0);
    if (!f.read(impl_->owned_buf.data(), static_cast<std::streamsize>(size))) {
        impl_->current =
            tl::unexpected(parse_error {parse_error::file_not_found});
        impl_->last_item = true;
        return;
    }
    impl_->src = impl_->owned_buf;
    impl_->remaining = impl_->owned_buf;
    impl_->advance();
}

pgn::game_stream::game_stream(std::string_view input)
    : impl_(std::make_unique<impl>())
{
    impl_->src = input;
    impl_->remaining = input;
    impl_->advance();
}

pgn::game_stream::game_stream(std::istream& input, parse_options options)
    : impl_(std::make_unique<impl>())
{
    impl_->input = &input;
    impl_->options = options;
    if (options.input_buffer_bytes == 0U || options.max_game_bytes == 0U
        || options.max_recovery_bytes == 0U
        || options.input_buffer_bytes > static_cast<std::size_t>(
               std::numeric_limits<std::streamsize>::max())
        || options.max_game_bytes > std::numeric_limits<std::size_t>::max()
                - options.max_recovery_bytes)
    {
        impl_->current = tl::unexpected(parse_error {parse_error::input_limit});
        impl_->last_item = true;
        return;
    }
    impl_->read_chunk.resize(options.input_buffer_bytes);
    impl_->advance();
}

pgn::game_stream::~game_stream() = default;

pgn::game_stream::game_stream(game_stream&&) noexcept = default;
pgn::game_stream& pgn::game_stream::operator=(game_stream&&) noexcept = default;

// ── Iterator
// ──────────────────────────────────────────────────────────────────

pgn::game_stream::iterator pgn::game_stream::begin()
{
    return iterator {impl_.get()};
}

pgn::game_stream::iterator::reference
pgn::game_stream::iterator::operator*() noexcept
{
    return impl_->current;
}

pgn::game_stream::iterator::pointer
pgn::game_stream::iterator::operator->() noexcept
{
    return &impl_->current;
}

pgn::game_stream::iterator& pgn::game_stream::iterator::operator++()
{
    impl_->advance();
    return *this;
}

bool pgn::game_stream::iterator::operator==(
    std::default_sentinel_t) const noexcept
{
    return impl_ == nullptr || impl_->done;
}

std::size_t pgn::game_stream::iterator::byte_offset() const noexcept
{
    return impl_ ? impl_->current_offset : 0;
}

// ── Import scanner (hand-rolled, zero-allocation for string data)
// ─────────────
//
// Parses a single game slice into a pgn::import_game.  All string_view fields
// point into the slice (which itself points into the owning buffer).
//
// Only the main line is parsed.  Variations, brace and semicolon comments,
// and NAGs are consumed and discarded.
//
// Tag values are returned as raw bytes between the outer quotes; backslash
// escape sequences (e.g. \") are NOT unescaped.

namespace
{

using Cptr = const char*;

static void iscan_skip_ws(Cptr& p, Cptr end)
{
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            ++p;
        // '%' escape lines and ';' notes end at CR or LF, so bare-CR
        // files keep the next line.
        if (p < end && (*p == '%' || *p == ';')) {
            while (p < end && *p != '\n' && *p != '\r')
                ++p;
            continue;
        }
        break;
    }
}

static void iscan_skip_comment(Cptr& p, Cptr end)
{
    ++p;  // consume '{'
    while (p < end && *p != '}')
        ++p;
    if (p < end)
        ++p;  // consume '}'
}

// Skip a variation with arbitrary nesting, ignoring delimiters inside comments.
static void iscan_skip_variation(Cptr& p, Cptr end)
{
    int depth = 0;
    while (p < end) {
        char c = *p++;
        if (c == '(') {
            ++depth;
        } else if (c == ')') {
            if (--depth == 0)
                return;
        } else if (c == '{') {
            while (p < end && *p != '}')
                ++p;
            if (p < end)
                ++p;
        } else if (c == ';') {
            while (p < end && *p != '\n' && *p != '\r')
                ++p;
        } else if (c == '"') {
            while (p < end) {
                if (*p == '\\') {
                    if (p + 1 < end) {
                        p += 2;
                    } else {
                        p = end;
                    }
                    continue;
                }
                if (*p++ == '"')
                    break;
            }
        }
    }
}

static void iscan_skip_nag(Cptr& p, Cptr end)
{
    ++p;  // consume '$'
    while (p < end && *p >= '0' && *p <= '9')
        ++p;
}

static void iscan_skip_annotations(Cptr& p, Cptr end)
{
    for (;;) {
        iscan_skip_ws(p, end);
        if (p >= end)
            break;
        if (*p == '{') {
            iscan_skip_comment(p, end);
            continue;
        }
        if (*p == '$') {
            iscan_skip_nag(p, end);
            continue;
        }
        if (*p == '(') {
            iscan_skip_variation(p, end);
            continue;
        }
        break;
    }
}

// Parse [Key "RawValue"].  Precondition: *p == '['.
// Returns false on malformed input (p left in indeterminate state on failure).
static bool iscan_parse_tag(Cptr& p,
                            Cptr end,
                            std::string_view& key,
                            std::string_view& value)
{
    ++p;  // consume '['
    iscan_skip_ws(p, end);

    // Key: [A-Za-z_][A-Za-z0-9_]*
    auto is_key_head = [](char c)
    { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    auto is_key_tail = [](char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '_';
    };
    if (p >= end || !is_key_head(*p))
        return false;
    Cptr ks = p;
    while (p < end && is_key_tail(*p))
        ++p;
    key = {ks, static_cast<std::size_t>(p - ks)};

    iscan_skip_ws(p, end);
    if (p >= end || *p != '"')
        return false;
    ++p;  // consume opening '"'

    Cptr vs = p;
    while (p < end) {
        if (*p == '\\') {
            if (p + 1 >= end)
                return false;
            p += 2;
            continue;
        }
        if (*p == '"')
            break;
        ++p;
    }
    if (p >= end)
        return false;
    value = {vs, static_cast<std::size_t>(p - vs)};
    ++p;  // consume closing '"'

    iscan_skip_ws(p, end);
    if (p >= end || *p != ']')
        return false;
    ++p;  // consume ']'
    return true;
}

// Returns the integer part of a move-number token (digits + dots), or 0.
// Restores p if the digits are not followed by '.'.
static int iscan_maybe_movenum(Cptr& p, Cptr end)
{
    if (p >= end || *p < '0' || *p > '9')
        return 0;
    Cptr save = p;
    int n = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        n = n * 10 + (*p - '0');
        ++p;
    }
    if (p < end && *p == '.') {
        while (p < end && *p == '.')
            ++p;
        return n;
    }
    p = save;
    return 0;
}

// Parse a SAN token (null move "--" or alpha-leading identifier).
static std::string_view iscan_parse_san(Cptr& p, Cptr end)
{
    // Null move "--"
    if (static_cast<std::size_t>(end - p) >= 2 && p[0] == '-' && p[1] == '-') {
        std::string_view sv {p, 2};
        p += 2;
        return sv;
    }
    auto is_alpha = [](char c)
    { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
    auto is_san_cont = [](char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '#'
            || c == '=' || c == '!' || c == '?';
    };
    if (p >= end || !is_alpha(*p))
        return {};
    Cptr s = p++;
    while (p < end && is_san_cont(*p))
        ++p;
    return {s, static_cast<std::size_t>(p - s)};
}

// Try to match a result token.  Does NOT skip leading whitespace.
// Returns nullopt (and leaves p unchanged) if no match.
static std::optional<pgn::result> iscan_try_result(Cptr& p, Cptr end)
{
    auto rem = static_cast<std::size_t>(end - p);
    if (rem == 0)
        return std::nullopt;
    if (*p == '*') {
        ++p;
        return pgn::result::unknown;
    }
    if (rem >= 3 && p[0] == '1' && p[1] == '-' && p[2] == '0') {
        p += 3;
        return pgn::result::white;
    }
    if (rem >= 3 && p[0] == '0' && p[1] == '-' && p[2] == '1') {
        p += 3;
        return pgn::result::black;
    }
    if (rem >= 7 && p[0] == '1' && p[1] == '/'
        && std::string_view {p, 7} == "1/2-1/2")
    {
        p += 7;
        return pgn::result::draw;
    }
    return std::nullopt;
}

static auto iscan_parse_one(std::string_view slice)
    -> tl::expected<pgn::import_game, pgn::parse_error>
{
    Cptr p = slice.data();
    Cptr end = p + slice.size();

    pgn::import_game game;

    // ── Tag section ──────────────────────────────────────────────────────
    iscan_skip_ws(p, end);
    while (p < end && *p == '[') {
        std::string_view key, value;
        if (!iscan_parse_tag(p, end, key, value))
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error});
        game.tags.push_back({key, value});
        iscan_skip_ws(p, end);
    }
    if (game.tags.empty())
        return tl::unexpected(
            pgn::parse_error {pgn::parse_error::syntax_error});

    // ── Move section ─────────────────────────────────────────────────────
    for (;;) {
        iscan_skip_ws(p, end);
        if (p >= end)
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error});

        if (auto r = iscan_try_result(p, end)) {
            game.result = *r;
            return game;
        }

        int num = iscan_maybe_movenum(p, end);
        iscan_skip_ws(p, end);

        auto san = iscan_parse_san(p, end);
        if (san.empty())
            return tl::unexpected(
                pgn::parse_error {pgn::parse_error::syntax_error});

        game.moves.push_back({num, san});
        iscan_skip_annotations(p, end);
    }
}

}  // anonymous namespace

// ── import_stream
// ─────────────────────────────────────────────────────────────

struct pgn::import_stream::impl
{
    std::string owned_buf;
    std::string_view src;
    std::string_view remaining;
    std::istream* input = nullptr;
    std::string chunk;  // reused refill scratch buffer, sized to buffer_size
    std::size_t buffer_offset = 0;
    std::size_t consumed_prefix = 0;
    std::size_t buffer_size = 0;
    std::size_t current_offset {0};
    tl::expected<import_game, parse_error> current;
    bool done = false;

    void advance()
    {
        if (input != nullptr) {
            advance_input();
            return;
        }
        // Whitespace, '%' escape lines and ';' comment lines may precede a
        // record and belong to no game.  Framing then follows the splitter
        // exactly as on the istream path below: unrecognized leading
        // content surfaces as a per-game error item once a framing
        // boundary (blank line plus '[' or a result followed by '[')
        // exists ahead.  Junk glued to a lone final record has no boundary
        // ahead, so the stream still ends there without an item.
        auto pos = remaining.find_first_not_of(" \t\r\n");
        while (pos != std::string_view::npos
               && (remaining[pos] == '%' || remaining[pos] == ';'))
        {
            // Both line kinds end at CR or LF.
            auto const eol = remaining.find_first_of("\r\n", pos);
            if (eol == std::string_view::npos) {
                done = true;  // the comment runs to EOF: no record follows
                return;
            }
            pos = remaining.find_first_not_of(" \t\r\n", eol + 1);
        }
        if (pos == std::string_view::npos) {
            done = true;  // whitespace and comments only
            return;
        }
        remaining = remaining.substr(pos);
        current_offset =
            static_cast<std::size_t>(remaining.data() - src.data());

        auto [slice, rest] = pgn_split_game(remaining);
        if (rest.empty()) {
            // No framing boundary ahead, so this is the last record — the
            // same decision advance_input makes at EOF.  Bytes that never
            // reach a record start hold no game.
            if (remaining.front() != '[') {
                done = true;
                return;
            }
            current = iscan_parse_one(remaining);
            remaining = {};
            return;
        }
        remaining = rest;
        current = iscan_parse_one(slice);
    }

    // Incremental path for the istream overload: owned_buf holds only the
    // unconsumed tail, bounding memory. consumed_prefix defers erasing the
    // previous game's bytes to the next call, so current's views stay valid
    // until the caller advances again.
    void advance_input()
    {
        if (consumed_prefix > 0U) {
            owned_buf.erase(0, consumed_prefix);
            buffer_offset += consumed_prefix;
            consumed_prefix = 0;
        }
        current_offset = buffer_offset;

        for (;;) {
            auto pos = owned_buf.find_first_not_of(" \t\r\n");
            while (pos != std::string::npos
                   && (owned_buf[pos] == '%' || owned_buf[pos] == ';'))
            {
                // Both line kinds end at CR or LF.
                auto const eol = owned_buf.find_first_of("\r\n", pos);
                if (eol == std::string::npos) {
                    break;
                }
                pos = owned_buf.find_first_not_of(" \t\r\n", eol + 1U);
            }
            if (pos != std::string::npos && pos > 0U) {
                buffer_offset += pos;
                owned_buf.erase(0, pos);
                current_offset = buffer_offset;
                // The first non-gap byte sits at the window start now; the
                // EOF gate below must not read the pre-erase index.
                pos = 0;
            }

            auto const [slice, rest] = pgn_split_game(owned_buf);
            if (!rest.empty()) {
                auto const rest_offset =
                    static_cast<std::size_t>(rest.data() - owned_buf.data());
                consumed_prefix = rest_offset;
                current = iscan_parse_one(slice);
                return;
            }

            input->read(chunk.data(),
                        static_cast<std::streamsize>(chunk.size()));
            auto const read_count = input->gcount();
            if (read_count > 0) {
                owned_buf.append(chunk.data(),
                                 static_cast<std::size_t>(read_count));
                continue;
            }
            if (input->bad()) {
                current =
                    tl::unexpected(parse_error {parse_error::file_not_found});
                input = nullptr;
                return;
            }
            // EOF: no more '[Event' boundary will ever follow. Nothing left
            // resembling a game start (as opposed to trailing junk after the
            // whitespace and gap-line skip above) means there's no final game.
            if (pos == std::string::npos || owned_buf[pos] != '[') {
                done = true;
                return;
            }
            current = iscan_parse_one(owned_buf);
            consumed_prefix = owned_buf.size();
            return;
        }
    }
};

pgn::import_stream::import_stream(std::filesystem::path const& path)
    : impl_(std::make_unique<impl>())
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        impl_->current =
            tl::unexpected(parse_error {parse_error::file_not_found});
        return;
    }
    auto pos = f.tellg();
    if (pos < 0) {
        impl_->current =
            tl::unexpected(parse_error {parse_error::file_not_found});
        return;
    }
    auto size = static_cast<std::size_t>(pos);
    impl_->owned_buf.resize(size);
    f.seekg(0);
    if (!f.read(impl_->owned_buf.data(), static_cast<std::streamsize>(size))) {
        impl_->current =
            tl::unexpected(parse_error {parse_error::file_not_found});
        return;
    }
    impl_->src = impl_->owned_buf;
    impl_->remaining = impl_->owned_buf;
    impl_->advance();
}

pgn::import_stream::import_stream(std::string_view input)
    : impl_(std::make_unique<impl>())
{
    impl_->src = input;
    impl_->remaining = input;
    impl_->advance();
}

pgn::import_stream::import_stream(std::istream& input, std::size_t buffer_size)
    : impl_(std::make_unique<impl>())
{
    if (buffer_size == 0U) {
        impl_->current =
            tl::unexpected(parse_error {parse_error::syntax_error});
        return;
    }
    impl_->input = &input;
    impl_->buffer_size = buffer_size;
    impl_->chunk.resize(buffer_size);
    impl_->advance();
}

pgn::import_stream::~import_stream() = default;
pgn::import_stream::import_stream(import_stream&&) noexcept = default;
pgn::import_stream& pgn::import_stream::operator=(import_stream&&) noexcept =
    default;

pgn::import_stream::iterator pgn::import_stream::begin()
{
    return iterator {impl_.get()};
}

pgn::import_stream::iterator::reference
pgn::import_stream::iterator::operator*() noexcept
{
    return impl_->current;
}

pgn::import_stream::iterator::pointer
pgn::import_stream::iterator::operator->() noexcept
{
    return &impl_->current;
}

pgn::import_stream::iterator& pgn::import_stream::iterator::operator++()
{
    impl_->advance();
    return *this;
}

bool pgn::import_stream::iterator::operator==(
    std::default_sentinel_t) const noexcept
{
    return impl_ == nullptr || impl_->done;
}

std::size_t pgn::import_stream::iterator::byte_offset() const noexcept
{
    return impl_ ? impl_->current_offset : 0;
}
