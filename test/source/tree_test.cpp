// Tests of the optional owning tree built from reader events.  The independent
// oracle is pgnlib's existing eager parser (parse_string) on real documents,
// plus hand-written trees.

#include <algorithm>
#include <climits>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "pgnlib/tree.hpp"

#include <catch2/catch_test_macros.hpp>

#include "pgnlib/pgnlib.hpp"
#include "pgnlib/reader.hpp"
#include "reader_support.hpp"

using namespace std::string_literals;

namespace
{

auto const test_data_dir = std::filesystem::path {PGNLIB_TEST_DATA_DIR};

using built = tl::expected<pgn::game, pgn::build_error>;

// Builds every unit of the text; a stray yields not_a_game.  The terminal stop
// is checked: a correct first tree must not hide a rejected tail.
auto build_all(std::string const& text,
               pgn::stream_options o = {},
               pgn::stop_reason expected = pgn::stop_reason::eof)
    -> std::vector<built>
{
    std::vector<built> out;
    pgn::record_stream rs(pgn::make_source(text), std::move(o));
    for (;;) {
        auto s = rs.next();
        auto* u = std::get_if<pgn::unit>(&s);
        if (u == nullptr) {
            CHECK(std::get<pgn::stop>(s).why == expected);
            return out;
        }
        out.push_back(pgn::build_game(*u));
    }
}

auto one(std::string const& text, pgn::stream_options o = {}) -> built
{
    auto v = build_all(text, std::move(o));
    REQUIRE(v.size() == 1);
    return std::move(v[0]);
}

void same_moves(std::vector<pgn::move_node> const& a,
                std::vector<pgn::move_node> const& b);

void same_variation(pgn::variation const& a, pgn::variation const& b)
{
    same_moves(a.moves, b.moves);
    REQUIRE(a.leading_comments.size() == b.leading_comments.size());
    for (std::size_t i = 0; i != a.leading_comments.size(); ++i)
        CHECK(a.leading_comments[i].text == b.leading_comments[i].text);
}

void same_moves(std::vector<pgn::move_node> const& a,
                std::vector<pgn::move_node> const& b)
{
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i != a.size(); ++i) {
        INFO("move " << i << " " << a[i].san);
        CHECK(a[i].number == b[i].number);
        CHECK(a[i].san == b[i].san);
        CHECK(a[i].location.byte_offset == b[i].location.byte_offset);
        CHECK(a[i].location.line == b[i].location.line);
        CHECK(a[i].location.column == b[i].location.column);
        CHECK(a[i].comment == b[i].comment);
        REQUIRE(a[i].nags.size() == b[i].nags.size());
        for (std::size_t k = 0; k != a[i].nags.size(); ++k)
            CHECK(a[i].nags[k].value == b[i].nags[k].value);
        REQUIRE(a[i].variations.size() == b[i].variations.size());
        for (std::size_t k = 0; k != a[i].variations.size(); ++k)
            same_variation(a[i].variations[k], b[i].variations[k]);
        REQUIRE(a[i].annotations.size() == b[i].annotations.size());
        for (std::size_t k = 0; k != a[i].annotations.size(); ++k) {
            CHECK(a[i].annotations[k].kind == b[i].annotations[k].kind);
            CHECK(a[i].annotations[k].comment == b[i].annotations[k].comment);
            CHECK(a[i].annotations[k].nag_value.value
                  == b[i].annotations[k].nag_value.value);
            CHECK(a[i].annotations[k].variation_index
                  == b[i].annotations[k].variation_index);
            CHECK(a[i].annotations[k].location.byte_offset
                  == b[i].annotations[k].location.byte_offset);
        }
    }
}

auto count_moves(std::vector<pgn::move_node> const& m) -> std::size_t
{
    std::size_t n = m.size();
    for (auto const& x : m)
        for (auto const& v : x.variations)
            n += count_moves(v.moves);
    return n;
}

}  // namespace

