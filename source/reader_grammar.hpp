#pragma once

// Internal: the one declarative lexy grammar of the streaming reader.  Not
// installed.
//
// Every production appends events to ONE vector owned by the parse state, in
// source order, and records a few facts about the unit (kind, end of the
// accepted core, end of the last item, where an attachment opener or a nesting
// violation was seen). There is no buffering, refill or partial-input logic
// here: see reader.cpp.
//
// Byte transparency: the input encoding is lexy::default_encoding (one code
// unit is one byte).  No rule validates UTF-8; comments, ';' / '%' lines and
// tag values accept every byte except their own delimiters.
//
// Whitespace is SP, HT, VT and the line breaks LF and CRLF.  A lone CR and a
// form feed are NOT whitespace; they are rejected bytes.
//
// A unit is exactly one of
//   game  := tag_zone movetext result attached_comment*       tags are optional
//   stray := item (comment | ';' line | column-one '%' line)*  items separated
//   by whitespace
// where an attached comment is a {..} or ';' comment that follows a game after
// ANY whitespace, and a '%' escape is an escape only right after a line break
// or at the entry column one of the production (`ColOne`).
//
// Rejection is fatal: a rejected token fails its production and every
// production around it.  No rule of this grammar may recover from an error (no
// dsl::try_, and no dsl::integer, whose overflow reports an error and goes on):
// a parse that continued past a rejected token could reach the window end and
// let a later I/O failure mask the rejection.  Numbers are therefore bounded by
// the grammar (number_tok, nag_tok), not by a range check that recovers.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <lexy/action/parse.hpp>
#include <lexy/callback.hpp>
#include <lexy/dsl.hpp>

#include "pgnlib/reader.hpp"