TEST_CASE("tree: a game with comments, NAGs and nested variations", "[tree]")
{
    auto const g =
        one("[Event \"E\"]\n[White \"A \\\"B\\\" \\\\ C\"]\n\n"
            "{lead} 1. e4 {c1} {c2} e5 $1 $2 (1... c5 {v} 2. Nf3 (2. d4)) {c3} "
            "2.Nf3 ; semi\n"
            "Nc6 {x} * {t1}\n; t2\n"s);
    REQUIRE(g.has_value());
    CHECK(g->tags.size() == 2);
    CHECK(g->tags[0].key == "Event");
    CHECK(g->tags[1].value == "A \"B\" \\ C");
    CHECK(g->tags[1].location.line == 2);
    CHECK(g->tags[1].location.column == 1);
    CHECK(g->result == pgn::result::unknown);
    REQUIRE(g->leading_comments.size() == 1);
    CHECK(g->leading_comments[0].text == "lead");
    REQUIRE(g->moves.size() == 4);
    CHECK(g->moves[0].san == "e4");
    CHECK(g->moves[0].number == 1);
    CHECK(g->moves[0].comment == "c1 c2");
    CHECK(g->moves[0].annotations.size() == 2);
    CHECK(g->moves[1].number == 0);
    REQUIRE(g->moves[1].nags.size() == 2);
    CHECK(g->moves[1].nags[1].value == 2);
    REQUIRE(g->moves[1].variations.size() == 1);
    auto const& v = g->moves[1].variations[0];
    REQUIRE(v.moves.size() == 2);
    CHECK(v.moves[0].number == 1);
    CHECK(v.moves[0].comment == "v");
    CHECK(v.moves[1].variations.size() == 1);
    CHECK(v.moves[1].variations[0].moves[0].san == "d4");
    CHECK(g->moves[1].comment == "c3");
    // annotation order is source order: nag, nag, variation, comment
    REQUIRE(g->moves[1].annotations.size() == 4);
    CHECK(g->moves[1].annotations[0].kind == pgn::annotation_kind::nag);
    CHECK(g->moves[1].annotations[2].kind == pgn::annotation_kind::variation);
    CHECK(g->moves[1].annotations[3].kind == pgn::annotation_kind::comment);
    CHECK(g->moves[2].san == "Nf3");
    CHECK(g->moves[2].number == 2);
    CHECK(g->moves[2].comment == " semi");
    CHECK(g->moves[3].comment == "x");
    REQUIRE(g->trailing_comments.size() == 2);
    CHECK(g->trailing_comments[0].text == "t1");
    CHECK(g->trailing_comments[1].text == " t2");
    CHECK(count_moves(g->moves) == 7);
}

TEST_CASE(
    "tree: tagless and zero-move games, tag-section trivia, escapes, CRLF",
    "[tree]")
{
    auto const a = one("1. e4 e5 1/2-1/2");
    REQUIRE(a.has_value());
    CHECK(a->tags.empty());
    CHECK(a->moves.size() == 2);
    CHECK(a->result == pgn::result::draw);
    auto const b = one(
        "[A \"x\"]\r\n{tz}\r\n% esc\r\n1. {before} e4 ; semi\r\n e5 0-1\r\n");
    REQUIRE(b.has_value());
    REQUIRE(b->leading_comments.size() == 2);
    CHECK(b->leading_comments[0].text == "tz");
    CHECK(b->leading_comments[1].text == "before");
    CHECK(b->moves[0].comment == " semi");  // no CR from the terminator
    CHECK(b->result == pgn::result::black);
    auto const c = one("*");
    REQUIRE(c.has_value());
    CHECK(c->moves.empty());
    CHECK(one("1-0")->result == pgn::result::white);
}

TEST_CASE(
    "tree: glued numbers are located at their number; locations are bytes",
    "[tree]")
{
    auto const g = one("[A \"x\"]\n\n1.e4 e5\n2. Nf3 *");
    REQUIRE(g.has_value());
    CHECK(g->location.byte_offset == 0);
    CHECK(g->moves[0].location.byte_offset == 9);  // the 1 of 1.e4
    CHECK(g->moves[0].location.line == 3);
    CHECK(g->moves[0].location.column == 1);
    CHECK(g->moves[1].location.byte_offset == 14);
    CHECK(g->moves[2].number == 2);
    CHECK(g->moves[2].location.byte_offset
          == 20);  // not glued: the move itself
    CHECK(g->moves[2].location.line == 4);
    CHECK(g->moves[2].location.column == 4);
}

TEST_CASE(
    "tree: ownerless NAGs and variations, strays and truncated units are typed "
    "errors",
    "[tree]")
{
    auto const nag = one("$1 e4 *");
    REQUIRE_FALSE(nag.has_value());
    CHECK(nag.error().value == pgn::build_error::orphan_nag);
    CHECK(nag.error().location.byte_offset == 0);
    auto const inner = one("e4 ($1 d4) *");
    REQUIRE_FALSE(inner.has_value());
    CHECK(inner.error().value == pgn::build_error::orphan_nag);
    CHECK(inner.error().location.byte_offset == 4);
    auto const var = one("(d4) e4 *");
    REQUIRE_FALSE(var.has_value());
    CHECK(var.error().value == pgn::build_error::orphan_variation);
    auto const stray = one("{just a comment}");
    REQUIRE_FALSE(stray.has_value());
    CHECK(stray.error().value == pgn::build_error::not_a_game);
    pgn::stream_options o;
    o.max_events = 2;
    auto const cut = one("1. e4 e5 *", o);
    REQUIRE_FALSE(cut.has_value());
    CHECK(cut.error().value == pgn::build_error::events_truncated);
    // a failure is local: the next unit still builds
    auto const v = build_all("$1 e4 *\n\n1. d4 *");
    REQUIRE(v.size() == 2);
    CHECK_FALSE(v[0].has_value());
    CHECK(v[1].has_value());
}

TEST_CASE(
    "tree: equals pgnlib's streaming parser on the real documents, locations "
    "included",
    "[tree][corpus]")
{
    for (auto const* name : {"zukertort_steinitz_1886.pgn",
                             "libscid_annotations.pgn",
                             "libscid_multi.pgn",
                             "libscid_moves.pgn",
                             "libscid_clock_columns.pgn",
                             "libscid_illegal.pgn",
                             "nested_variations.pgn"})
    {
        INFO(name);
        auto const text = rt::read_file(test_data_dir / name);
        auto const games = build_all(text);
        std::vector<pgn::game> oracle;
        pgn::game_stream stream {std::string_view {text}};
        for (auto& item : stream) {
            REQUIRE(item.has_value());
            oracle.push_back(std::move(*item));
        }
        REQUIRE(games.size() == oracle.size());
        for (std::size_t i = 0; i != games.size(); ++i) {
            INFO("game " << i);
            REQUIRE(games[i].has_value());
            auto const& a = *games[i];
            auto const& b = oracle[i];
            REQUIRE(a.tags.size() == b.tags.size());
            for (std::size_t k = 0; k != a.tags.size(); ++k) {
                CHECK(a.tags[k].key == b.tags[k].key);
                CHECK(a.tags[k].value == b.tags[k].value);
                CHECK(a.tags[k].location.byte_offset
                      == b.tags[k].location.byte_offset);
                CHECK(a.tags[k].location.line == b.tags[k].location.line);
                CHECK(a.tags[k].location.column == b.tags[k].location.column);
            }
            CHECK(a.result == b.result);
            same_moves(a.moves, b.moves);
            REQUIRE(a.leading_comments.size() == b.leading_comments.size());
            REQUIRE(a.trailing_comments.size() == b.trailing_comments.size());
        }
    }
}

TEST_CASE(
    "tree: every comment, move and NAG of the annotated real game survives",
    "[tree][corpus]")
{
    auto const text =
        rt::read_file(test_data_dir / "zukertort_steinitz_1886.pgn");
    std::size_t braces = 0;
    for (auto c : text)
        braces += c == '{';
    auto const g = one(text);
    REQUIRE(g.has_value());
    std::size_t comments = 0;
    std::size_t nags = 0;
    auto walk = [&](auto&& self, std::vector<pgn::move_node> const& ms) -> void
    {
        for (auto const& m : ms) {
            nags += m.nags.size();
            for (auto const& a : m.annotations)
                comments += a.kind == pgn::annotation_kind::comment;
            for (auto const& v : m.variations) {
                comments += v.leading_comments.size();
                self(self, v.moves);
            }
        }
    };
    walk(walk, g->moves);
    CHECK(comments + g->leading_comments.size() + g->trailing_comments.size()
          == braces);
    CHECK(nags == 4);  // the document holds four $19
    CHECK(g->result == pgn::result::black);
}