namespace pgn::reader_grammar
{
namespace dsl = lexy::dsl;

// Ceiling of lexy's own recursion check; the configurable limit is enforced
// earlier.
inline constexpr std::size_t recursion_ceiling = max_nesting_ceiling + 8;

enum class head_kind : std::uint8_t
{
    none,  // end of input
    game,
    stray,
    junk,  // text that starts no unit
};

// Facts the grammar reports besides events.  Offsets are relative to the first
// byte of the parsed window; -1 means "not reached".
struct facts
{
    head_kind kind = head_kind::none;
    bool bom = false;  // a UTF-8 BOM was matched at the start of the stream
    std::ptrdiff_t content_end = -1;  // end of the last event
    std::ptrdiff_t core_end = -1;  // end of the head (a game through its
                                   // result, a stray's first item)
    bool core_provisional = false;  // some peek reached the end of the window
                                    // before the head was complete
    std::ptrdiff_t opener_at =
        -1;  // the look-ahead found an attachment opener here
    std::ptrdiff_t nesting_at =
        -1;  // the '(' that opens the first excess nesting level
    std::size_t depth = 0;  // open variations at the current parse position
};

struct state
{
    std::vector<event>* out;
    char const* base;
    std::size_t max_events;
    std::size_t max_nesting;
    bool* overflow;
    facts* f;
    bool const* at_end;  // set by the reader when a peek reaches the window end
};

inline void push(state const& s,
                 token k,
                 char const* b,
                 char const* e,
                 std::uint32_t value = 0)
{
    s.f->content_end = std::max<std::ptrdiff_t>(s.f->content_end, e - s.base);
    if (s.out->size() >= s.max_events) {
        *s.overflow = true;  // keep parsing (the cost is bounded by the
                             // window); stop storing
        return;
    }
    s.out->push_back(event {static_cast<std::uint32_t>(b - s.base),
                            static_cast<std::uint32_t>(e - s.base),
                            value,
                            k});
}

template<token K>
inline constexpr auto emit = lexy::bind(
    lexy::callback<void>([](state const& s, char const* b, char const* e)
                         { push(s, K, b, e); }),
    lexy::parse_state,
    lexy::values);

// ────────────────────────────── character classes ─────────────────────────
// lexy's complement classes are Unicode-only, so "any byte but X" is one tiny
// custom token: a code unit of the default (byte) encoding that satisfies a
// predicate.  It validates nothing; the input encoding stays a consumer
// decision.
template<typename Pred>
struct byte_if : dsl::token_base<byte_if<Pred>>
{
    template<typename Reader>
    struct tp
    {
        typename Reader::marker end;
        constexpr explicit tp(Reader const& reader)
            : end(reader.current())
        {
        }
        constexpr bool try_parse(Reader reader)
        {
            auto const c = reader.peek();
            if (c == Reader::encoding::eof()
                || !Pred {}(static_cast<unsigned char>(c)))
                return false;
            reader.bump();
            end = reader.current();
            return true;
        }
        template<typename Context>
        constexpr void report_error(Context& context, Reader const&)
        {
            auto err = lexy::error<Reader, lexy::expected_char_class>(
                end.position(), "byte");
            context.on(lexy::parse_events::error {}, err);
        }
    };
};
struct always
{
    constexpr bool operator()(unsigned char) const { return true; }
};
struct value_byte
{
    constexpr bool operator()(unsigned char c) const
    {
        return c != '"' && c != '\\' && c != '\n' && c != '\r';
    }
};
inline constexpr auto any_byte = byte_if<always> {};

// Horizontal whitespace: space, tab, vertical tab.  Form feed is not
// whitespace.
inline constexpr auto blank = dsl::ascii::blank / dsl::lit_c<'\v'>;
inline constexpr auto blank_run = blank >> dsl::while_(blank);
inline constexpr auto ws = dsl::while_(blank | dsl::newline);
inline constexpr auto hws = dsl::while_(blank);

// Rest of a line, up to (excluding) the line terminator.
inline constexpr auto rest_of_line =
    dsl::while_(dsl::peek_not(dsl::newline | dsl::eof) >> any_byte);

// A symbol character (PGN standard section 7), after its first character.
inline constexpr auto sym_char = dsl::ascii::alpha_digit / dsl::lit_c<'_'>
    / dsl::lit_c<'+'> / dsl::lit_c<'#'> / dsl::lit_c<'='> / dsl::lit_c<':'>
    / dsl::lit_c<'-'>;
inline constexpr auto name_char = dsl::ascii::alpha_digit_underscore;

// ───────────────────────────────── errors ─────────────────────────────────
struct bad_symbol
{
    static constexpr auto name =
        "symbol is not a move, a move number or a result";
};
struct bad_nag
{
    static constexpr auto name =
        "NAG must be $ followed by a number from 0 to 255";
};
struct expected_tag_name
{
    static constexpr auto name = "expected a tag name";
};
struct expected_unit
{
    static constexpr auto name = "expected a game, a comment or an escape line";
};
struct unexpected_token
{
    static constexpr auto name = "unexpected token in movetext";
};
struct tag_line_in_movetext
{
    static constexpr auto name =
        "tag line where movetext or a result was expected";
};
struct bracket_in_movetext
{
    static constexpr auto name = "'[' in movetext";
};
struct nesting_exceeded
{
    static constexpr auto name = "variation nesting limit exceeded";
};

// ─────────────────────────────── line items ───────────────────────────────
struct esc_ev
{
    static constexpr auto rule =
        dsl::position + dsl::lit_c<'%'> + rest_of_line + dsl::position;
    static constexpr auto value = emit<token::esc>;
};
struct semi_ev
{
    static constexpr auto rule =
        dsl::position + dsl::lit_c<';'> + rest_of_line + dsl::position;
    static constexpr auto value = emit<token::semi>;
};
struct cmt_ev
{
    static constexpr auto rule = dsl::position + dsl::lit_c<'{'>
        + dsl::until(dsl::lit_c<'}'>) + dsl::position;
    static constexpr auto value = emit<token::cmt>;
};

// Trivia between the tokens of one tag pair: whitespace, {} and ; comments, and
// % lines right after a line break.  Its events come before the pair's own
// events.
inline constexpr auto tag_gap = dsl::while_(
    blank_run
    | dsl::newline >> dsl::if_(dsl::peek(dsl::lit_c<'%'>) >> dsl::p<esc_ev>)
    | dsl::peek(dsl::lit_c<'{'>) >> dsl::p<cmt_ev>
    | dsl::peek(dsl::lit_c<';'>) >> dsl::p<semi_ev>);

// ─────────────────────────────────── tags ────────────────────────────────
// Only \" and \\ are escapes.  A raw line break ends (and fails) the value.
inline constexpr auto value_char = byte_if<value_byte> {};
inline constexpr auto tag_value = dsl::lit_c<'"'>
    + dsl::while_(value_char
                  | (dsl::lit_c<'\\'> >> (dsl::lit_c<'"'> | dsl::lit_c<'\\'>)))
    + dsl::lit_c<'"'>;

// A tag name is a whole symbol made of letters, digits and '_' ([ext]: '_' may
// lead).
inline constexpr auto tag_name_tok = dsl::while_one(name_char);
inline constexpr auto tag_name = dsl::peek(name_char)
        >> (dsl::peek(tag_name_tok + dsl::peek_not(sym_char)) >> tag_name_tok
            | dsl::else_ >> dsl::error<bad_symbol>)
    | dsl::else_ >> dsl::error<expected_tag_name>;

struct tag_ev
{
    static constexpr auto rule = dsl::position + dsl::lit_c<'['> + tag_gap
        + dsl::position + tag_name + dsl::position + tag_gap + dsl::position
        + tag_value + dsl::position + tag_gap + dsl::lit_c<']'> + dsl::position;
    static constexpr auto value =
        lexy::bind(lexy::callback<void>(
                       [](state const& s,
                          char const* b,
                          char const* kb,
                          char const* ke,
                          char const* vb,
                          char const* ve,
                          char const* e)
                       {
                           push(s, token::tag, b, e);
                           push(s, token::key, kb, ke);
                           push(s, token::val, vb, ve);
                       }),
                   lexy::parse_state,
                   lexy::values);
};

// ──────────────────────────────── movetext items ─────────────────────────
// A move number is limited by its VALUE, not by how it is spelled: any number
// of leading zeros, then at most nine significant digits, or ten that spell a
// value up to 2147483647 (what `int` holds, as pgnlib's eager parser does).  A
// further digit is a symbol character, so a longer or larger digit-only symbol
// is rejected whole.
template<std::size_t N>
constexpr auto up_to_digits()
{
    if constexpr (N == 1)
        return dsl::digit<>;
    else
        return dsl::digit<>
            + dsl::if_(dsl::peek(dsl::digit<>) >> up_to_digits<N - 1>());
}
template<std::size_t N>
constexpr auto exactly_digits()
{
    if constexpr (N == 1)
        return dsl::digit<>;
    else
        return dsl::digit<> + exactly_digits<N - 1>();
}
template<char C>
struct digit_below
{
    constexpr bool operator()(unsigned char c) const
    {
        return c >= '0' && c < C;
    }
};
template<char C>
struct digit_up_to
{
    constexpr bool operator()(unsigned char c) const
    {
        return c >= '0' && c <= C;
    }
};
inline constexpr char int_max_digits[] = "2147483647";
// Ten digits spelling a value <= int_max_digits, from digit I on.
template<std::size_t I>
constexpr auto ten_digits_up_to_int_max()
{
    constexpr char c = int_max_digits[I];
    if constexpr (I + 2 == sizeof(int_max_digits))
        return byte_if<digit_up_to<c>> {};
    else
        return byte_if<digit_below<c>> {} >> exactly_digits<9 - I>()
            | dsl::lit_c<c> >> ten_digits_up_to_int_max<I + 1>();
}
inline constexpr auto ten_digit_value =
    dsl::token(ten_digits_up_to_int_max<0>());
inline constexpr auto number_tok = dsl::peek(dsl::digit<>)
    + dsl::while_(dsl::lit_c<'0'>)
    + dsl::if_(dsl::peek(ten_digit_value + dsl::peek_not(dsl::digit<>))
                   >> ten_digit_value
               | dsl::peek(dsl::digit<>) >> up_to_digits<9>());
inline constexpr auto whole_number = number_tok + dsl::peek_not(sym_char);

// A NAG is `$` and decimal digits ending at the first non-digit; the value is
// 0..255 (leading zeros allowed).  `$256` and a bare `$` are rejected at the
// `$`.
template<char... Cs>
inline constexpr auto one_of = (dsl::lit_c<Cs> / ...);
inline constexpr auto nag_tail = dsl::if_(
    dsl::lit_c<'1'> >> dsl::if_(dsl::digit<> >> dsl::if_(dsl::digit<>))
    | dsl::lit_c<'2'> >> dsl::if_(
          dsl::lit_c<'5'> >> dsl::if_(one_of<'0', '1', '2', '3', '4', '5'>)
          | one_of<'0', '1', '2', '3', '4'> >> dsl::if_(dsl::digit<>)
          | one_of<'6', '7', '8', '9'>)
    | one_of<'3', '4', '5', '6', '7', '8', '9'> >> dsl::if_(dsl::digit<>));
inline constexpr auto nag_tok = dsl::lit_c<'$'> + dsl::peek(dsl::digit<>)
    + dsl::while_(dsl::lit_c<'0'>) + nag_tail + dsl::peek_not(dsl::digit<>);

inline constexpr std::uint32_t decimal(char const* b, char const* e)
{
    std::uint32_t v = 0;
    for (; b != e; ++b)
        v = v * 10 + static_cast<std::uint32_t>(*b - '0');
    return v;
}

struct nag_ev
{
    static constexpr auto rule =
        dsl::peek(nag_tok) >> (dsl::position + dsl::lit_c<'$'>
                               + dsl::capture(dsl::digits<>) + dsl::position)
        | dsl::else_ >> dsl::error<bad_nag>;
    static constexpr auto value = lexy::bind(
        lexy::callback<void>(
            [](state const& s, char const* b, auto digits, char const* e)
            {
                push(
                    s, token::nag, b, e, decimal(digits.begin(), digits.end()));
            }),
        lexy::parse_state,
        lexy::values);
};

// "12", "12." and "12..." (value = 12).
struct num_ev
{
    static constexpr auto rule = dsl::position
        + dsl::capture(dsl::token(number_tok)) + dsl::while_(dsl::lit_c<'.'>)
        + dsl::position;
    static constexpr auto value = lexy::bind(
        lexy::callback<void>(
            [](state const& s, char const* b, auto digits, char const* e)
            {
                push(
                    s, token::num, b, e, decimal(digits.begin(), digits.end()));
            }),
        lexy::parse_state,
        lexy::values);
};
// A bare run of periods (after whitespace, or after a move number): value 0.
struct dots_ev
{
    static constexpr auto rule = dsl::position + dsl::lit_c<'.'>
        + dsl::while_(dsl::lit_c<'.'>) + dsl::position;
    static constexpr auto value = emit<token::num>;
};

// A digit-led symbol that is neither a whole number nor a result is rejected
// whole, at its first byte.  A draw marker that runs into symbol characters
// (`1/2-1/21-0`) is such a symbol; the callers try the results first.
struct digit_item
{
    static constexpr auto rule = dsl::peek(LEXY_LIT("1/2-1/2"))
            >> dsl::error<bad_symbol>
        | dsl::peek(whole_number) >> dsl::p<num_ev>
        | dsl::else_ >> dsl::error<bad_symbol>;
    static constexpr auto value = lexy::noop;
};

// A letter-led symbol, maximal, with an optional final !/? annotation suffix;
// or the null move.
inline constexpr auto san_suffix = dsl::literal_set(LEXY_LIT("!!"),
                                                    LEXY_LIT("!?"),
                                                    LEXY_LIT("?!"),
                                                    LEXY_LIT("??"),
                                                    LEXY_LIT("!"),
                                                    LEXY_LIT("?"));
struct san_ev
{
    static constexpr auto rule = dsl::position
        + (LEXY_LIT("--")
           | dsl::token(dsl::ascii::alpha + dsl::while_(sym_char)
                        + dsl::if_(san_suffix)))
        + dsl::position;
    static constexpr auto value = emit<token::san>;
};

struct open_ev
{
    static constexpr auto rule =
        dsl::position + dsl::lit_c<'('> + dsl::position;
    static constexpr auto value =
        lexy::bind(lexy::callback<void>(
                       [](state const& s, char const* b, char const* e)
                       {
                           push(s, token::open, b, e);
                           ++s.f->depth;
                       }),
                   lexy::parse_state,
                   lexy::values);
};
struct close_ev
{
    static constexpr auto rule =
        dsl::position + dsl::lit_c<')'> + dsl::position;
    static constexpr auto value =
        lexy::bind(lexy::callback<void>(
                       [](state const& s, char const* b, char const* e)
                       {
                           push(s, token::close, b, e);
                           --s.f->depth;
                       }),
                   lexy::parse_state,
                   lexy::values);
};

// A result is exactly one of four tokens.  Every one but `*` ends at the first
// byte that is not a symbol character (so `1/2-1/21-0` is one rejected token);
// `*` is self-terminating, so `1-0*` is two results.
inline constexpr auto res_table = lexy::symbol_table<std::uint32_t>
                                      .map<LEXY_SYMBOL("1-0")>(0U)
                                      .map<LEXY_SYMBOL("0-1")>(1U)
                                      .map<LEXY_SYMBOL("1/2-1/2")>(2U)
                                      .map<LEXY_SYMBOL("*")>(3U);
inline constexpr auto result_tok = dsl::token(
    dsl::literal_set(LEXY_LIT("1/2-1/2"), LEXY_LIT("1-0"), LEXY_LIT("0-1"))
        >> dsl::peek_not(sym_char)
    | LEXY_LIT("*"));

struct res_ev
{
    static constexpr auto rule =
        dsl::position + dsl::symbol<res_table>(result_tok) + dsl::position;
    static constexpr auto value = lexy::bind(
        lexy::callback<void>(
            [](state const& s, char const* b, std::uint32_t v, char const* e)
            { push(s, token::res, b, e, v); }),
        lexy::parse_state,
        lexy::values);
};

struct nesting_guard
{
    using scan_result = lexy::scan_result<void>;
    static constexpr auto rule = dsl::scan;
    static constexpr auto value = lexy::noop;
    template<typename Scanner>
    static constexpr scan_result scan(Scanner& scanner, state const& s)
    {
        if (s.f->depth >= s.max_nesting) {
            s.f->nesting_at = scanner.position() - s.base;
            scanner.fatal_error(nesting_exceeded {}, scanner.position());
            return lexy::scan_failed;
        }
        return scan_result(true);
    }
};

struct inner_text;

struct var_ev
{
    static constexpr auto rule = dsl::p<nesting_guard> + dsl::p<open_ev>
        + dsl::recurse<inner_text> + dsl::p<close_ev>;
    static constexpr auto value = lexy::noop;
};

// Items shared by top-level movetext and variations.  A tag line right after a
// line break ends the unit wherever it appears; the error is anchored at column
// one of that line.
inline constexpr auto nl_in_movetext = dsl::newline
    >> (dsl::peek(hws + dsl::lit_c<'['>
                  + hws + dsl::while_one(name_char) + hws + dsl::lit_c<'"'>)
            >> dsl::error<tag_line_in_movetext>
        | dsl::else_ >> dsl::if_(dsl::peek(dsl::lit_c<'%'>) >> dsl::p<esc_ev>));
inline constexpr auto common_items = blank_run | nl_in_movetext
    | dsl::peek(dsl::lit_c<';'>) >> dsl::p<semi_ev>
    | dsl::peek(dsl::lit_c<'{'>) >> dsl::p<cmt_ev>
    | dsl::peek(dsl::lit_c<'$'>) >> dsl::p<nag_ev>
    | dsl::peek(dsl::lit_c<'('>) >> dsl::p<var_ev>
    | dsl::peek(dsl::digit<>) >> dsl::p<digit_item>
    | dsl::peek(dsl::lit_c<'.'>) >> dsl::p<dots_ev>
    | dsl::peek(dsl::ascii::alpha / dsl::lit_c<'-'>) >> dsl::p<san_ev>;

// Variation body: ends before ')' (or, to report the missing ')', before a
// result).
struct inner_text
{
    static constexpr auto rule =
        dsl::loop(dsl::peek(dsl::lit_c<')'> | result_tok) >> dsl::break_
                  | common_items | dsl::else_ >> dsl::error<unexpected_token>);
    static constexpr auto value = lexy::noop;
};

// Top-level movetext: ends before a result token.
struct movetext
{
    static constexpr auto rule = dsl::loop(
        dsl::peek(result_tok) >> dsl::break_ | common_items
        | dsl::peek(dsl::lit_c<'['>) >> dsl::error<bracket_in_movetext>
        | dsl::else_ >> dsl::error<unexpected_token>);
    static constexpr auto value = lexy::noop;
};

// Tag zone: tags, comments, ';' lines, '%' lines after a line break,
// whitespace.  Blank lines are whitespace here, so they never split a header.
// It ends at the first other token.
struct tag_zone
{
    static constexpr auto rule = dsl::loop(
        dsl::peek(dsl::lit_c<'['>) >> dsl::p<tag_ev>
        | dsl::peek(dsl::lit_c<'{'>) >> dsl::p<cmt_ev>
        | dsl::peek(dsl::lit_c<';'>) >> dsl::p<semi_ev> | blank_run
        | dsl::newline >> dsl::if_(dsl::peek(dsl::lit_c<'%'>) >> dsl::p<esc_ev>)
        | dsl::else_ >> dsl::break_);
    static constexpr auto value = lexy::noop;
};

// ───────────────────────────── facts reported to the adapter ──────────────
template<head_kind K>
struct set_kind
{
    static constexpr auto rule = dsl::position;
    static constexpr auto value =
        lexy::bind(lexy::callback<void>([](state const& s, char const*)
                                        { s.f->kind = K; }),
                   lexy::parse_state,
                   lexy::values);
};
struct bom_mark
{
    static constexpr auto rule = LEXY_LIT("\xEF\xBB\xBF");
    static constexpr auto value = lexy::bind(
        lexy::callback<void>([](state const& s) { s.f->bom = true; }),
        lexy::parse_state);
};
// The head is complete: everything emitted so far is the core of the unit.
struct core_mark
{
    static constexpr auto rule = dsl::position;
    static constexpr auto value =
        lexy::bind(lexy::callback<void>(
                       [](state const& s, char const*)
                       {
                           s.f->core_end = s.f->content_end;
                           s.f->core_provisional = *s.at_end;
                       }),
                   lexy::parse_state,
                   lexy::values);
};
// An attachment opener is visible here (the look-ahead behind elided
// whitespace).
struct opener_mark
{
    static constexpr auto rule = dsl::position;
    static constexpr auto value =
        lexy::bind(lexy::callback<void>([](state const& s, char const* p)
                                        { s.f->opener_at = p - s.base; }),
                   lexy::parse_state,
                   lexy::values);
};

// ───────────────────────────────── units ──────────────────────────────────
struct game_core
{
    static constexpr auto rule = dsl::p<tag_zone> + dsl::p<movetext>
        + dsl::p<res_ev> + dsl::p<core_mark>;
    static constexpr auto value = lexy::noop;
};

// Comments that follow a game's result after any whitespace.  The loop consumes
// whitespace it may not need; the unit's end is `facts::content_end`.
inline constexpr auto game_attachments = dsl::loop(
    blank_run | dsl::newline | dsl::peek(dsl::lit_c<'{'>) >> dsl::p<cmt_ev>
    | dsl::peek(dsl::lit_c<';'>) >> dsl::p<semi_ev>
    | dsl::else_ >> dsl::break_);

// More items of a stray run: comments after any whitespace, and '%' lines at
// column one.
inline constexpr auto stray_attachments = dsl::loop(
    blank_run
    | dsl::newline >> dsl::if_(dsl::peek(dsl::lit_c<'%'>) >> dsl::p<esc_ev>)
    | dsl::peek(dsl::lit_c<'{'>) >> dsl::p<cmt_ev>
    | dsl::peek(dsl::lit_c<';'>) >> dsl::p<semi_ev>
    | dsl::else_ >> dsl::break_);

inline constexpr auto game_start = dsl::lit_c<'['> | dsl::ascii::alpha_digit
    | dsl::lit_c<'$'> | dsl::lit_c<'('> | dsl::lit_c<'*'> | LEXY_LIT("--");

// The unit starting at the first byte of the window.  `ColOne`: that byte is at
// column one of its line, so a '%' starts an escape line.  Value: unused (the
// facts carry the result).
template<bool ColOne>
struct unit_t
{
    static constexpr std::size_t max_recursion_depth = recursion_ceiling;
    static constexpr auto rule = []
    {
        auto const common = dsl::eof >> dsl::position
            | dsl::peek(dsl::lit_c<'{'>)
                >> (dsl::p<set_kind<head_kind::stray>> + dsl::p<cmt_ev>
                    + dsl::p<core_mark> + stray_attachments)
            | dsl::peek(dsl::lit_c<';'>)
                >> (dsl::p<set_kind<head_kind::stray>> + dsl::p<semi_ev>
                    + dsl::p<core_mark> + stray_attachments)
            | dsl::peek(game_start) >> (dsl::p<set_kind<head_kind::game>>
                                        + dsl::p<game_core> + game_attachments)
            | dsl::else_ >> (dsl::p<set_kind<head_kind::junk>>
                             + dsl::error<expected_unit>);
        if constexpr (ColOne)
            return dsl::peek(dsl::lit_c<'%'>)
                >> (dsl::p<set_kind<head_kind::stray>> + dsl::p<esc_ev>
                    + dsl::p<core_mark> + stray_attachments)
                | common;
        else
            return common;
    }();
    static constexpr auto value = lexy::noop;
};

// Look-ahead behind an elided separator: is an attachment opener visible?  It
// consumes whitespace only and never a comment body.  `Stray`: '%' at column
// one also opens.
template<bool Stray, bool ColOne>
struct opener_probe
{
    static constexpr std::size_t max_recursion_depth = 0;
    static constexpr auto rule = []
    {
        auto const opener = dsl::peek(dsl::lit_c<'{'> | dsl::lit_c<';'>)
            >> (dsl::p<opener_mark> + dsl::break_);
        auto const percent =
            dsl::peek(dsl::lit_c<'%'>) >> (dsl::p<opener_mark> + dsl::break_);
        if constexpr (Stray) {
            auto const body =
                dsl::loop(blank_run | dsl::newline >> dsl::if_(percent) | opener
                          | dsl::else_ >> dsl::break_);
            if constexpr (ColOne)
                return dsl::peek(dsl::lit_c<'%'>) >> dsl::p<opener_mark>
                    | dsl::else_ >> body;
            else
                return body;
        } else
            return dsl::loop(blank_run | dsl::newline | opener
                             | dsl::else_ >> dsl::break_);
    }();
    static constexpr auto value = lexy::noop;
};

// ──────────────────────── whitespace between units ────────────────────────
// Whitespace is not an item.  The adapter releases it as soon as the grammar
// has recognized it.  The value is the end of the whitespace.
struct ws_run
{
    static constexpr std::size_t max_recursion_depth = 0;
    static constexpr auto rule = ws + dsl::position;
    static constexpr auto value = lexy::forward<char const*>;
};
// The first gap of a stream may start with a UTF-8 BOM (zero width for
// columns).
struct ws_run_first
{
    static constexpr std::size_t max_recursion_depth = 0;
    static constexpr auto rule =
        dsl::if_(dsl::peek(LEXY_LIT("\xEF\xBB\xBF")) >> dsl::p<bom_mark>) + ws
        + dsl::position;
    static constexpr auto value = lexy::forward<char const*>;
};
}  // namespace pgn::reader_grammar