TEST_CASE("tree: nested variations own their moves, comments and spans",
          "[tree]")
{
    auto const g = one("e4 (d4 {in d4} (c4) e5) {after} (b4) *");
    REQUIRE(g.has_value());
    REQUIRE(g->moves.size() == 1);
    auto const& e4 = g->moves[0];
    REQUIRE(e4.variations.size() == 2);
    REQUIRE(e4.variations[0].moves.size() == 2);
    auto const& d4 = e4.variations[0].moves[0];
    CHECK(d4.san == "d4");
    CHECK(d4.comment == "in d4");
    REQUIRE(d4.variations.size() == 1);
    REQUIRE(d4.variations[0].moves.size() == 1);
    CHECK(d4.variations[0].moves[0].san == "c4");
    CHECK(e4.variations[0].moves[1].san == "e5");
    REQUIRE(e4.variations[1].moves.size() == 1);
    CHECK(e4.variations[1].moves[0].san == "b4");
    CHECK(e4.comment == "after");
    // annotations are in source order, each at its own opening token
    REQUIRE(e4.annotations.size() == 3);
    CHECK(e4.annotations[0].kind == pgn::annotation_kind::variation);
    CHECK(e4.annotations[0].variation_index == 0);
    CHECK(e4.annotations[0].location.byte_offset == 3);
    CHECK(e4.annotations[1].kind == pgn::annotation_kind::comment);
    CHECK(e4.annotations[1].location.byte_offset == 24);
    CHECK(e4.annotations[2].kind == pgn::annotation_kind::variation);
    CHECK(e4.annotations[2].variation_index == 1);
    CHECK(e4.annotations[2].location.byte_offset == 32);
    REQUIRE(d4.annotations.size() == 2);
    CHECK(d4.annotations[0].kind == pgn::annotation_kind::comment);
    CHECK(d4.annotations[0].location.byte_offset == 7);
    CHECK(d4.annotations[1].kind == pgn::annotation_kind::variation);
    CHECK(d4.annotations[1].location.byte_offset == 15);
    CHECK(d4.variations[0].moves[0].location.byte_offset == 16);
}

TEST_CASE(
    "tree: a game nested to the ceiling builds, walks and destroys; one more "
    "stops the stream",
    "[tree][limits]")
{
    auto const deep = [](std::size_t depth)
    {
        std::string s = "e4 ";
        for (std::size_t i = 0; i != depth; ++i)
            s += "(d4 ";
        for (std::size_t i = 0; i != depth; ++i)
            s += ") ";
        return s + "*";
    };
    pgn::stream_options o;
    o.max_nesting = pgn::max_nesting_ceiling;
    {
        auto const g = one(deep(pgn::max_nesting_ceiling), o);
        REQUIRE(g.has_value());
        std::size_t depth = 0;
        auto const* m = &g->moves.at(0);
        while (!m->variations.empty()) {
            REQUIRE(m->variations.size() == 1);
            REQUIRE(m->variations[0].moves.size() == 1);
            m = &m->variations[0].moves[0];
            ++depth;
        }
        CHECK(depth == pgn::max_nesting_ceiling);
    }  // the nested tree is destroyed here
    auto const v = build_all(deep(pgn::max_nesting_ceiling + 1),
                             o,
                             pgn::stop_reason::nesting_exceeded);
    CHECK(v.empty());
}

TEST_CASE("tree: a rejected tail is reported, not hidden behind a first tree",
          "[tree]")
{
    auto const v = build_all("1. e4 * junk", {}, pgn::stop_reason::malformed);
    REQUIRE(v.size() == 1);
    CHECK(v[0].has_value());
}

TEST_CASE("tree: move numbers follow pgnlib's integer range, zeros included",
          "[tree][syntax]")
{
    struct row
    {
        std::string spelling;
        int value;
    };
    for (auto const& r : {row {"0000000001", 1},
                          row {"1", 1},
                          row {"2147483647", INT_MAX},
                          row {"02147483647", INT_MAX},
                          row {std::string(20, '0') + "2147483647", INT_MAX},
                          row {"1234567890", 1234567890}})
    {
        for (auto const* sep : {".", ". ", "..."}) {
            auto const text =
                "[Event \"E\"]\n\n" + r.spelling + sep + "e4 e5 *";
            INFO(text);
            auto const g = one(text);
            REQUIRE(g.has_value());
            REQUIRE(g->moves.size() == 2);
            CHECK(g->moves[0].number == r.value);
            CHECK(g->moves[1].number == 0);
            // pgnlib's eager parser agrees on a glued number, which is
            // located at its digits
            if (std::string_view {sep} != ". ") {
                CHECK(g->moves[0].location.byte_offset == 13);
                auto const oracle = pgn::parse_string(text);
                REQUIRE(oracle.has_value());
                REQUIRE(oracle->size() == 1);
                REQUIRE((*oracle)[0].moves.size() == 2);
                CHECK((*oracle)[0].moves[0].number == g->moves[0].number);
            }
        }
    }
    // one past the integer range is not a move number: the stream stops
    for (auto const* bad : {"2147483648", "00000000002147483648", "9999999999"})
    {
        INFO(bad);
        auto const v =
            build_all(std::string {"[Event \"E\"]\n\n"} + bad + ".e4 *",
                      {},
                      pgn::stop_reason::malformed);
        CHECK(v.empty());
    }
}

TEST_CASE(
    "tree: locations of in-tag trivia and tags are exact, on one line and many",
    "[tree][locations]")
{
    auto const key = [](int i)
    {
        auto s = std::to_string(i);
        return "X" + std::string(6 - s.size(), '0') + s;
    };
    for (bool lines : {false, true}) {
        constexpr int n = 4000;
        std::string text;
        std::vector<pgn::source_location> tag_at;
        std::vector<pgn::source_location> comment_at;
        std::size_t line = 1;
        std::size_t col = 1;
        auto put = [&](std::string const& s)
        {
            text += s;
            for (auto c : s) {
                if (c == '\n') {
                    ++line;
                    col = 1;
                } else
                    ++col;
            }
        };
        for (int i = 0; i != n; ++i) {
            tag_at.push_back({text.size(), line, col});
            put("[" + key(i) + " ");
            comment_at.push_back({text.size(), line, col});
            put("{c" + std::to_string(i) + "} \"v\"]" + (lines ? "\n" : ""));
        }
        put("*");
        auto const g = one(text);
        REQUIRE(g.has_value());
        REQUIRE(g->tags.size() == static_cast<std::size_t>(n));
        REQUIRE(g->leading_comments.size() == static_cast<std::size_t>(n));
        for (std::size_t i = 0; i != g->tags.size(); ++i) {
            INFO("lines " << lines << " pair " << i);
            REQUIRE(g->tags[i].key == key(static_cast<int>(i)));
            REQUIRE(g->tags[i].location.byte_offset == tag_at[i].byte_offset);
            REQUIRE(g->tags[i].location.line == tag_at[i].line);
            REQUIRE(g->tags[i].location.column == tag_at[i].column);
            REQUIRE(g->leading_comments[i].text == "c" + std::to_string(i));
            REQUIRE(g->leading_comments[i].location.byte_offset
                    == comment_at[i].byte_offset);
            REQUIRE(g->leading_comments[i].location.line == comment_at[i].line);
            REQUIRE(g->leading_comments[i].location.column
                    == comment_at[i].column);
        }
    }
}

TEST_CASE("tree: comments between and inside tag pairs are located exactly",
          "[tree][locations]")
{
    // Between pairs (a game opens with a tag: a comment before it is a stray),
    // after the bracket, around the name, around the value and
    // before the bracket that closes, on one line and across lines, with `%`
    // and `;` trivia too.  Every position is the one of its first byte.
    auto const text =
        "[A {b} \"x\" {c}]\n"
        "[ ; d\n"
        "% e\n"
        "B\n"
        "{f}\"y\"]{g}\n"
        "[{h}C \"z\"] ;i\n"
        "1. e4 {m} *"s;
    auto const g = one(text);
    REQUIRE(g.has_value());
    auto const where = [&](std::string_view needle)
    {
        auto const at = text.find(needle);
        REQUIRE(at != std::string::npos);
        auto const before = std::string_view {text}.substr(0, at);
        auto const line = static_cast<std::size_t>(
                              std::count(before.begin(), before.end(), '\n'))
            + 1;
        auto const column = at - (before.rfind('\n') + 1) + 1;  // npos + 1 == 0
        return std::tuple {at, line, column};
    };
    auto const same =
        [&](pgn::source_location const& l, std::string_view needle)
    {
        INFO(needle);
        auto const [offset, line, column] = where(needle);
        CHECK(l.byte_offset == offset);
        CHECK(l.line == line);
        CHECK(l.column == column);
    };
    REQUIRE(g->tags.size() == 3);
    same(g->tags[0].location, "[A");
    same(g->tags[1].location, "[ ;");
    same(g->tags[2].location, "[{h}");
    REQUIRE(g->leading_comments.size() == 7);
    same(g->leading_comments[0].location, "{b}");
    same(g->leading_comments[1].location, "{c}");
    same(g->leading_comments[2].location, "; d");
    same(g->leading_comments[3].location, "{f}");
    same(g->leading_comments[4].location, "{g}");
    same(g->leading_comments[5].location, "{h}");
    same(g->leading_comments[6].location, ";i");
    REQUIRE(g->moves.size() == 1);
    same(g->moves[0].location, "e4");  // not glued to its number
    REQUIRE(g->moves[0].comment.has_value());
}

TEST_CASE(
    "tree: an explicit zero move number is a number; a bare period run is not",
    "[tree]")
{
    struct row
    {
        std::string text;
        int number;
        std::size_t offset;  // where the first move is located
    };
    // An explicit zero, however spelled, is the number of the move and, glued
    // to it, the move's location; periods alone never are.
    for (auto const& r : {row {"0.e4 *", 0, 0},
                          row {"00.e4 *", 0, 0},
                          row {"0000000000.e4 *", 0, 0},
                          row {"0 e4 *", 0, 2},
                          row {"0. e4 *", 0, 3},
                          row {"1. 0.e4 *", 0, 3},
                          row {"1. 00 e4 *", 0, 6},
                          row {"1. 0... e4 *", 0, 8},
                          // the bare runs
                          row {"1. ... e4 *", 1, 7},
                          row {"1 ...e4 *", 1, 5},
                          row {"1.e4 *", 1, 0},
                          row {"1...e4 *", 1, 0}})
    {
        INFO(r.text);
        auto const g = one(r.text);
        REQUIRE(g.has_value());
        REQUIRE(g->moves.size() == 1);
        CHECK(g->moves[0].number == r.number);
        CHECK(g->moves[0].location.byte_offset == r.offset);
    }
    SECTION("the move after a zero number has none")
    {
        auto const g = one("0.e4 e5 *");
        REQUIRE(g.has_value());
        REQUIRE(g->moves.size() == 2);
        CHECK(g->moves[1].number == 0);
        CHECK(g->moves[1].location.byte_offset == 5);
    }
    SECTION("the reader keeps the two apart in its events")
    {
        // both carry value 0; a bare run starts with a period
        struct ev_row
        {
            std::string_view text;
            std::size_t index;  // of the zero-valued num event
            char first;
        };
        for (auto const& r :
             {ev_row {"0.e4 *", 0, '0'}, ev_row {"1 ...e4 *", 1, '.'}})
        {
            INFO(r.text);
            pgn::record_stream rs(pgn::make_source(r.text));
            auto const s = rs.next();
            REQUIRE(std::holds_alternative<pgn::unit>(s));
            auto const& u = std::get<pgn::unit>(s);
            REQUIRE(u.events.size() > r.index);
            CHECK(u.events[r.index].kind == pgn::token::num);
            CHECK(u.events[r.index].value == 0);
            CHECK(u.bytes[u.events[r.index].begin] == r.first);
        }
    }
}
