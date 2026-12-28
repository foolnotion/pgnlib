// Conformance tests of the lexy-backed streaming reader (spec/reader.md).
// Expected values are counted by hand from the specification, never taken from
// the implementation.

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pgnlib/reader.hpp"

#include <catch2/catch_test_macros.hpp>

#include "reader_support.hpp"

using namespace rt;
using namespace std::string_literals;

namespace
{

auto const test_data_dir = std::filesystem::path {PGNLIB_TEST_DATA_DIR};

auto pt(std::size_t o, std::size_t l = 1, std::size_t c = 1) -> position
{
    return {o, l, c};
}

struct ex_unit
{
    unit_kind kind;
    std::size_t b;
    std::size_t e;
    std::size_t line = 1;
    std::size_t col = 1;
};
struct ex_stop
{
    stop_reason why;
    stop_site site;
    std::optional<std::size_t> begin;
    std::size_t at;
    std::size_t resume;
    std::string fragment;
    std::optional<std::pair<std::size_t, std::size_t>>
        at_lc;  // line and column of `at`
};

auto const game_kind = unit_kind::game;
auto const stray_kind = unit_kind::stray;

auto eof_at(std::size_t at,
            std::size_t resume,
            std::size_t line = 0,
            std::size_t col = 0) -> ex_stop
{
    ex_stop s {stop_reason::eof,
               stop_site::none,
               std::nullopt,
               at,
               resume,
               "",
               std::nullopt};
    if (line != 0)
        s.at_lc = std::pair {line, col};
    return s;
}
auto stop_at(stop_reason why,
             stop_site site,
             std::optional<std::size_t> begin,
             std::size_t at,
             std::size_t resume,
             std::string fragment,
             std::size_t line = 0,
             std::size_t col = 0) -> ex_stop
{
    ex_stop s {why, site, begin, at, resume, std::move(fragment), std::nullopt};
    if (line != 0)
        s.at_lc = std::pair {line, col};
    return s;
}
auto bad_at(std::size_t begin,
            std::size_t at,
            std::size_t resume,
            std::string fragment,
            stop_site site = stop_site::unit,
            std::size_t line = 0,
            std::size_t col = 0) -> ex_stop
{
    return stop_at(stop_reason::malformed,
                   site,
                   begin,
                   at,
                   resume,
                   std::move(fragment),
                   line,
                   col);
}

auto begin_of(stop_copy const& s) -> std::size_t
{
    REQUIRE(s.begin.has_value());
    return s.begin.value().offset;
}

void check_outcome(outcome const& o,
                   std::vector<ex_unit> const& units,
                   ex_stop const& s)
{
    REQUIRE(o.units.size() == units.size());
    for (std::size_t i = 0; i != units.size(); ++i) {
        INFO("unit " << i);
        CHECK(o.units[i].kind == units[i].kind);
        CHECK(o.units[i].begin.offset == units[i].b);
        CHECK(o.units[i].end.offset == units[i].e);
        CHECK(o.units[i].begin.line == units[i].line);
        CHECK(o.units[i].begin.column == units[i].col);
    }
    CHECK(o.end.why == s.why);
    CHECK(o.end.site == s.site);
    CHECK(o.end.begin.has_value() == s.begin.has_value());
    if (o.end.begin && s.begin)
        CHECK(begin_of(o.end) == *s.begin);
    CHECK(o.end.at.offset == s.at);
    CHECK(o.end.resume.offset == s.resume);
    CHECK(o.end.fragment == s.fragment);
    if (s.at_lc) {
        CHECK(o.end.at.line == s.at_lc->first);
        CHECK(o.end.at.column == s.at_lc->second);
    }
}

auto chunkings() -> std::vector<std::pair<std::string, call_plan>>
{
    std::vector<std::pair<std::string, call_plan>> v;
    v.emplace_back("whole", whole());
    for (std::size_t n : {1U, 2U, 3U, 4U, 5U, 7U, 16U})
        v.emplace_back("fixed " + std::to_string(n), fixed(n));
    for (std::uint64_t seed = 1; seed <= 6; ++seed)
        v.emplace_back("seeded " + std::to_string(seed), seeded(seed, 9));
    return v;
}

// Every chunking must give the same expected outcome.
void expect(std::string const& input,
            stream_options const& opts,
            std::vector<ex_unit> const& units,
            ex_stop const& stop_ex)
{
    INFO("input: " << input << "  window: " << opts.window_bytes);
    for (auto const& [name, plan] : chunkings()) {
        INFO("chunking: " << name);
        check_outcome(run(input, opts, plan), units, stop_ex);
    }
}
void expect(std::string const& input,
            std::vector<ex_unit> const& units,
            ex_stop const& stop_ex)
{
    expect(input, with_window(4096), units, stop_ex);
}

auto ev(token k, std::uint32_t b, std::uint32_t e, std::uint32_t v = 0) -> event
{
    return {b, e, v, k};
}
auto same_events(std::vector<event> const& a, std::vector<event> const& b)
    -> bool
{
    return std::ranges::equal(a,
                              b,
                              [](event const& x, event const& y)
                              {
                                  return x.begin == y.begin && x.end == y.end
                                      && x.value == y.value && x.kind == y.kind;
                              });
}

}  // namespace

// ───────────────────────────── F: columns, resume, gaps
// ───────────────────────────
TEST_CASE("reader F1-F3: a percent line is an escape only at column one",
          "[reader][columns]")
{
    SECTION("F1: percent right after a comment is not an escape")
    {
        for (std::size_t w : {4096U, 5U})
            expect("{c}%x\n"s,
                   with_window(w),
                   {{stray_kind, 0, 3}},
                   bad_at(3, 3, 3, "", stop_site::unit, 1, 4));
    }
    SECTION("F2: nor after spaces, whatever the window")
    {
        auto const in = "{c}" + std::string(12, ' ') + "%x\n";
        for (std::size_t w : {4096U, 5U, 4U})
            expect(in,
                   with_window(w),
                   {{stray_kind, 0, 3}},
                   bad_at(15, 15, 3, "", stop_site::unit, 1, 16));
    }
    SECTION("F3: after a line break it is, unless it is indented")
    {
        expect("{c}\n%x\n"s, {{stray_kind, 0, 6}}, eof_at(7, 6, 3, 1));
        auto const o = run("{c}\n%x\n"s);
        REQUIRE(o.units.size() == 1);
        CHECK(same_events(o.units[0].events,
                          {ev(token::cmt, 0, 3), ev(token::esc, 4, 6)}));
        expect("{c}\n  %x\n"s,
               {{stray_kind, 0, 3}},
               bad_at(6, 6, 3, "", stop_site::unit, 2, 3));
    }
}

TEST_CASE(
    "reader F4: a separator elided from a small window is never reparsed from "
    "a compacted window",
    "[reader][columns]")
{
    auto const in = "{c}" + std::string(12, '\n') + "%x\n";
    expect(in, with_window(4096), {{stray_kind, 0, 17}}, eof_at(18, 17, 14, 1));
    expect(in,
           with_window(5),
           {},
           stop_at(stop_reason::window_exceeded,
                   stop_site::attachment,
                   0,
                   15,
                   0,
                   "{c}",
                   13,
                   1));
}

TEST_CASE("reader F5-F8: BOM, mid-line start, resume positions",
          "[reader][columns]")
{
    SECTION("F5: the byte after a BOM is column one")
    {
        auto const in = "\xEF\xBB\xBF%x\n*"s;
        expect(in,
               {{stray_kind, 3, 5, 1, 1}, {game_kind, 6, 7, 2, 1}},
               eof_at(7, 7));
        auto const o = run(in);
        CHECK(o.units[0].bom);
        CHECK_FALSE(o.units[1].bom);
        CHECK(o.units[0].from == pt(0));
        CHECK(o.units[0].begin == pt(3, 1, 1));
    }
    SECTION("F6: no escape after a result on the same line")
    {
        expect("*%x\n"s,
               {{game_kind, 0, 1}},
               bad_at(1, 1, 1, "", stop_site::unit, 1, 2));
    }
    SECTION("F7: the resume column decides")
    {
        stream_options mid;
        mid.start = pt(1, 1, 2);
        expect("%x\n"s, mid, {}, bad_at(1, 1, 1, "", stop_site::unit, 1, 2));
        auto col_one = stream_options {};
        col_one.start = pt(1, 1, 1);
        expect("%x\n"s, col_one, {{stray_kind, 1, 3, 1, 1}}, eof_at(4, 3));
    }
    SECTION("F8: start at an arbitrary position")
    {
        stream_options o;
        o.start = pt(100, 5, 1);
        expect("%x\n*\n"s,
               o,
               {{stray_kind, 100, 102, 5, 1}, {game_kind, 103, 104, 6, 1}},
               eof_at(105, 104, 7, 1));
        auto const r = run("%x\n*\n"s, o);
        CHECK(r.units[0].from == pt(100, 5, 1));
        CHECK(r.units[1].from == pt(102, 5, 3));
    }
}

TEST_CASE("reader F9-F12: gaps cost no window", "[reader][gap]")
{
    SECTION("F9: a BOM alone")
    {
        auto const bom = "\xEF\xBB\xBF"s;
        expect(bom, {}, eof_at(3, 0, 1, 1));
        expect(bom, with_window(3), {}, eof_at(3, 0, 1, 1));
        expect(bom,
               with_window(2),
               {},
               stop_at(stop_reason::window_exceeded,
                       stop_site::gap,
                       std::nullopt,
                       2,
                       0,
                       "",
                       1,
                       1));
    }
    SECTION("F10: 300 CRLF between games, every window from 3")
    {
        std::string in = "*";
        for (int i = 0; i != 300; ++i)
            in += "\r\n";
        in += "*";
        for (std::size_t w : {3U, 4U, 5U, 64U, 4096U})
            expect(in,
                   with_window(w),
                   {{game_kind, 0, 1}, {game_kind, 601, 602, 301, 1}},
                   eof_at(602, 602, 301, 2));
    }
    SECTION("F11: a CRLF is released only as a pair")
    {
        expect("\r\n*"s,
               with_window(1),
               {},
               stop_at(stop_reason::window_exceeded,
                       stop_site::gap,
                       std::nullopt,
                       1,
                       0,
                       "",
                       1,
                       2));
        expect(
            "\r\n*"s, with_window(2), {{game_kind, 2, 3, 2, 1}}, eof_at(3, 3));
        expect("\r\n\r\n*"s,
               with_window(2),
               {{game_kind, 4, 5, 3, 1}},
               eof_at(5, 5));
    }
    SECTION("F12: 100,000 line feeds cost a window of 64")
    {
        std::string in(100000, '\n');
        in += '*';
        source_log log;
        stream_options o = with_window(64);
        record_stream rs(chunked(in, whole(), log), o);
        auto const r = drain(rs);
        check_outcome(r,
                      {{game_kind, 100000, 100001, 100001, 1}},
                      eof_at(100001, 100001, 100001, 2));
        CHECK(log.largest_request <= 64);
    }
}

TEST_CASE(
    "reader F13: a header without movetext is malformed with its whole extent "
    "as fragment",
    "[reader]")
{
    auto const in = "[Event \"A\"]\n\n"s;
    expect(in, {}, bad_at(0, 13, 0, in, stop_site::unit, 3, 1));
}

// ───────────────────────────────── S: syntax
// ────────────────────────────────────
TEST_CASE("reader S1: glued NAGs are tokenised by the standard",
          "[reader][syntax]")
{
    expect("1.e4$1e5 *"s, {{game_kind, 0, 10}}, eof_at(10, 10));
    auto const o = run("1.e4$1e5 *"s);
    CHECK(same_events(o.units[0].events,
                      {ev(token::num, 0, 2, 1),
                       ev(token::san, 2, 4),
                       ev(token::nag, 4, 6, 1),
                       ev(token::san, 6, 8),
                       ev(token::res, 9, 10, 3)}));
    auto const m = run("e4$1$2.e5 *"s);
    REQUIRE(m.units.size() == 1);
    CHECK(same_events(m.units[0].events,
                      {ev(token::san, 0, 2),
                       ev(token::nag, 2, 4, 1),
                       ev(token::nag, 4, 6, 2),
                       ev(token::num, 6, 7),
                       ev(token::san, 7, 9),
                       ev(token::res, 10, 11, 3)}));
}

TEST_CASE("reader S2-S3: accepted shapes", "[reader][syntax]")
{
    struct row
    {
        std::string text;
        std::size_t end;
    };
    for (auto const& r : std::vector<row> {{"e4$1 *", 6},
                                           {"1.e4 *", 6},
                                           {"e4*", 3},
                                           {"O-O O-O-O *", 11},
                                           {"1 . e4 *", 8},
                                           {"e4!? *", 6},
                                           {"e4 $001 *", 9},
                                           {"Nf3+!! e8=Q# a1:b2 *", 20},
                                           {"-- *", 4}})
    {
        INFO(r.text);
        expect(r.text, {{game_kind, 0, r.end}}, eof_at(r.end, r.end));
    }
    auto const o = run("e4 $001 *"s);
    CHECK(same_events(o.units[0].events,
                      {ev(token::san, 0, 2),
                       ev(token::nag, 3, 7, 1),
                       ev(token::res, 8, 9, 3)}));
    auto const q = run("e4!? Nf3+?? *"s);
    CHECK(same_events(q.units[0].events,
                      {ev(token::san, 0, 4),
                       ev(token::san, 5, 11),
                       ev(token::res, 12, 13, 3)}));
}

TEST_CASE(
    "reader S4: NAG values are 0..255 and a rejected NAG ends the stream at "
    "its dollar",
    "[reader][syntax]")
{
    expect("$256 *"s, {}, bad_at(0, 0, 0, ""));
    expect("$ *"s, {}, bad_at(0, 0, 0, ""));
    expect("1.e4 $256 *"s, {}, bad_at(0, 5, 0, "1.e4 "));
    expect("e4 $300 *"s, {}, bad_at(0, 3, 0, "e4 "));
    expect("e4 $1000 *"s, {}, bad_at(0, 3, 0, "e4 "));
    expect("e4 $2555 *"s, {}, bad_at(0, 3, 0, "e4 "));
    for (auto const* ok : {"e4 $0 *",
                           "e4 $255 *",
                           "e4 $249 *",
                           "e4 $199 *",
                           "e4 $009 *",
                           "e4 $0000000000255 *"})
    {
        INFO(ok);
        auto const o = run(std::string {ok});
        REQUIRE(o.units.size() == 1);
        CHECK(o.end.why == stop_reason::eof);
    }
    CHECK(run("e4 $255 *"s).units[0].events[1].value == 255);
    CHECK(run("e4 $0000000000255 *"s).units[0].events[1].value == 255);
}

TEST_CASE(
    "reader S5-S8: symbols are maximal and results are exactly four tokens",
    "[reader][syntax]")
{
    for (auto const* bad : {"1e4 *", "1-0e4 *", "0-0 *", "1-0-", "0-0-0 *"}) {
        INFO(bad);
        expect(bad, {}, bad_at(0, 0, 0, ""));
    }
    expect("1-0*"s, {{game_kind, 0, 3}, {game_kind, 3, 4, 1, 4}}, eof_at(4, 4));
    expect("1-0."s, {{game_kind, 0, 3}}, bad_at(3, 3, 3, ""));
    expect("1/2-1/2 *"s,
           {{game_kind, 0, 7}, {game_kind, 8, 9, 1, 9}},
           eof_at(9, 9));
    CHECK(run("123456789 e4 *"s).units.size() == 1);
}

TEST_CASE(
    "reader S5-S8: a draw marker is a symbol, so a symbol character after it "
    "rejects the whole token",
    "[reader][syntax]")
{
    // One rejected token, anchored at its first byte, whatever the chunking:
    // no game is published for the draw, and no second game for what follows.
    for (auto const* bad :
         {"1/2-1/2x", "1/2-1/21-0", "1/2-1/20-1", "1/2-1/2_", "1/2-1/2-"})
    {
        INFO(bad);
        expect(bad, {}, bad_at(0, 0, 0, ""));
    }
    auto const tagged = "[Event \"G\"]\n1. e4 "s;
    expect(tagged + "1/2-1/21-0\n",
           {},
           bad_at(0, tagged.size(), 0, tagged, stop_site::unit, 2, 7));
    expect("e4 (e5 1/2-1/2x) *"s, {}, bad_at(0, 7, 0, "e4 (e5 "));
    // A decisive result is no different.
    expect(tagged + "1-01-0\n",
           {},
           bad_at(0, tagged.size(), 0, tagged, stop_site::unit, 2, 7));
}

TEST_CASE(
    "reader S5-S8: a self-terminating token or a comment may follow any result "
    "without whitespace",
    "[reader][syntax]")
{
    expect("1/2-1/2*"s,
           {{game_kind, 0, 7}, {game_kind, 7, 8, 1, 8}},
           eof_at(8, 8));
    expect("[Event \"G\"]\n1/2-1/2*"s,
           {{game_kind, 0, 19}, {game_kind, 19, 20, 2, 8}},
           eof_at(20, 20));
    expect("1/2-1/2{c}"s, {{game_kind, 0, 10}}, eof_at(10, 10));
    expect("1/2-1/2;c\n"s, {{game_kind, 0, 9}}, eof_at(10, 9, 2, 1));
    expect("1-0{c}"s, {{game_kind, 0, 6}}, eof_at(6, 6));
    expect("1-0*1/2-1/2x"s,
           {{game_kind, 0, 3}, {game_kind, 3, 4, 1, 4}},
           bad_at(4, 4, 4, ""));
    auto const o = run("1/2-1/2{c}"s);
    REQUIRE(o.units.size() == 1);
    CHECK(same_events(o.units[0].events,
                      {ev(token::res, 0, 7, 2), ev(token::cmt, 7, 10)}));
}

TEST_CASE(
    "reader S5-S8: a read that ends right after a draw marker does not publish "
    "it before the next bytes",
    "[reader][syntax]")
{
    auto const head = "[Event \"G\"]\n1. e4 1/2-1/2"s;
    for (auto policy : {reparse_policy::amortized, reparse_policy::immediate}) {
        stream_options o;
        o.reparse = policy;
        for (auto const* tail : {"1-0\n", "x\n"}) {
            INFO(tail);
            source_log log;
            record_stream rs(scripted({{head, {}, {}}, {tail, {}, {}}}, log),
                             o);
            auto const r = drain(rs);
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::malformed);
            CHECK(r.end.at.offset == head.size() - 7);
        }
        // The end of the input after the marker decides it.
        source_log log;
        record_stream rs(scripted({{head, {}, {}}}, log), o);
        auto const r = drain(rs);
        CHECK(r.units.size() == 1);
        CHECK(r.end.why == stop_reason::eof);
    }
}

TEST_CASE("reader S9-S11: tag names", "[reader][syntax]")
{
    expect("[1A \"x\"]*"s, {{game_kind, 0, 9}}, eof_at(9, 9));
    CHECK(same_events(run("[1A \"x\"]*"s).units[0].events,
                      {ev(token::tag, 0, 8),
                       ev(token::key, 1, 3),
                       ev(token::val, 4, 7),
                       ev(token::res, 8, 9, 3)}));
    expect("[A-B \"x\"]*"s, {}, bad_at(0, 1, 0, "["));
    expect("[_A \"x\"] e4 -- *"s, {{game_kind, 0, 16}}, eof_at(16, 16));
    expect("[ \"x\"]*"s, {}, bad_at(0, 2, 0, "[ "));
    expect("[A \"x\\q\"]*"s, {}, bad_at(0, 6, 0, "[A \"x\\"));
    expect("[A \"x\ny\"]*"s, {}, bad_at(0, 5, 0, "[A \"x"));
    expect("[A \"x\" @"s, {}, bad_at(0, 7, 0, "[A \"x\" "));
}

TEST_CASE("reader S12-S13: strays, tagless games, trailing junk",
          "[reader][syntax]")
{
    expect("*\n1-0\n"s,
           {{game_kind, 0, 1}, {game_kind, 2, 5, 2, 1}},
           eof_at(6, 5, 3, 1));
    expect("{c}\n*\n"s,
           {{stray_kind, 0, 3}, {game_kind, 4, 5, 2, 1}},
           eof_at(6, 5, 3, 1));
    expect("1-0 junk"s, {{game_kind, 0, 3}}, bad_at(4, 8, 3, "junk"));
    expect(
        "1-0 1-0"s, {{game_kind, 0, 3}, {game_kind, 4, 7, 1, 5}}, eof_at(7, 7));
    expect("this is not pgn"s, {}, bad_at(0, 15, 0, "this is not pgn"));
    expect("\f*"s, {}, bad_at(0, 0, 0, ""));
    expect("*\rx"s, {{game_kind, 0, 1}}, bad_at(1, 1, 1, ""));
    expect(""s, {}, eof_at(0, 0));
    expect(" \t\v\n\r\n "s, {}, eof_at(7, 0, 3, 2));
    expect("* )"s, {{game_kind, 0, 1}}, bad_at(2, 2, 1, ""));
    expect("[A \"x\"] 1. e4 \n[B \"y\"] *"s,
           {},
           bad_at(0, 15, 0, "[A \"x\"] 1. e4 \n", stop_site::unit, 2, 1));
}

// ─────────────────────────── tagless and zero-move games
// ────────────────────────────
TEST_CASE(
    "reader: tagless, zero-move and tagged games in LF, CRLF and mixed line "
    "ends",
    "[reader][syntax]")
{
    std::vector<std::string> const games {
        "*",
        "1-0",
        "1. e4 e5 1-0",
        "[A \"x\"]\n\n*",
        "[A \"x\"]\n[B \"y\"]\n\n1. e4 {c} e5 (1... c5) 2. Nf3 $1 *",
        "{lead}\n1. e4 *",
        "1. e4 *\n{after}"};
    auto const mix = [](std::string const& g)
    {
        std::string out;
        bool crlf = false;
        for (auto c : g) {
            if (c == '\n') {
                out += crlf ? "\r\n" : "\n";
                crlf = !crlf;
            } else
                out += c;
        }
        return out;
    };
    for (auto const& g : games) {
        for (auto const& text : {g, to_crlf(g), mix(g)}) {
            INFO(text);
            // The same games twice, separated by a blank line, to the end of
            // the input.
            auto in = text;
            in += "\n\n";
            in += text;
            in += "\n";
            auto const base = run(in);
            REQUIRE(base.end.why == stop_reason::eof);
            REQUIRE(base.units.size() >= 2);
            for (auto const& [name, plan] : chunkings()) {
                INFO(name);
                CHECK(same_outcome(base, run(in, {}, plan)));
            }
            // units tile the input: every byte is whitespace or inside a unit
            std::size_t at = 0;
            for (auto const& u : base.units) {
                for (; at != u.begin.offset; ++at)
                    CHECK(is_space(in, at) != 0);
                CHECK(in.substr(u.begin.offset, u.end.offset - u.begin.offset)
                      == u.bytes);
                at = u.end.offset;
            }
        }
    }
}

TEST_CASE(
    "reader: tag sections with blank lines, trivia, tagless annotated games",
    "[reader][syntax]")
{
    auto const in = "[A \"1\"]\n\n[B \"2\"]\n\n\n{c} 1. e4 {x} e5 *\n"s;
    auto const o = run(in);
    REQUIRE(o.units.size() == 1);
    CHECK(o.units[0].kind == game_kind);
    CHECK(o.units[0].end.offset == in.size() - 1);
    CHECK(same_events(o.units[0].events,
                      {ev(token::tag, 0, 7),
                       ev(token::key, 1, 2),
                       ev(token::val, 3, 6),
                       ev(token::tag, 9, 16),
                       ev(token::key, 10, 11),
                       ev(token::val, 12, 15),
                       ev(token::cmt, 19, 22),
                       ev(token::num, 23, 25, 1),
                       ev(token::san, 26, 28),
                       ev(token::cmt, 29, 32),
                       ev(token::san, 33, 35),
                       ev(token::res, 36, 37, 3)}));
    // trivia inside a tag pair come first (pgnlib's completion order); a
    // column-one % line is an escape there
    auto const t = "[A\n% e\n{c} \"x\"]\n1. e4 *"s;
    auto const trivia = run(t);
    REQUIRE(trivia.units.size() == 1);
    CHECK(same_events(trivia.units[0].events,
                      {ev(token::esc, 3, 6),
                       ev(token::cmt, 7, 10),
                       ev(token::tag, 0, 15),
                       ev(token::key, 1, 2),
                       ev(token::val, 11, 14),
                       ev(token::num, 16, 18, 1),
                       ev(token::san, 19, 21),
                       ev(token::res, 22, 23, 3)}));
    // comments and escapes are bytes, whatever they hold
    auto const bytes = "{\xFF\xFE NUL\0 \xC3(}\n; \x80 end\n%\x01\n*"s;
    auto const ob = run(bytes);
    REQUIRE(ob.units.size() == 2);
    CHECK(ob.units[0].kind == stray_kind);
    CHECK(ob.units[0].bytes == "{\xFF\xFE NUL\0 \xC3(}\n; \x80 end\n%\x01"s);
    CHECK(ob.units[1].kind == game_kind);
}

// ────────────────────────── A: attachments, elision, window
// ────────────────────────
TEST_CASE("reader A1-A4: attachments need contiguous bytes", "[reader][window]")
{
    SECTION(
        "A1: the opener is visible, so the unterminated comment is syntax; "
        "otherwise a limit")
    {
        expect("*   {"s,
               with_window(5),
               {},
               bad_at(0, 5, 0, "*   {", stop_site::attachment));
        expect("*   {"s,
               with_window(4),
               {},
               stop_at(stop_reason::window_exceeded,
                       stop_site::attachment,
                       0,
                       4,
                       0,
                       "*"));
    }
    SECTION("A2: a stray's unterminated brace follows the same rule")
    {
        expect("{a}  {"s,
               with_window(6),
               {},
               bad_at(0, 6, 0, "{a}  {", stop_site::attachment));
    }
    SECTION("A3: no opener in sight, the look-ahead does not fit")
    {
        auto const in = "[A \"x\"]* \r\n[B \"y\"]*"s;
        expect(in,
               with_window(9),
               {},
               stop_at(stop_reason::window_exceeded,
                       stop_site::attachment,
                       0,
                       10,
                       0,
                       "[A \"x\"]*",
                       1,
                       11));
        expect(in,
               with_window(10),
               {{game_kind, 0, 8}, {game_kind, 11, 19, 2, 1}},
               eof_at(19, 19, 2, 9));
    }
    SECTION("A4: an unterminated comment has no extent")
    {
        auto const in = "* {unterminated\n"s;
        expect(in,
               with_window(16),
               {},
               bad_at(0, 16, 0, in, stop_site::attachment));
        expect(in,
               with_window(8),
               {},
               stop_at(stop_reason::window_exceeded,
                       stop_site::attachment,
                       0,
                       8,
                       0,
                       "*"));
    }
}

TEST_CASE("reader: ownership of comments, blank lines and escape lines",
          "[reader][ownership]")
{
    // a comment after the result belongs to that game, across blank lines
    expect("*\n\n\n  {c}  \n[B \"y\"]*"s,
           {{game_kind, 0, 9}, {game_kind, 12, 20, 5, 1}},
           eof_at(20, 20, 5, 9));
    // a ; comment keeps its own trailing blanks and ends before its terminator
    expect("* ; c  \n*"s,
           {{game_kind, 0, 7}, {game_kind, 8, 9, 2, 1}},
           eof_at(9, 9));
    // a column-one % line after a result starts a stray, which owns the
    // comments after it
    expect("* {c1}\n% e\n{c2}\n[B \"y\"]*"s,
           {{game_kind, 0, 6},
            {stray_kind, 7, 15, 2, 1},
            {game_kind, 16, 24, 4, 1}},
           eof_at(24, 24, 4, 9));
    // a comment before the first game is a stray, not joined to the game after
    // it
    expect("{intro}\n1. e4 *"s,
           {{stray_kind, 0, 7}, {game_kind, 8, 15, 2, 1}},
           eof_at(15, 15));
    // a header-only game before another header is one game with two tags
    expect("[A \"1\"]\n[B \"2\"]\n*"s, {{game_kind, 0, 17}}, eof_at(17, 17));
    // a stray run is one unit
    expect("{a} ; b\n% c\n{d}"s, {{stray_kind, 0, 15}}, eof_at(15, 15));
}

TEST_CASE("reader: bytes inside a game are never released", "[reader][window]")
{
    // whitespace inside a unit counts toward the window
    auto const in = "[A \"x\"]\n\n\n\n\n\n1. e4 *"s;
    CHECK(run(in, with_window(in.size() + 1)).end.why == stop_reason::eof);
    auto const small = run(in, with_window(in.size() - 1));
    CHECK(small.end.why == stop_reason::window_exceeded);
    CHECK(small.end.site == stop_site::unit);
    CHECK(small.end.fragment == in.substr(0, in.size() - 1));
    CHECK(small.end.at.offset == in.size() - 1);
    CHECK(begin_of(small.end) == 0);
}

// ───────────────────── X, C, K: competing outcomes (scripted sources)
// ────────────────────
TEST_CASE(
    "reader X1: a probe byte that carries an error is an error, not a limit",
    "[reader][faults]")
{
    auto const script = []
    { return std::vector<call_step> {{"*", {}, {}}, {"*", eio, {}}}; };
    {
        source_log log;
        record_stream rs(scripted(script(), log), with_window(1));
        auto const o = drain(rs);
        CHECK(o.units.empty());
        CHECK(o.end.why == stop_reason::source_error);
        CHECK(o.end.site == stop_site::attachment);
        CHECK(begin_of(o.end) == 0);
        CHECK(o.end.at.offset == 1);
        CHECK(o.end.ec == eio);
        CHECK(o.end.seen.source_offset
              == 2);  // the probe byte is counted and never parsed
        CHECK_FALSE(log.after_end);
    }
    {
        source_log log;
        record_stream rs(scripted(script(), log), with_window(2));
        auto const o = drain(rs);
        REQUIRE(o.units.size() == 1);
        CHECK(o.units[0].begin.offset == 0);
        CHECK(o.units[0].end.offset == 1);
        CHECK(o.end.why == stop_reason::source_error);
        CHECK(o.end.site == stop_site::attachment);
        CHECK(begin_of(o.end) == 1);
        CHECK(o.end.at.offset == 2);
        CHECK(o.end.resume == pt(1, 1, 2));
        CHECK(o.end.ec == eio);
        CHECK_FALSE(log.after_end);
    }
}

TEST_CASE("reader C1-C3: cancellation at a decision point", "[reader][faults]")
{
    SECTION("C1: raised inside the call that returns the probe byte")
    {
        bool raised = false;
        source_log log;
        std::vector<call_step> steps {{"*", {}, {}},
                                      {"*", {}, [&] { raised = true; }}};
        stream_options o = with_window(1);
        o.cancel = [&] { return raised; };
        record_stream rs(scripted(steps, log), o);
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::canceled);
        CHECK(r.end.site == stop_site::attachment);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 1);
        CHECK_FALSE(r.end.ec);
        CHECK(r.end.seen.source_offset == 2);
    }
    SECTION(
        "C2: true at the final poll over a decided unit: nothing is published")
    {
        auto const in = "*\n*"s;
        std::size_t polls = 0;
        source_log log;
        stream_options o;
        o.cancel = [&] { return ++polls, false; };
        {
            record_stream rs(chunked(in, whole(), log), o);
            REQUIRE(std::holds_alternative<unit>(rs.next()));
        }
        auto const first = polls;
        polls = 0;
        o.cancel = [&] { return ++polls >= first; };
        source_log log2;
        record_stream rs(chunked(in, whole(), log2), o);
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::canceled);
        CHECK(r.end.site == stop_site::unit);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 1);
        CHECK(r.end.resume == pt(0));
    }
    SECTION(
        "C3: raised inside the call that returns the error: the error is kept")
    {
        bool raised = false;
        source_log log;
        std::vector<call_step> steps {{"*", {}, {}},
                                      {"", eio, [&] { raised = true; }}};
        stream_options o;
        o.cancel = [&] { return raised; };
        record_stream rs(scripted(steps, log), o);
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::canceled);
        CHECK(r.end.site == stop_site::attachment);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 1);
        CHECK(r.end.ec == eio);
    }
}

TEST_CASE("reader C4, K1: a decided rejection outranks a latched error",
          "[reader][faults]")
{
    {
        source_log log;
        record_stream rs(scripted({{"1e4 ", eio, {}}}, log));
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::malformed);
        CHECK(r.end.site == stop_site::unit);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 0);
        CHECK(r.end.ec == eio);
    }
    {
        source_log log;
        record_stream rs(scripted({{"1.e4 $256 ", eio, {}}}, log),
                         with_window(64));
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::malformed);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 5);
        CHECK(r.end.fragment == "1.e4 ");
        CHECK(r.end.ec == eio);
    }
}

TEST_CASE("reader C5: a terminal stop is sticky, with no poll and no I/O",
          "[reader][faults]")
{
    struct row
    {
        std::string text;
        stream_options opts;
        std::error_code ec;
    };
    std::vector<row> rows {{"*"s, {}, {}},
                           {"* )"s, {}, {}},
                           {"* {never closed"s, with_window(6), {}},
                           {"* {c}"s, {}, eio},
                           {"(((("s,
                            []
                            {
                                auto o = with_window(64);
                                o.max_nesting = 2;
                                return o;
                            }(),
                            {}},
                           {""s, {}, {}}};
    for (auto& r : rows) {
        INFO(r.text);
        std::size_t polls = 0;
        r.opts.cancel = [&] { return ++polls, false; };
        source_log log;
        record_stream rs(chunked(r.text, fixed(2), log, r.ec), r.opts);
        auto const first = drain(rs);
        auto const polls_before = polls;
        auto const calls_before = log.calls;
        for (int i = 0; i != 3; ++i) {
            auto s = rs.next();
            REQUIRE(std::holds_alternative<stop>(s));
            auto const& st = std::get<stop>(s);
            CHECK(copy_of(st).why == first.end.why);
            CHECK(same_stop(copy_of(st), first.end));
            CHECK(st.fragment == first.end.fragment);
        }
        CHECK(polls == polls_before);
        CHECK(log.calls == calls_before);
        CHECK_FALSE(log.after_end);
    }
    // the fragment view itself does not move or change
    auto const text = "* )\n[x\n"s;
    record_stream rs(pgn::make_source(text));
    (void)rs.next();
    auto const a = rs.next();
    auto const b = rs.next();
    REQUIRE(std::holds_alternative<stop>(a));
    CHECK(std::get<stop>(a).fragment.data()
          == std::get<stop>(b).fragment.data());
}

TEST_CASE("reader: precedence and source contract", "[reader][faults]")
{
    SECTION("an error at the very start")
    {
        source_log log;
        record_stream rs(scripted({{"", eio, {}}}, log));
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.site == stop_site::gap);
        CHECK_FALSE(r.end.begin.has_value());
        CHECK(r.end.ec == eio);
    }
    SECTION("whitespace then an error: the released gap is not a unit")
    {
        source_log log;
        record_stream rs(scripted({{"\n\n  ", eio, {}}}, log));
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.site == stop_site::gap);
        CHECK(r.end.at.offset == 4);
        CHECK(r.end.at.line == 3);
    }
    SECTION("an error is never turned into the end of input")
    {
        for (std::size_t k = 0; k != 6; ++k) {
            auto const data = "*\n*\n*\n"s.substr(0, k);
            for (bool with_bytes : {true, false}) {
                source_log log;
                record_stream rs(chunked(data, fixed(1), log, eio, with_bytes));
                auto const r = drain(rs);
                CHECK(r.end.why == stop_reason::source_error);
                CHECK(r.end.ec == eio);
                CHECK_FALSE(log.after_end);
            }
        }
    }
    SECTION("a call that claims more bytes than it was given is a source error")
    {
        record_stream rs([](std::span<char> out)
                         { return read_result {out.size() + 1, {}}; });
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.ec == std::make_error_code(std::errc::invalid_argument));
    }
}

// ───────────────────────────── limits: events, nesting
// ──────────────────────────────
namespace
{
auto nested(std::size_t depth) -> std::string
{
    std::string s = "e4 ";
    for (std::size_t i = 0; i != depth; ++i)
        s += "(d4 ";
    for (std::size_t i = 0; i != depth; ++i)
        s += ") ";
    return s + "*";
}
}  // namespace

TEST_CASE("reader: the event limit truncates without losing the unit",
          "[reader][limits]")
{
    auto const in = "1. e4 e5 *\n\n% esc\n\n[A \"x\"] 1. d4 *"s;
    auto opts = [](std::size_t m)
    {
        stream_options o;
        o.max_events = m;
        return o;
    };
    auto const full = run(in, opts(100));
    REQUIRE(full.units.size() == 3);
    CHECK(full.units[0].events.size() == 4);
    CHECK_FALSE(full.units[0].truncated);
    SECTION("exactly at the limit nothing is lost")
    {
        auto const o = run(in, opts(4));
        REQUIRE(o.units.size() == 3);
        CHECK_FALSE(o.units[0].truncated);
        CHECK(o.units[0].events.size() == 4);
        CHECK(o.units[1].kind == stray_kind);
        CHECK_FALSE(o.units[1].truncated);
    }
    SECTION(
        "one over: the unit is framed, its events are empty, nothing after it "
        "changes")
    {
        auto const o = run(in, opts(3));
        REQUIRE(o.units.size() == 3);
        CHECK(o.units[0].truncated);
        CHECK(o.units[0].events.empty());
        CHECK(o.units[0].kind == game_kind);
        CHECK(o.units[0].bytes == "1. e4 e5 *");
        CHECK_FALSE(o.units[1].truncated);  // one event
        CHECK(o.units[2].truncated);  // tag, key, val, num, san, res
        CHECK(o.units[2].bytes == "[A \"x\"] 1. d4 *");
        CHECK(o.end.why == stop_reason::eof);
    }
    SECTION("a zero limit stores nothing but frames everything")
    {
        auto const o = run(in, opts(0));
        REQUIRE(o.units.size() == 3);
        for (auto const& u : o.units) {
            CHECK(u.truncated);
            CHECK(u.events.empty());
        }
    }
}

TEST_CASE(
    "reader: variation nesting is a configurable limit, reported as a limit",
    "[reader][limits]")
{
    auto opts = [](std::size_t n)
    {
        stream_options o;
        o.max_nesting = n;
        return o;
    };
    SECTION("the default is 256: 256 parses, 257 stops")
    {
        CHECK(run(nested(256)).end.why == stop_reason::eof);
        auto const in = nested(257);
        auto const o = run(in);
        CHECK(o.units.empty());
        CHECK(o.end.why == stop_reason::nesting_exceeded);
        CHECK(o.end.site == stop_site::unit);
        CHECK(begin_of(o.end) == 0);
        // the first excess level is the 257th '('
        auto at = std::size_t {2};
        for (std::size_t i = 0; i != 256; ++i)
            at = in.find('(', at) + 1;
        CHECK(o.end.at.offset == in.find('(', at));
        CHECK(o.end.fragment == in.substr(0, o.end.at.offset));
        for (auto const& [name, plan] : chunkings()) {
            INFO(name);
            CHECK(same_outcome(o, run(in, {}, plan)));
        }
    }
    SECTION("a smaller or zero limit")
    {
        CHECK(run(nested(3), opts(3)).end.why == stop_reason::eof);
        CHECK(run(nested(4), opts(3)).end.why == stop_reason::nesting_exceeded);
        CHECK(run(nested(1), opts(0)).end.why == stop_reason::nesting_exceeded);
        CHECK(run(nested(0), opts(0)).end.why == stop_reason::eof);
        // siblings do not add up: only depth counts
        CHECK(run("e4 (d4) (d4) (d4 (c4) (c4)) *"s, opts(2)).end.why
              == stop_reason::eof);
    }
    SECTION("the hard ceiling bounds the native stack")
    {
        CHECK(
            run(nested(max_nesting_ceiling), opts(static_cast<std::size_t>(-1)))
                .end.why
            == stop_reason::eof);
        auto const o = run(nested(max_nesting_ceiling + 1),
                           opts(static_cast<std::size_t>(-1)));
        CHECK(o.end.why == stop_reason::nesting_exceeded);
    }
    SECTION(
        "a limit stop says nothing about validity: a larger limit accepts the "
        "same bytes")
    {
        CHECK(run(nested(10), opts(9)).end.why
              == stop_reason::nesting_exceeded);
        CHECK(run(nested(10), opts(10)).end.why == stop_reason::eof);
    }
}

// ───────────────────────── chunk independence, cuts, windows
// ──────────────────────────
namespace
{
auto fixture(char const* name) -> std::string
{
    return read_file(test_data_dir / name);
}

auto corpus() -> std::vector<doc>
{
    std::vector<doc> d;
    for (auto const* f : {"zukertort_steinitz_1886.pgn",
                          "libscid_annotations.pgn",
                          "libscid_multi.pgn",
                          "libscid_moves.pgn",
                          "libscid_clock_columns.pgn",
                          "libscid_illegal.pgn",
                          "nested_variations.pgn"})
    {
        auto t = fixture(f);
        d.push_back({f, t});
        d.push_back({std::string {f} + " (CRLF)", to_crlf(t)});
    }
    d.push_back(
        {"bom",
         "\xEF\xBB\xBF[A \"x\"]\r\n\r\n1. e4 {c} e5 *\r\n\r\n% esc\r\n{s}\r\n\r\n"s
             + "{late} 1-0"s});
    d.push_back({"mixed",
                 "{intro}\n[A \"x\"]\n\n[B \"y\"]\r\n{in tag}\n\n1.e4$1e5 "
                 "(1.d4 ; line\n d5) {c1}\n  {c2}\n\n\n*\n\n\n\n"
                 "% escape\n;semi\n\n\n1. c4 *\n1-0 0-1 1/2-1/2*\n"});
    d.push_back({"blanks",
                 "*" + std::string(40, '\n') + "{late}" + std::string(30, ' ')
                     + "*\n\n\n\n" + std::string(50, '\n') + "% e"
                     + std::string(3, '\n') + "[T \"v\"]\n"
                     + std::string(20, '\n') + "e4 *"});
    return d;
}

// short documents: cut at every offset
auto short_docs() -> std::vector<doc>
{
    return {
        {"a",
         "[A \"x\"]\n\n1. e4 $1 {c} e5 (1... c5) 2. Nf3 1-0\n\n{after}\n%e\n*"},
        {"b", "{c}\r\n%x\r\n;s\r\n[B \"y\\\"z\"]\r\n1.e4$1e5 e4!? *\r\n"},
        {"c", "*\n1-0\n1/2-1/2\n0-1\n"},
        {"d", "\xEF\xBB\xBF{x}\n[A \"1\"]\n[B \"2\"]\n1. d4 *"}};
}
}  // namespace

TEST_CASE("reader: every chunking, window and call size gives the same units",
          "[reader][chunks]")
{
    for (auto const& d : corpus()) {
        INFO(d.name);
        auto const base = run(d.text);
        REQUIRE(base.end.why == stop_reason::eof);
        REQUIRE_FALSE(base.units.empty());
        for (auto const& [name, plan] : chunkings()) {
            INFO(name);
            CHECK(same_outcome(base, run(d.text, {}, plan)));
        }
        for (std::size_t rb : {1U, 3U, 100U}) {  // R3: different read sizes
            stream_options o;
            o.read_bytes = rb;
            CHECK(same_outcome(base, run(d.text, o)));
        }
    }
}

TEST_CASE(
    "reader: the input cut at every offset behaves the same under every "
    "chunking",
    "[reader][chunks]")
{
    for (auto const& d : short_docs()) {
        INFO(d.name);
        for (std::size_t cut = 0; cut <= d.text.size(); ++cut) {
            auto const in = d.text.substr(0, cut);
            INFO("cut " << cut);
            auto const base = run(in);
            for (auto const& plan : {fixed(1), fixed(3), seeded(7, 5)}) {
                auto const o = run(in, {}, plan);
                REQUIRE(same_outcome(base, o));
            }
        }
    }
}

TEST_CASE("reader: the watermark counts the bytes the source returned",
          "[reader][chunks]")
{
    for (auto const& d : short_docs()) {
        for (auto const& [name, plan] : chunkings()) {
            INFO(d.name << " " << name);
            source_log log;
            stream_options o;
            o.start = pt(0);
            record_stream rs(chunked(d.text, plan, log), o);
            for (;;) {
                auto s = rs.next();
                if (auto* u = std::get_if<unit>(&s)) {
                    CHECK(u->seen.source_offset == log.bytes);
                    if (u->seen.eof)
                        CHECK(log.bytes == d.text.size());
                    continue;
                }
                auto const& st = std::get<stop>(s);
                CHECK(st.seen.source_offset == log.bytes);
                CHECK(st.why == stop_reason::eof);
                CHECK(st.seen.eof);
                break;
            }
        }
    }
}

TEST_CASE(
    "reader: units and gaps partition the input; nothing is lost or invented",
    "[reader][partition]")
{
    auto check = [](std::string const& in, outcome const& o, position start)
    {
        position at = start;  // the end of the previous unit
        std::size_t off = 0;
        for (auto const& u : o.units) {
            REQUIRE(u.from == at);
            // gap bytes: a BOM at offset 0, then whitespace
            auto gap_begin = u.from.offset - start.offset;
            auto gap_end = u.begin.offset - start.offset;
            std::size_t i = gap_begin;
            if (start.offset == 0 && i == 0 && in.starts_with("\xEF\xBB\xBF")
                && u.bom)
                i = 3;
            for (; i < gap_end; i += is_space(in, i))
                REQUIRE(is_space(in, i) != 0);
            REQUIRE(i == gap_end);
            REQUIRE(u.begin == position_at(in, start, u.begin.offset));
            REQUIRE(u.end == position_at(in, start, u.end.offset));
            REQUIRE(u.bytes
                    == in.substr(gap_end, u.end.offset - u.begin.offset));
            REQUIRE(u.bytes.size() > 0);
            REQUIRE(is_space(u.bytes, 0) == 0);
            REQUIRE(u.seen.source_offset >= u.end.offset);
            at = u.end;
            off = u.end.offset - start.offset;
        }
        REQUIRE(o.end.resume == at);
        // the unpublished suffix starts at `resume`: for a clean end it is
        // whitespace only
        if (o.end.why == stop_reason::eof) {
            REQUIRE(o.end.at.offset == start.offset + in.size());
            for (std::size_t i = off; i < in.size(); i += is_space(in, i))
                REQUIRE(is_space(in, i) != 0);
            REQUIRE(o.end.at == position_at(in, start, o.end.at.offset));
        } else if (o.end.begin) {
            auto const b = begin_of(o.end) - start.offset;
            REQUIRE(o.end.at.offset >= begin_of(o.end));
            REQUIRE(o.end.at == position_at(in, start, o.end.at.offset));
            if (o.end.why == stop_reason::malformed)
                REQUIRE(o.end.fragment
                        == in.substr(b, o.end.at.offset - begin_of(o.end)));
        }
    };
    for (auto const& d : corpus()) {
        INFO(d.name);
        check(d.text, run(d.text), pt(0));
        check(d.text, run(d.text, {}, fixed(3)), pt(0));
    }
    // documents that end in a rejection
    for (auto const* bad : {"*\n  junk here\n",
                            "[A \"x\"]\n1. e4 e5\n",
                            "{c} %x",
                            "*\n*\n$300",
                            "\n\n  1. e4 e4!!! *"})
    {
        INFO(bad);
        auto const in = std::string {bad};
        auto const o = run(in);
        CHECK(o.end.why == stop_reason::malformed);
        check(in, o, pt(0));
    }
}

TEST_CASE(
    "reader: resuming at the end of any unit reproduces the uninterrupted tail",
    "[reader][resume]")
{
    for (auto const& d : corpus()) {
        INFO(d.name);
        auto const base = run(d.text);
        for (std::size_t i = 0; i != base.units.size(); ++i) {
            auto const at = base.units[i].end;
            auto const tail = d.text.substr(at.offset);
            stream_options o;
            o.start = at;
            auto const o1 = run(tail, o);
            auto const o2 = run(tail, o, seeded(i + 1, 11));
            REQUIRE(o1.units.size() == base.units.size() - i - 1);
            for (std::size_t k = 0; k != o1.units.size(); ++k)
                REQUIRE(same_unit(o1.units[k], base.units[i + 1 + k]));
            REQUIRE(same_stop(o1.end, base.end));
            REQUIRE(same_outcome(o1, o2));
        }
    }
    SECTION("a malformed stop is reproduced from its resume point")
    {
        auto const in = "*\n1-0 junk\n"s;
        auto const base = run(in);
        REQUIRE(base.units.size() == 2);
        REQUIRE(base.end.why == stop_reason::malformed);
        stream_options o;
        o.start = base.end.resume;
        auto const again = run(in.substr(base.end.resume.offset), o);
        CHECK(again.units.empty());
        CHECK(same_stop(again.end, base.end));
    }
}

TEST_CASE(
    "reader: a window of the unit plus two bytes always suffices, and larger "
    "never hurts",
    "[reader][window]")
{
    auto docs = corpus();
    docs.push_back({"strays", "{a}\n\n\n  {b} ; c\n% d\n\n\n*\n\n\n"});
    docs.push_back(
        {"crlf blanks",
         to_crlf("*\n\n\n\n{x}\n\n\n\n\n[A \"1\"]\n\n\n1. e4 *\n\n\n\n")});
    for (auto const& d : docs) {
        INFO(d.name);
        auto const base = run(d.text);
        REQUIRE(base.end.why == stop_reason::eof);
        std::size_t largest = 0;
        for (auto const& u : base.units)
            largest = std::max(largest, u.end.offset - u.begin.offset);
        auto bound = largest + 2;
        if (d.text.find('\r') != std::string::npos)
            bound = std::max<std::size_t>(bound, 2);
        if (d.text.starts_with("\xEF\xBB\xBF"))
            bound = std::max<std::size_t>(bound, 3);
        std::optional<std::size_t> first_ok;
        // every small window, and the neighbourhood of the bound
        std::vector<std::size_t> windows;
        for (std::size_t w = 1; w <= bound + 2; ++w)
            if (w <= 24 || w + 4 >= bound)
                windows.push_back(w);
        bool const small_doc = d.text.size() < 300;
        for (auto const w : windows) {
            INFO("window " << w);
            std::vector<call_plan> plans {whole()};
            if (small_doc) {
                plans.push_back(fixed(1));
                plans.push_back(seeded(w, 6));
            }
            for (auto const& plan : plans) {
                auto const o = run(d.text, with_window(w), plan);
                if (o.end.why == stop_reason::eof) {
                    CHECK(same_outcome(base, o));
                } else {
                    // a small window stops earlier with a limit; it never
                    // yields a different unit
                    CHECK(o.end.why == stop_reason::window_exceeded);
                    CHECK(same_prefix(base, o));
                }
            }
            auto const ok =
                run(d.text, with_window(w)).end.why == stop_reason::eof;
            if (ok && !first_ok)
                first_ok = w;
            if (first_ok)
                CHECK(ok);  // upward closed
            if (w >= bound)
                CHECK(ok);
        }
        REQUIRE(first_ok.has_value());
        CHECK(*first_ok <= bound);
    }
}

TEST_CASE("reader: a smaller window never yields a different unit or rejection",
          "[reader][window]")
{
    std::vector<doc> docs {
        {"F1", "{c}%x\n"},
        {"F2", "{c}" + std::string(12, ' ') + "%x\n"},
        {"F3", "{c}\n  %x\n"},
        {"F4", "{c}" + std::string(12, '\n') + "%x\n"},
        {"F5", "\xEF\xBB\xBF%x\n*"},
        {"F6", "*%x\n"},
        {"A1", "*   {"},
        {"A2", "{a}  {"},
        {"A3", "[A \"x\"]* \r\n[B \"y\"]*"},
        {"A4", "* {unterminated\n"},
        {"S4", "1.e4 $256 *"},
        {"S7", "1-0."},
        {"S8", "1/2-1/2x"},
        {"S8 run-on", "[A \"x\"] e4 1/2-1/21-0"},
        {"S13", "1-0 junk"},
        {"tag line", "[A \"x\"] 1. e4 \n[B \"y\"] *"},
        {"nesting", "e4 (d4 (c4 (b4))) *"},
        {"blank lines", "*\n\n\n{c}\n\n\n\n% e\n\n\n\n1. e4 *\n"},
        {"lone CR", "*\r\n*\rx"},
    };
    for (auto const& d : docs) {
        INFO(d.name);
        stream_options big = with_window(4096);
        big.max_nesting = 2;
        auto const base = run(d.text, big);
        for (std::size_t w = 1; w <= d.text.size() + 3; ++w) {
            for (auto const& plan : {whole(), fixed(1)}) {
                INFO("window " << w);
                auto o = with_window(w);
                o.max_nesting = 2;
                auto const r = run(d.text, o, plan);
                REQUIRE(same_prefix(base, r));
                if (r.end.why == stop_reason::window_exceeded)
                    continue;  // a limit, which says nothing about validity
                // any other stop is the one the large window reaches, unit for
                // unit
                REQUIRE(same_outcome(base, r));
            }
        }
    }
}

TEST_CASE("reader: documents from Motif's importer tests", "[reader][motif]")
{
    // verbatim from
    // motif-chess-codec-reconcile/test/source/motif_import/pgn_reader_test.cpp
    auto const two_games = R"pgn(
[Event "Game1"]
[White "Alice"]
[Black "Bob"]
[Result "1-0"]

1. e4 e5 2. Nf3 Nc6 1-0

[Event "Game2"]
[White "Charlie"]
[Black "Dave"]
[Result "0-1"]

1. d4 d5 0-1
)pgn"s;
    auto const second_bad = R"pgn(
[Event "E1"]
[White "Alice"]
[Black "Bob"]
[Result "1-0"]

1. e4 e5 2. Nf3 Nc6 1-0

[Event "E2"]
[White "Broken"]
[Black "Game"
[Result "1-0"]

1. XXXX_invalid_san 1-0

[Event "E3"]
[White "Charlie"]
[Black "Dave"]
[Result "0-1"]

1. d4 d5 0-1
)pgn"s;
    auto const comment_with_tag = R"pgn(
[Event "CommentGame1"]
[White "Alice"]
[Black "Bob"]
[Result "1-0"]

1. e4 {
[Event "Fake"]
still comment
} e5 1-0

[Event "CommentGame2"]
[White "Charlie"]
[Black "Dave"]
[Result "0-1"]

1. d4 d5 0-1
)pgn"s;
    for (auto const& [name, plan] : chunkings()) {
        INFO(name);
        auto const a = run(two_games, {}, plan);
        REQUIRE(a.units.size() == 2);
        CHECK(a.units[0].bytes.starts_with("[Event \"Game1\"]"));
        CHECK(a.units[1].bytes.ends_with("0-1"));
        CHECK(a.end.why == stop_reason::eof);
        auto const c = run(comment_with_tag, {}, plan);
        REQUIRE(c.units.size() == 2);
        CHECK(c.units[0].bytes.ends_with("e5 1-0"));
        CHECK(c.units[1].bytes.starts_with("[Event \"CommentGame2\"]"));
        // a tag value that never closes: the first game is framed, then the
        // stream stops at the next tag line (the reader never recovers into the
        // games after it)
        auto const b = run(second_bad, {}, plan);
        REQUIRE(b.units.size() == 1);
        CHECK(b.units[0].bytes.ends_with("Nc6 1-0"));
        CHECK(b.end.why == stop_reason::malformed);
        auto const bracket = second_bad.find("[Black \"Game\"\n") + 14;
        CHECK(b.end.at.offset == bracket);
        auto const first = begin_of(b.end);
        CHECK(first == second_bad.find("[Event \"E2\"]"));
        CHECK(b.end.fragment == second_bad.substr(first, bracket - first));
        CHECK(b.end.resume.offset == b.units[0].end.offset);
    }
}

// ─────────────────────────── faults and cancellation sweeps
// ───────────────────────────
TEST_CASE(
    "reader: an error after every byte never loses, invents or reorders a unit",
    "[reader][faults]")
{
    for (auto const& d : short_docs()) {
        INFO(d.name);
        auto const base = run(d.text);
        for (std::size_t k = 0; k != d.text.size(); ++k) {
            for (bool with_bytes : {true, false}) {
                for (auto const& plan : {whole(), fixed(1), fixed(4)}) {
                    auto const in = d.text.substr(0, k);
                    source_log log;
                    record_stream rs(chunked(in, plan, log, eio, with_bytes));
                    auto const o = drain(rs);
                    INFO("error after byte " << k);
                    REQUIRE(same_prefix(base, o));
                    for (auto const& u : o.units)
                        REQUIRE(u.end.offset <= k);
                    // an error is never turned into the end of input, and no
                    // call follows it
                    REQUIRE(o.end.why != stop_reason::eof);
                    REQUIRE(o.end.ec == eio);
                    REQUIRE_FALSE(log.after_end);
                    REQUIRE(o.end.seen.source_offset == k);
                    REQUIRE_FALSE(o.end.seen.eof);
                }
            }
        }
    }
}

TEST_CASE("reader: cancellation at every poll publishes nothing after the poll",
          "[reader][faults]")
{
    auto docs = short_docs();
    docs.push_back({"elision", "*{c}" + std::string(9, ' ') + "\n\n*\n"});
    for (auto const& d : docs) {
        INFO(d.name);
        // the elision document runs in a window that forces whitespace to be
        // elided
        auto const window =
            d.name == "elision" ? std::size_t {6} : std::size_t {4096};
        for (auto const& plan : {whole(), fixed(3), fixed(1)}) {
            // dry run: how many polls happen before each unit and the end
            std::size_t polls = 0;
            std::vector<std::size_t> at_publication;
            stream_options o = with_window(window);
            o.cancel = [&] { return ++polls, false; };
            source_log log;
            record_stream rs(chunked(d.text, plan, log), o);
            for (;;) {
                auto s = rs.next();
                at_publication.push_back(polls);
                if (std::holds_alternative<stop>(s))
                    break;
            }
            auto const total = polls;
            auto const base = run(d.text, with_window(window), plan);
            REQUIRE(at_publication.size() == base.units.size() + 1);
            REQUIRE(base.end.why == stop_reason::eof);
            for (std::size_t p = 1; p <= total; ++p) {
                std::size_t n = 0;
                stream_options oc = with_window(window);
                oc.cancel = [&] { return ++n >= p; };
                source_log l2;
                record_stream r2(chunked(d.text, plan, l2), oc);
                auto const c = drain(r2);
                INFO("cancel at poll " << p << " of " << total);
                REQUIRE(c.end.why == stop_reason::canceled);
                REQUIRE(same_prefix(base, c));
                // unit i was decided at poll at_publication[i]: it is published
                // only if that poll was false
                std::size_t expected = 0;
                while (expected != base.units.size()
                       && at_publication[expected] < p)
                    ++expected;
                REQUIRE(c.units.size() == expected);
                REQUIRE(
                    c.end.resume
                    == (expected == 0 ? pt(0) : base.units[expected - 1].end));
                // sticky
                auto again = r2.next();
                REQUIRE(std::get<stop>(again).why == stop_reason::canceled);
            }
        }
    }
}

// ──────────────────────── R1, R2: identity is the consumer's
// ─────────────────────────
namespace
{
// A minimal consumer-side identity record, as spec/reader.md section "Resume"
// defines it.
struct import_state
{
    std::size_t origin = 0;  // O: start of the first invocation, never replaced
    std::size_t watermark =
        0;  // W: maximum seen.source_offset over every committed unit
    std::optional<std::size_t>
        eof_length;  // the source length at a committed seen.eof
    std::string prefix;  // stands for the digest of [O, W)

    void commit(std::string const& source, commit_point const& c)
    {
        if (c.seen.source_offset >= watermark) {
            watermark = c.seen.source_offset;
            prefix = source.substr(origin, watermark - origin);
        }
        if (c.seen.eof)
            eof_length = c.seen.source_offset;
    }
    [[nodiscard]] auto verify(std::string const& source) const -> bool
    {
        if (source.size() < watermark
            || source.substr(origin, watermark - origin) != prefix)
            return false;
        return !eof_length || source.size() == *eof_length;
    }
    // what a per-invocation check over [start, W) would see
    [[nodiscard]] auto verify_from(std::string const& source,
                                   std::size_t start) const -> bool
    {
        return source.size() >= watermark
            && source.substr(start, watermark - start)
            == prefix.substr(start - origin);
    }
};

auto commit_next(std::string const& source, position start, import_state& st)
    -> position
{
    source_log log;
    stream_options o;
    o.start = start;
    auto const tail = source.substr(start.offset);
    record_stream rs(chunked(tail, fixed(1), log), o);
    auto s = rs.next();
    REQUIRE(std::holds_alternative<unit>(s));
    auto const& u = std::get<unit>(s);
    commit_point const c {u.end, u.seen};
    st.commit(source, c);
    return c.end;
}
}  // namespace

TEST_CASE(
    "reader R1: the cumulative watermark from the origin sees a changed "
    "committed game",
    "[reader][resume]")
{
    auto const source = "1.e4 *\n*\n*"s;
    import_state st;
    auto at = commit_next(source, pt(0), st);
    CHECK(at == pt(6, 1, 7));
    at = commit_next(source, at, st);
    CHECK(at == pt(8, 2, 2));
    CHECK(st.verify(source));
    auto changed = source;
    changed.replace(2, 2, "d4");
    CHECK(st.verify_from(
        changed,
        6));  // a check over [start, W) of the last invocation accepts: wrong
    CHECK_FALSE(st.verify(changed));  // the check from the origin refuses
}

TEST_CASE("reader R2: an end-of-input fact is not a prefix fact",
          "[reader][resume]")
{
    auto const source = "*"s;
    source_log log;
    record_stream rs(chunked(source, whole(), log));
    auto s = rs.next();
    REQUIRE(std::holds_alternative<unit>(s));
    auto const& u = std::get<unit>(s);
    CHECK(u.seen.eof);
    import_state st;
    st.commit(source, {u.end, u.seen});
    CHECK(st.watermark == 1);
    auto const grown = "* {late}"s;
    CHECK(st.verify_from(grown, 0));  // the prefix is unchanged ...
    CHECK_FALSE(st.verify(grown));  // ... but the end of input moved
    // and the unit really is a different one now
    auto const o = run(grown);
    REQUIRE(o.units.size() == 1);
    CHECK(o.units[0].end.offset == 8);
}

TEST_CASE(
    "reader R3: a source edited between verification and parse is not "
    "an uninterrupted read of any version",
    "[reader][resume]")
{
    // The committed unit `*` ends at offset 1 with watermark 4: the reader
    // looked ahead over the whole of `** *`.
    auto live = "** *"s;
    position resume_at;
    {
        source_log log;
        record_stream rs(chunked(live, whole(), log));
        auto s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        CHECK(u.end == pt(1, 1, 2));
        CHECK(u.seen.source_offset == 4);
        resume_at = u.end;
    }
    import_state st;
    st.origin = 0;
    st.watermark = 4;
    st.prefix = live;
    // The consumer's verification of [0, 4) passes ...
    REQUIRE(st.verify(live));
    // ... then the bytes change in place, through the same length and handle,
    // before the reader reads its tail.
    live = "*{}*"s;
    stream_options o;
    o.start = resume_at;
    auto at = std::make_shared<std::size_t>(resume_at.offset);
    record_stream rs(
        [&live, at](std::span<char> out) -> read_result
        {
            auto const n = std::min(out.size(), live.size() - *at);
            std::copy_n(live.data() + *at, n, out.data());
            *at += n;
            return {n, {}};
        },
        o);
    auto const resumed = drain(rs);
    REQUIRE(resumed.units.size() == 2);
    CHECK(resumed.units[0].kind == unit_kind::stray);
    CHECK(resumed.units[0].bytes == "{}");
    CHECK(resumed.units[1].kind == unit_kind::game);
    CHECK(resumed.units[1].bytes == "*");
    // No uninterrupted read of the edited file has that unit sequence.
    auto const whole_edit = run(live);
    REQUIRE(whole_edit.units.size() == 2);
    CHECK(whole_edit.units[0].kind == unit_kind::game);
    CHECK(whole_edit.units[0].bytes == "*{}");
    CHECK(whole_edit.units[1].bytes == "*");
}

// ───────────────────────────── lifetime and encoding
// ─────────────────────────────
namespace
{
// A source that owns its bytes, so nothing but the stream's own window
// outlives a test's locals.
auto owned_source(std::string text) -> source_fn
{
    return [text = std::move(text),
            pos = std::size_t {0}](std::span<char> out) mutable -> read_result
    {
        auto const n = std::min(out.size(), text.size() - pos);
        std::copy_n(text.data() + pos, n, out.data());
        pos += n;
        return {n, {}};
    };
}
}  // namespace

TEST_CASE(
    "reader: move assignment ends the destination's borrowed views at the "
    "assignment, those of the source move with it",
    "[reader][lifetime]")
{
    // The destination's own views are never read after the assignment: the
    // contract only says they are invalid, not how or when they are freed.
    SECTION(
        "the destination continues with the source's input; copies taken "
        "before the assignment are the consumer's")
    {
        record_stream dest(owned_source("1. e4 * *"));
        auto s = dest.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const copy = std::string {std::get<unit>(s).bytes};
        CHECK(copy == "1. e4 *");
        dest = record_stream(owned_source("* *"));
        // `s` is not touched from here on; only the copy is.
        CHECK(copy == "1. e4 *");
        auto const next = dest.next();
        REQUIRE(std::holds_alternative<unit>(next));
        CHECK(std::get<unit>(next).begin == pt(0));
        CHECK(std::get<unit>(next).bytes == "*");
    }
    SECTION(
        "a destination stopped before the assignment is live again after it")
    {
        record_stream dest(owned_source("1. e4 )"));
        auto s = dest.next();
        REQUIRE(std::holds_alternative<stop>(s));
        auto const& st = std::get<stop>(s);
        REQUIRE(st.why == stop_reason::malformed);
        auto const copy = std::string {st.fragment};
        CHECK(copy == "1. e4 ");
        // a later `next()` repeats the stop and does not end the fragment
        auto const again = dest.next();
        CHECK(std::get<stop>(again).fragment.data() == st.fragment.data());
        CHECK(std::string {st.fragment} == copy);
        dest = record_stream(owned_source("*"));  // `st` is not touched again
        CHECK(std::holds_alternative<unit>(dest.next()));
    }
    SECTION("views of the moved-from stream stay valid in the destination")
    {
        record_stream src(owned_source("1. e4 * *"));
        auto s = src.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        auto const copy = std::string {u.bytes};
        auto const events =
            std::vector<event> {u.events.begin(), u.events.end()};
        record_stream dest(owned_source("%"));
        dest = std::move(src);
        CHECK(std::string {u.bytes} == copy);
        CHECK(std::ranges::equal(u.events,
                                 events,
                                 [](event const& a, event const& b)
                                 {
                                     return a.begin == b.begin && a.end == b.end
                                         && a.value == b.value
                                         && a.kind == b.kind;
                                 }));
        auto const next = dest.next();  // continues the moved stream
        REQUIRE(std::holds_alternative<unit>(next));
        CHECK(std::get<unit>(next).begin == pt(8, 1, 9));
        CHECK(std::get<unit>(next).bytes == "*");
    }
    SECTION("move construction carries the views along")
    {
        record_stream src(owned_source("1. e4 * *"));
        auto s = src.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        auto const copy = std::string {u.bytes};
        record_stream dest(std::move(src));
        CHECK(std::string {u.bytes} == copy);
        CHECK(std::holds_alternative<unit>(dest.next()));
    }
}

TEST_CASE(
    "reader: a stop's error code depends on the call schedule, not "
    "only on the bytes",
    "[reader][faults]")
{
    auto const policies = {reparse_policy::amortized,
                           reparse_policy::immediate};
    SECTION("`)*` with the error in one call: the error is latched")
    {
        for (auto policy : policies) {
            stream_options o;
            o.reparse = policy;
            source_log log;
            record_stream rs(scripted({{")*", eio, {}}}, log), o);
            auto const r = drain(rs);
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::malformed);
            CHECK(r.end.site == stop_site::unit);
            CHECK(r.end.begin == pt(0));
            CHECK(r.end.at == pt(0));
            CHECK(r.end.fragment.empty());
            CHECK(r.end.resume == pt(0));
            CHECK(r.end.ec == eio);
            CHECK(r.end.seen.source_offset == 2);
            CHECK_FALSE(r.end.seen.eof);
        }
    }
    SECTION("`)` then the error on the second byte's call: never made")
    {
        for (auto policy : policies) {
            stream_options o;
            o.reparse = policy;
            source_log log;
            record_stream rs(scripted({{")", {}, {}}, {"*", eio, {}}}, log), o);
            auto const r = drain(rs);
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::malformed);
            CHECK(r.end.site == stop_site::unit);
            CHECK(r.end.begin == pt(0));
            CHECK(r.end.at == pt(0));
            CHECK(r.end.fragment.empty());
            CHECK(r.end.resume == pt(0));
            CHECK_FALSE(r.end.ec);
            CHECK(r.end.seen.source_offset == 1);
            CHECK_FALSE(r.end.seen.eof);
            CHECK(log.calls == 1);
        }
    }
}

TEST_CASE("reader: unit views are valid until the next call",
          "[reader][lifetime]")
{
    auto const in = "[A \"x\"] 1. e4 {c} *\n\n[B \"y\"] 1. d4 *\n"s;
    source_log log;
    record_stream rs(chunked(in, fixed(5), log), with_window(64));
    for (int i = 0; i != 2; ++i) {
        auto s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        auto const copy = std::string {u.bytes};
        auto const events =
            std::vector<event> {u.events.begin(), u.events.end()};
        // read the views again, after other reads of the same call
        CHECK(std::string {u.bytes} == copy);
        for (auto const& e : events)
            CHECK(copy.size() >= e.end);
        CHECK(u.bytes
              == in.substr(u.begin.offset, u.end.offset - u.begin.offset));
    }
    CHECK(std::get<stop>(rs.next()).why == stop_reason::eof);
}

TEST_CASE(
    "reader: a BOM counts only at offset zero; the standalone inline percent "
    "stops the stream",
    "[reader][encoding]")
{
    auto const bom = "\xEF\xBB\xBF"s;
    SECTION("interior BOM is data, hence malformed")
    {
        auto const in = "*\n" + bom + "*";
        auto const o = run(in);
        REQUIRE(o.units.size() == 1);
        CHECK(o.end.why == stop_reason::malformed);
        CHECK(begin_of(o.end) == 2);
        CHECK(o.end.at.offset == 2);
    }
    SECTION("a resumed stream treats a BOM at a later offset as data")
    {
        stream_options o;
        o.start = pt(5, 2, 1);
        auto const r = run(bom + "*", o);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::malformed);
        CHECK(begin_of(r.end) == 5);
    }
    SECTION(
        "Motif's inline-percent fixture: the game is framed, the stream then "
        "stops before the later games")
    {
        auto const in =
            "1. e4 * % inline\n1. d4 *\n\n[Event \"Mid\"]\n\n1. g3 *\n\n" + bom
            + "1. c4 *\n";
        auto const o = run(in);
        REQUIRE(o.units.size() == 1);
        CHECK(o.units[0].bytes == "1. e4 *");
        CHECK(o.end.why == stop_reason::malformed);
        CHECK(begin_of(o.end) == 8);
        CHECK(o.end.at.offset == 8);
        CHECK(o.end.at.column == 9);
        CHECK(o.end.fragment.empty());
        CHECK(o.end.resume.offset == 7);
    }
    SECTION(
        "a tag value in braces: brackets in comments never start a game "
        "(Motif's comment fixture)")
    {
        auto const in =
            "[Event \"C1\"]\n[White \"Alice\"]\n\n1. e4 {\n[Event \"Fake\"]\nstill comment\n} e5 1-0\n\n[Event \"C2\"]\n\n1. d4 d5 0-1\n"s;
        auto const o = run(in);
        REQUIRE(o.units.size() == 2);
        CHECK(o.units[0].bytes.ends_with("1-0"));
        CHECK(o.end.why == stop_reason::eof);
    }
}

// ───────────────── review regressions: adapter, exceptions, work, core ─────
namespace
{
struct cancel_boom : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

// A stream buffer that serves `data`, then throws from underflow.
class throwing_buf : public std::streambuf
{
  public:
    explicit throwing_buf(std::string d)
        : data_(std::move(d))
    {
        setg(data_.data(), data_.data(), data_.data() + data_.size());
    }

  protected:
    int_type underflow() override { throw std::runtime_error("buffer failed"); }

  private:
    std::string data_;
};

// Dry run: how many polls a complete run makes.
auto polls_of(std::string const& in, stream_options o, call_plan const& plan)
    -> std::size_t
{
    std::size_t polls = 0;
    o.cancel = [&] { return ++polls, false; };
    source_log log;
    record_stream rs(chunked(in, plan, log), std::move(o));
    (void)drain(rs);
    return polls;
}
}  // namespace

TEST_CASE("reader: the istream adapter reports the stream state, never throws",
          "[reader][faults][istream]")
{
    auto const io = std::make_error_code(std::errc::io_error);
    SECTION("failbit without eofbit is an error, not the end of input")
    {
        std::istringstream in {"*"};
        in.setstate(std::ios::failbit);
        record_stream rs(make_source(in));
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.ec == io);
        CHECK_FALSE(r.end.seen.eof);
    }
    SECTION("badbit is an error")
    {
        std::istringstream in {"*"};
        in.setstate(std::ios::badbit);
        record_stream rs(make_source(in));
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.ec == io);
    }
    SECTION("an exception mask does not turn a short final read into a throw")
    {
        for (auto const& text :
             {"*"s, "[A \"x\"] 1. e4 {c} *\n\n{late}\n[B \"y\"] 1. d4 d5 0-1"s})
        {
            auto const base = run(text);
            REQUIRE(base.end.why == stop_reason::eof);
            for (auto mask :
                 {std::ios::failbit,
                  std::ios::eofbit,
                  std::ios::failbit | std::ios::badbit,
                  std::ios::eofbit | std::ios::failbit | std::ios::badbit})
            {
                for (std::size_t rb : {1U, 5U, 4096U}) {
                    INFO("text " << text << " mask " << mask << " read_bytes "
                                 << rb);
                    std::istringstream in {text};
                    in.exceptions(mask);
                    stream_options o;
                    o.read_bytes = rb;
                    record_stream rs(make_source(in), o);
                    outcome got;
                    REQUIRE_NOTHROW(got = drain(rs));
                    CHECK(same_outcome(base, got));
                    CHECK(got.end.seen.eof);
                }
            }
        }
    }
    SECTION("a short read keeps its gcount, with or without exceptions")
    {
        for (bool throwing : {false, true}) {
            std::istringstream in {"abc"};
            if (throwing)
                in.exceptions(std::ios::failbit | std::ios::badbit);
            auto src = make_source(in);
            char buf[8];
            auto r = src(std::span<char> {buf, 8});
            CHECK(r.n == 3);
            CHECK_FALSE(r.ec);
            CHECK(std::string_view {buf, 3} == "abc");
            r = src(std::span<char> {buf, 8});
            CHECK(r.n == 0);
            CHECK_FALSE(r.ec);
        }
    }
    SECTION("a throwing stream buffer is an error with or without badbit mask")
    {
        for (bool rethrows : {false, true}) {
            throwing_buf buf {"ab"};
            std::istream in {&buf};
            if (rethrows)
                in.exceptions(std::ios::badbit);
            auto src = make_source(in);
            char out[8];
            read_result r;
            REQUIRE_NOTHROW(r = src(std::span<char> {out, 8}));
            CHECK(r.ec == io);
        }
        throwing_buf buf {"* "};
        std::istream in {&buf};
        in.exceptions(std::ios::badbit);
        record_stream rs(make_source(in));
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.ec == io);
    }
}

TEST_CASE("reader: an exception out of next() is terminal and rethrown",
          "[reader][faults]")
{
    SECTION("the review example: a retry after a throw at the unit poll")
    {
        // polls: gap loop, source call, gap loop (drops the first two bytes),
        // then the unit poll, where the callback throws once
        auto const in = " \n*"s;
        std::size_t polls = 0;
        stream_options o;
        o.cancel = [&]
        {
            if (++polls == 4)
                throw cancel_boom {"first"};
            return false;
        };
        source_log log;
        record_stream rs(chunked(in, whole(), log), o);
        CHECK_THROWS_AS(rs.next(), cancel_boom);
        auto const calls = log.calls;
        auto const seen_polls = polls;
        for (int i = 0; i != 3; ++i)
            CHECK_THROWS_AS(rs.next(), cancel_boom);
        CHECK(polls == seen_polls);
        CHECK(log.calls == calls);
    }
    SECTION("a throw at any poll: the stream never publishes after it")
    {
        struct row
        {
            std::string text;
            std::size_t window;
        };
        for (auto const& r : {row {" \n*"s, 4096},
                              row {"{c}\n  [A \"x\"] 1. e4 *\n\n*"s, 4096},
                              row {"*{c}" + std::string(9, ' ') + "\n\n*\n", 6},
                              row {"\xEF\xBB\xBF*\r\n*"s, 4096}})
        {
            for (auto const& plan : {whole(), fixed(1), fixed(3)}) {
                auto const base = run(r.text, with_window(r.window), plan);
                REQUIRE(base.end.why == stop_reason::eof);
                auto const total =
                    polls_of(r.text, with_window(r.window), plan);
                for (std::size_t p = 1; p <= total; ++p) {
                    INFO("text " << r.text << " throw at poll " << p << " of "
                                 << total);
                    std::size_t n = 0;
                    auto o = with_window(r.window);
                    o.cancel = [&]
                    {
                        if (++n == p)
                            throw cancel_boom {"x"};
                        return false;
                    };
                    source_log log;
                    record_stream rs(chunked(r.text, plan, log), o);
                    outcome got;
                    bool threw = false;
                    try {
                        for (;;) {
                            auto s = rs.next();
                            if (auto* u = std::get_if<unit>(&s))
                                got.units.push_back(copy_of(*u));
                            else
                                break;
                        }
                    } catch (cancel_boom const&) {
                        threw = true;
                    }
                    REQUIRE(threw);
                    REQUIRE(same_prefix(base, got));
                    auto const polls = n;
                    auto const calls = log.calls;
                    CHECK_THROWS_AS(rs.next(), cancel_boom);
                    CHECK_THROWS_AS(rs.next(), cancel_boom);
                    CHECK(n == polls);
                    CHECK(log.calls == calls);
                }
            }
        }
    }
}

TEST_CASE("reader: short reads cost linear parse work and bounded latency",
          "[reader][work]")
{
    std::string body;
    for (int i = 0; i != 6000; ++i)
        body += "ab\n";  // 18,000 bytes of short lines, far below the window
    auto const game = "[Event \"E\"]\n\n1. e4 {" + body + "} *";
    auto const in = game + "\n[B \"y\"]*"s;
    std::size_t polls = 0;
    stream_options o;
    o.cancel = [&] { return ++polls, false; };
    source_log log;
    record_stream rs(chunked(in, fixed(1), log), o);
    auto first = rs.next();
    REQUIRE(std::holds_alternative<unit>(first));
    auto const& u = std::get<unit>(first);
    CHECK(u.kind == unit_kind::game);
    CHECK(u.bytes == game);
    // The deciding byte is the `[` that follows the game and its line feed.
    auto const decisive = game.size() + 2;
    CHECK(u.seen.source_offset >= decisive);
    // A decision may wait for at most the bytes that pay for the next parse:
    // ceil((resident - credit) / 7), so at most a seventh of the resident
    // bytes.
    CHECK(u.seen.source_offset <= decisive + (decisive + 6) / 7);
    auto const first_polls = polls;
    auto const first_calls = log.calls;
    auto const rest = drain(rs);
    CHECK(rest.units.size() == 1);
    CHECK(rest.end.why == stop_reason::eof);
    // A poll precedes every source call and every parse attempt; the one-byte
    // source made one call per byte, so the remainder is the parse attempts.
    // Re-running the grammar per byte would make about one per byte.
    CHECK(first_polls - first_calls < decisive / 32);
}

TEST_CASE("reader: small units are decided by the byte that decides them",
          "[reader][work]")
{
    struct row
    {
        std::string text;
        std::size_t decisive;  // bytes the first unit's decision rests on
    };
    for (auto const& r : {row {"*\n*"s, 3},
                          row {"1. e4 *\n\n\n[B \"y\"]*"s, 11},
                          row {"{a}\n  ; b\n\n1-0"s, 12}})
    {
        INFO(r.text);
        source_log log;
        record_stream rs(chunked(r.text, fixed(1), log));
        auto s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        CHECK(std::get<unit>(s).seen.source_offset == r.decisive);
        CHECK(log.bytes == r.decisive);
    }
}

TEST_CASE("reader: a core that rested on the window end is not accepted yet",
          "[reader][faults]")
{
    SECTION("1-0 with an error: a following x would make 1-0x one symbol")
    {
        source_log log;
        record_stream rs(scripted({{"1-0", eio, {}}}, log));
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.site == stop_site::unit);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 0);
        CHECK(r.end.ec == eio);
        CHECK(r.end.fragment.empty());
        CHECK(r.end.seen.source_offset == 3);
    }
    SECTION("1-0x with an error: the rejection is decided")
    {
        source_log log;
        record_stream rs(scripted({{"1-0x", eio, {}}}, log));
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::malformed);
        CHECK(r.end.site == stop_site::unit);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 0);
        CHECK(r.end.ec == eio);
    }
    SECTION("an unterminated ; line has no accepted core")
    {
        source_log log;
        record_stream rs(scripted({{"; no end of line", eio, {}}}, log));
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.site == stop_site::unit);
        CHECK(begin_of(r.end) == 0);
        CHECK(r.end.at.offset == 0);
        CHECK(r.end.ec == eio);
    }
    SECTION("a core followed by a byte that ends it is accepted")
    {
        for (auto const* text : {"1-0 ", "; line\n", "{c}", "*"}) {
            INFO(text);
            source_log log;
            record_stream rs(scripted({{text, eio, {}}}, log));
            auto const r = drain(rs);
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::source_error);
            CHECK(r.end.site == stop_site::attachment);
            CHECK(begin_of(r.end) == 0);
            CHECK(r.end.ec == eio);
        }
        source_log log;
        record_stream rs(scripted({{"1-0 ", eio, {}}}, log));
        CHECK(drain(rs).end.at.offset == 3);
    }
    SECTION("a core that fills the window is a unit-site limit")
    {
        expect(
            "1-0 "s,
            with_window(3),
            {},
            stop_at(
                stop_reason::window_exceeded, stop_site::unit, 0, 3, 0, "1-0"));
        expect(
            "1-0 "s, with_window(4), {{game_kind, 0, 3}}, eof_at(4, 3, 1, 5));
        expect("; abc"s, with_window(5), {{stray_kind, 0, 5}}, eof_at(5, 5));
        expect("; abcd"s,
               with_window(5),
               {},
               stop_at(stop_reason::window_exceeded,
                       stop_site::unit,
                       0,
                       5,
                       0,
                       "; abc"));
    }
    SECTION("canceled before the parse of an empty tail: a gap stop")
    {
        for (auto const& in : {""s, "  \n"s, "\xEF\xBB\xBF"s, "\n\n\n\n"s}) {
            INFO("input " << in.size() << " bytes");
            auto const total = polls_of(in, {}, whole());
            for (std::size_t p = 1; p <= total; ++p) {
                INFO("cancel at poll " << p << " of " << total);
                std::size_t n = 0;
                stream_options o;
                o.cancel = [&] { return ++n >= p; };
                source_log log;
                record_stream rs(chunked(in, whole(), log), o);
                auto const r = drain(rs);
                CHECK(r.units.empty());
                CHECK(r.end.why == stop_reason::canceled);
                CHECK_FALSE(r.end.begin.has_value());
                CHECK(r.end.site
                      == (p == total ? stop_site::none : stop_site::gap));
                CHECK(r.end.at.offset <= in.size());
            }
        }
    }
}

TEST_CASE("reader: an elided separator never lets a limit outrank an error",
          "[reader][faults][window]")
{
    SECTION("the opener arrives with the error")
    {
        for (auto const* tail : {"{", "{x", ";", "; "}) {
            INFO(tail);
            source_log log;
            record_stream rs(scripted({{"*  ", {}, {}}, {tail, eio, {}}}, log),
                             with_window(3));
            auto const r = drain(rs);
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::source_error);
            CHECK(r.end.site == stop_site::attachment);
            CHECK(begin_of(r.end) == 0);
            CHECK(r.end.at == pt(1, 1, 2));
            CHECK(r.end.ec == eio);
            CHECK(r.end.seen.source_offset
                  == 3 + std::string_view {tail}.size());
            CHECK_FALSE(log.after_end);
        }
    }
    SECTION("the same without an error stays a limit at the opener")
    {
        for (auto const* tail : {"{", "{x", ";", "; "}) {
            INFO(tail);
            source_log log;
            record_stream rs(scripted({{"*  ", {}, {}}, {tail, {}, {}}}, log),
                             with_window(3));
            auto const r = drain(rs);
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::window_exceeded);
            CHECK(r.end.site == stop_site::attachment);
            CHECK(begin_of(r.end) == 0);
            CHECK(r.end.at == pt(3, 1, 4));
            CHECK(r.end.fragment == "*");
            CHECK_FALSE(r.end.ec);
        }
    }
    SECTION("an error with the spaces themselves is an error as before")
    {
        source_log log;
        record_stream rs(scripted({{"*  ", eio, {}}}, log), with_window(3));
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.ec == eio);
    }
}

TEST_CASE("reader: a move number is limited by its value, not its spelling",
          "[reader][syntax]")
{
    SECTION("leading zeros are spelling, not value")
    {
        auto const o = run("0000000001.e4 *"s);
        REQUIRE(o.units.size() == 1);
        CHECK(same_events(o.units[0].events,
                          {ev(token::num, 0, 11, 1),
                           ev(token::san, 11, 13),
                           ev(token::res, 14, 15, 3)}));
    }
    SECTION("every spelling of a value up to 2^31-1 is a move number")
    {
        struct row
        {
            std::string spelling;
            std::uint32_t value;
        };
        for (auto const& r :
             {row {"2147483647", 2147483647U},
              row {"02147483647", 2147483647U},
              row {std::string(30, '0') + "2147483647", 2147483647U},
              row {"2000000000", 2000000000U},
              row {"1999999999", 1999999999U},
              row {"2147483646", 2147483646U},
              row {"1000000000", 1000000000U},
              row {"1234567890", 1234567890U},
              row {"123456789", 123456789U},
              row {"0000000000", 0U},
              row {std::string(40, '0') + "1", 1U},
              row {"0", 0U}})
        {
            INFO(r.spelling);
            auto const in = r.spelling + ". e4 *";
            expect(
                in, {{game_kind, 0, in.size()}}, eof_at(in.size(), in.size()));
            auto const o = run(in);
            REQUIRE(o.units.size() == 1);
            REQUIRE(o.units[0].events.size() == 3);
            CHECK(o.units[0].events[0].kind == token::num);
            CHECK(o.units[0].events[0].value == r.value);
        }
    }
    SECTION("a value above 2^31-1 is one rejected symbol")
    {
        for (auto const* bad : {"2147483648",
                                "2147483650",
                                "2200000000",
                                "3000000000",
                                "4294967296",
                                "9999999999",
                                "10000000000",
                                "21474836470",
                                "00000000002147483648",
                                "2147483647x",
                                "2147483647-"})
        {
            INFO(bad);
            auto const in = std::string {bad} + " e4 *";
            expect(in, {}, bad_at(0, 0, 0, ""));
            expect(in + "\n"s, with_window(64), {}, bad_at(0, 0, 0, ""));
        }
    }
}

TEST_CASE("reader: nested variations have exact spans and balanced events",
          "[reader][syntax]")
{
    auto const in = "e4 (d4 (c4) e5) (b4) *"s;
    auto const o = run(in);
    REQUIRE(o.units.size() == 1);
    CHECK(same_events(o.units[0].events,
                      {ev(token::san, 0, 2),
                       ev(token::open, 3, 4),
                       ev(token::san, 4, 6),
                       ev(token::open, 7, 8),
                       ev(token::san, 8, 10),
                       ev(token::close, 10, 11),
                       ev(token::san, 12, 14),
                       ev(token::close, 14, 15),
                       ev(token::open, 16, 17),
                       ev(token::san, 17, 19),
                       ev(token::close, 19, 20),
                       ev(token::res, 21, 22, 3)}));
    for (auto const& [name, plan] : chunkings()) {
        INFO(name);
        CHECK(same_outcome(o, run(in, {}, plan)));
    }
    // a limit stop leaves the same events for the levels that fit
    auto opt = stream_options {};
    opt.max_nesting = 1;
    auto const cut = run(in, opt);
    CHECK(cut.end.why == stop_reason::nesting_exceeded);
    CHECK(cut.end.at.offset == 7);
    CHECK(cut.end.fragment == "e4 (d4 ");
}

TEST_CASE("reader: in-tag trivia keeps the documented event order",
          "[reader][syntax]")
{
    auto const in = "[A {c} \"v\"] ; s\n*"s;
    auto const o = run(in);
    REQUIRE(o.units.size() == 1);
    CHECK(same_events(o.units[0].events,
                      {ev(token::cmt, 3, 6),
                       ev(token::tag, 0, 11),
                       ev(token::key, 1, 2),
                       ev(token::val, 7, 10),  // quotes included
                       ev(token::semi, 12, 15),
                       ev(token::res, 16, 17, 3)}));
}

// ───────────── review follow-up: empty views, pacing, istream, bounds
// ─────────
TEST_CASE("reader: the buffer source of an empty view is the end of input",
          "[reader][source]")
{
    // A default-constructed view holds a null pointer; copying zero bytes from
    // it is still undefined behavior (it trips UBSan's nonnull check).
    char buf[4];
    for (auto const view : {std::string_view {}, std::string_view {"abc", 0}}) {
        auto src = make_source(view);
        for (int i = 0; i != 2; ++i) {
            auto const r = src(std::span<char> {buf, 4});
            CHECK(r.n == 0);
            CHECK_FALSE(r.ec);
        }
        record_stream rs(make_source(view));
        auto const o = drain(rs);
        CHECK(o.units.empty());
        CHECK(o.end.why == stop_reason::eof);
        CHECK(o.end.seen.eof);
        CHECK(o.end.seen.source_offset == 0);
    }
    // an exhausted non-empty view too
    auto src = make_source(std::string_view {"ab"});
    CHECK(src(std::span<char> {buf, 4}).n == 2);
    CHECK(src(std::span<char> {buf, 4}).n == 0);
}

namespace
{
// A source that answers its first call with `first` bytes and every later one
// with a single byte, and records for each call what was asked, how many bytes
// were resident (nothing is released inside one unit) and how many polls of the
// cancel callback had run.  A parse attempt polls too, so two calls one poll
// apart have no attempt between them: the second only gathers bytes.
struct paced
{
    paced(std::string d, std::size_t f)
        : data(std::move(d))
        , first(f)
    {
    }
    std::string data;
    std::size_t first;
    std::size_t pos = 0;
    std::size_t polls = 0;
    struct call
    {
        std::size_t polls;
        std::size_t asked;
        std::size_t resident;
    };
    std::vector<call> calls;

    auto source() -> source_fn
    {
        return [this](std::span<char> out) -> read_result
        {
            calls.push_back({polls, out.size(), pos});
            auto const n = std::min({calls.size() == 1 ? first : 1U,
                                     out.size(),
                                     data.size() - pos});
            std::copy_n(data.data() + pos, n, out.data());
            pos += n;
            return {n, {}};
        };
    }
    auto options() -> stream_options
    {
        stream_options o;
        o.read_bytes = 4096;
        o.cancel = [this] { return ++polls, false; };
        return o;
    }
    auto gathers() const -> std::vector<std::size_t>
    {
        std::vector<std::size_t> g;
        for (std::size_t k = 1; k < calls.size(); ++k)
            if (calls[k].polls == calls[k - 1].polls + 1)
                g.push_back(k);
        return g;
    }
};

// 5000 bytes of comment inside a game, then the game's end and a second game.
auto const paced_game =
    "[Event \"E\"]\n\n1. e4 {" + std::string(5000, 'a') + "} *"s;
auto const paced_text = paced_game + "\n[B \"y\"]*"s;

auto gather_options() -> stream_options
{
    stream_options o;
    o.read_bytes = 4096;
    return o;
}
}  // namespace

TEST_CASE(
    "reader: a byte that decides a unit is parsed before the source is called "
    "again",
    "[reader][work]")
{
    // The review's schedule: a complete 4096-byte game ending in a brace
    // comment, then one `*` that decides it.  A producer that waits for the
    // first unit before it sends more would block on a third call.
    auto const head = "1. e4 * {"s;
    auto const game = head + std::string(4096 - head.size() - 1, 'x') + "}";
    REQUIRE(game.size() == 4096);
    for (auto policy : {reparse_policy::amortized, reparse_policy::immediate}) {
        INFO("policy " << static_cast<int>(policy));
        bool third_call = false;
        source_log log;
        stream_options o;
        o.read_bytes = 4096;
        o.reparse = policy;
        record_stream rs(scripted({{game, {}, {}},
                                   {"*", {}, {}},
                                   {"", {}, [&] { third_call = true; }}},
                                  log),
                         o);
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        CHECK(u.bytes == game);
        CHECK(u.seen.source_offset == 4097);
        CHECK(log.calls == 2);
        CHECK_FALSE(third_call);
    }
}

TEST_CASE(
    "reader: a gathering call asks only for the bytes that pay for the "
    "next parse",
    "[reader][work]")
{
    SECTION("amortized: bounded request, bounded read-ahead")
    {
        paced p {paced_text, 4000};
        record_stream rs(p.source(), p.options());
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        CHECK(u.bytes == paced_game);
        auto const g = p.gathers();
        REQUIRE_FALSE(g.empty());
        for (auto k : g) {
            INFO("gathering call " << k);
            // each byte earns 8 and adds one to the cost of the attempt, so no
            // more than ceil(resident / 7) bytes can be needed
            CHECK(p.calls[k].asked <= (p.calls[k].resident + 6) / 7);
        }
        auto const decisive = paced_game.size() + 2;
        CHECK(u.seen.source_offset >= decisive);
        CHECK(u.seen.source_offset <= decisive + (decisive + 6) / 7);
    }
    SECTION("immediate: no call while the resident bytes could decide")
    {
        paced p {paced_text, 4000};
        auto o = p.options();
        o.reparse = reparse_policy::immediate;
        record_stream rs(p.source(), o);
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        CHECK(u.bytes == paced_game);
        CHECK(p.gathers().empty());
        CHECK(u.seen.source_offset == paced_game.size() + 2);  // `\n[`
    }
}

TEST_CASE(
    "reader: behind an elided separator only the bytes after it are "
    "charged",
    "[reader][work][window]")
{
    // A 4096-byte game, 4200 spaces (the 8192-byte window fills with them and
    // the separator is elided), then `[` which decides it.  The probe behind
    // the separator reads at most the 105 bytes after it; charging the
    // 4096-byte core made it wait for about 580 more.
    auto const core = "1. e4 {" + std::string(4096 - 7 - 3, 'c') + "} *"s;
    REQUIRE(core.size() == 4096);
    auto const in = core + std::string(4200, ' ') + "[B \"y\"]"
        + std::string(1000, ' ') + "*";
    source_log log;
    record_stream rs(chunked(in, fixed(1), log), with_window(8192));
    auto const s = rs.next();
    REQUIRE(std::holds_alternative<unit>(s));
    auto const& u = std::get<unit>(s);
    CHECK(u.bytes == core);
    CHECK(u.end.offset == 4096);
    auto const decisive = core.size() + 4200 + 1;
    CHECK(u.seen.source_offset >= decisive);
    CHECK(u.seen.source_offset <= decisive + 15);  // ceil(105 / 7)
}

TEST_CASE("reader: EOF, error, cancel and limits end the gathering",
          "[reader][work][faults]")
{
    // First call 4000 bytes, then one per call: the credit runs out and the
    // reader gathers.  The outcome must be the one of an unchunked run.
    auto const text = paced_text;
    SECTION("the end of input mid-gathering still gives the final parse")
    {
        auto const base = run(text);
        REQUIRE(base.end.why == stop_reason::eof);
        source_log log;
        record_stream rs(
            chunked(
                text,
                [](std::size_t k, std::size_t asked)
                { return k == 0 ? 4000 : std::min<std::size_t>(asked, 1); },
                log),
            gather_options());
        auto const got = drain(rs);
        CHECK(same_outcome(base, got));
        CHECK(got.end.seen.eof);
        CHECK_FALSE(log.after_end);
    }
    SECTION(
        "an error mid-gathering: a decided unit stands, the rest is an error")
    {
        source_log wl;
        auto const o = gather_options();
        record_stream whole_rs(chunked(text, whole(), wl, eio), o);
        auto const base = drain(whole_rs);
        REQUIRE(base.units.size() == 1);
        REQUIRE(base.end.why == stop_reason::source_error);
        source_log log;
        record_stream rs(
            chunked(
                text,
                [](std::size_t k, std::size_t asked)
                { return k == 0 ? 4000 : std::min<std::size_t>(asked, 1); },
                log,
                eio),
            o);
        auto const got = drain(rs);
        CHECK(same_outcome(base, got));
        CHECK(got.end.ec == eio);
        CHECK_FALSE(log.after_end);
    }
    SECTION("an error with the last byte of an undecided unit is an error")
    {
        auto const game = paced_game;  // ends at its result, no byte decides it
        source_log log;
        auto const o = gather_options();
        record_stream rs(
            chunked(
                game,
                [](std::size_t k, std::size_t asked)
                { return k == 0 ? 4000 : std::min<std::size_t>(asked, 1); },
                log,
                eio),
            o);
        auto const got = drain(rs);
        CHECK(got.units.empty());
        CHECK(got.end.why == stop_reason::source_error);
        CHECK(got.end.site == stop_site::attachment);
        CHECK(got.end.ec == eio);
        CHECK(got.end.seen.source_offset == game.size());
    }
    SECTION("cancel before a gathering call stops it: no call is made")
    {
        paced dry {text, 4000};
        {
            record_stream rs(dry.source(), dry.options());
            (void)rs.next();
        }
        auto const g = dry.gathers();
        REQUIRE_FALSE(g.empty());
        for (auto k : {g.front(), g.back()}) {
            INFO("gathering call " << k);
            paced p {text, 4000};
            auto o = p.options();
            auto const poll = dry.calls[k].polls;  // the poll before call k
            o.cancel = [&] { return ++p.polls >= poll; };
            record_stream rs(p.source(), o);
            auto const s = rs.next();
            REQUIRE(std::holds_alternative<stop>(s));
            auto const& st = std::get<stop>(s);
            CHECK(st.why == stop_reason::canceled);
            CHECK(st.site == stop_site::unit);
            CHECK(p.calls.size() == k);
            auto const calls = p.calls.size();
            CHECK(std::holds_alternative<stop>(rs.next()));  // sticky
            CHECK(p.calls.size() == calls);
        }
    }
    SECTION("a full window beats the wait for more bytes")
    {
        for (std::size_t w : {4200U, 4500U, 5000U}) {
            INFO("window " << w);
            auto const base = run(text, with_window(w));
            REQUIRE(base.end.why == stop_reason::window_exceeded);
            paced p {text, 4000};
            auto o = p.options();
            o.window_bytes = w;
            record_stream rs(p.source(), o);
            auto const got = drain(rs);
            CHECK(same_outcome(base, got));
        }
    }
}

TEST_CASE(
    "reader: both pacing policies give the same units, whatever the reads",
    "[reader][chunks][work]")
{
    for (auto const& d : corpus()) {
        INFO(d.name);
        auto const base = run(d.text);
        REQUIRE(base.end.why == stop_reason::eof);
        for (auto const& [name, plan] : chunkings()) {
            INFO(name);
            stream_options o;
            o.reparse = reparse_policy::immediate;
            CHECK(same_outcome(base, run(d.text, o, plan)));
        }
    }
}

TEST_CASE("reader: the istream adapter reports what gcount() reports",
          "[reader][faults][istream]")
{
    auto const io = std::make_error_code(std::errc::io_error);
    SECTION(
        "bytes copied during a call that throws are not reported unless "
        "gcount() has them")
    {
        throwing_buf buf {"**"};
        std::istream in {&buf};
        auto src = make_source(in);
        char out[8] = {};
        auto const r = src(std::span<char> {out, 8});
        CHECK(r.ec == io);
        // whatever the library counted, the adapter reports exactly that, and
        // the bytes are the stream's own
        CHECK(r.n == static_cast<std::size_t>(in.gcount()));
        CHECK(std::string_view {out, r.n}
              == std::string_view {"**"}.substr(0, r.n));
    }
    SECTION("bytes of earlier calls are kept when a later call throws")
    {
        for (bool mask : {false, true}) {
            throwing_buf buf {"**"};
            std::istream in {&buf};
            if (mask)
                in.exceptions(std::ios::badbit);
            stream_options o;
            o.read_bytes = 2;  // the first call is served by the get area alone
            record_stream rs(make_source(in), o);
            auto const r = drain(rs);
            REQUIRE(r.units.size() == 1);
            CHECK(r.units[0].bytes == "*");
            CHECK(r.units[0].end.offset == 1);
            CHECK(r.end.why == stop_reason::source_error);
            CHECK(r.end.ec == io);
            CHECK(r.end.seen.source_offset == 2);
        }
    }
}

TEST_CASE("reader: positions never wrap; window sizes are clamped",
          "[reader][bounds]")
{
    constexpr auto top = std::numeric_limits<std::size_t>::max();
    auto const too_large = std::make_error_code(std::errc::value_too_large);
    SECTION("a stream that starts at the last offset can read no byte")
    {
        stream_options o;
        o.start = {top, 1, 1};
        source_log log;
        auto const in = "*"s;
        record_stream rs(chunked(in, whole(), log), o);
        auto const r = drain(rs);
        CHECK(r.units.empty());
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.ec == too_large);
        CHECK(r.end.seen.source_offset == top);  // not wrapped to 0
        CHECK(r.end.resume.offset == top);
        CHECK_FALSE(log.after_end);
    }
    SECTION("the end of input there is still the end of input")
    {
        stream_options o;
        o.start = {top, 1, 1};
        auto const r = run(""s, o);
        CHECK(r.end.why == stop_reason::eof);
        CHECK(r.end.at.offset == top);
    }
    SECTION("what fits is kept: an exact fit succeeds, one byte more fails")
    {
        stream_options o;
        o.start = {top - 3, 1, 1};
        auto const fit = run("*  "s, o);
        REQUIRE(fit.units.size() == 1);
        CHECK(fit.units[0].end.offset == top - 2);
        CHECK(fit.end.why == stop_reason::eof);
        CHECK(fit.end.at.offset == top);
        // the fourth byte does not fit: nothing decides the first `*`
        auto const over = run("*   "s, o);
        CHECK(over.units.empty());
        CHECK(over.end.why == stop_reason::source_error);
        CHECK(over.end.ec == too_large);
        CHECK(over.end.seen.source_offset == top);
        // a byte that fits and decides a unit still decides it
        o.start = {top - 2, 1, 1};
        auto const kept = run("***"s, o);
        REQUIRE(kept.units.size() == 1);
        CHECK(kept.units[0].end.offset == top - 1);
        CHECK(kept.end.why == stop_reason::source_error);
        CHECK(kept.end.ec == too_large);
        CHECK(kept.end.seen.source_offset == top);
    }
    SECTION("a source's own error outranks the overflow")
    {
        stream_options o;
        o.start = {top - 1, 1, 1};
        source_log log;
        record_stream rs(scripted({{"**", eio, {}}}, log), o);
        auto const r = drain(rs);
        CHECK(r.end.why == stop_reason::source_error);
        CHECK(r.end.ec == eio);
        CHECK(r.end.seen.source_offset == top);
    }
    SECTION("lines and columns are bounded like offsets")
    {
        for (auto const start : {position {0, top, 1}, position {0, 1, top}}) {
            stream_options o;
            o.start = start;
            auto const r = run("*"s, o);
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::source_error);
            CHECK(r.end.ec == too_large);
        }
    }
    SECTION("an oversized window clamps to the ceiling and behaves as before")
    {
        static_assert(max_window_bytes <= 0xFFFFFFFFULL);
        for (std::size_t w : {top, top / 2, max_window_bytes + 1}) {
            INFO("window " << w);
            stream_options o;
            o.window_bytes = w;
            o.read_bytes = 4096;
            for (auto const& d : short_docs())
                CHECK(same_outcome(run(d.text), run(d.text, o, fixed(3))));
        }
    }
}

namespace
{
// A source that serves `data` at most `per_call` bytes per call, never more
// than is asked, and records every request.
struct recorded
{
    recorded(std::string d, std::size_t per)
        : data(std::move(d))
        , per_call(per)
    {
    }
    std::string data;
    std::size_t per_call;
    std::size_t pos = 0;
    std::vector<std::size_t> asked;

    auto source() -> source_fn
    {
        return [this](std::span<char> out) -> read_result
        {
            asked.push_back(out.size());
            auto const n = std::min({per_call, out.size(), data.size() - pos});
            std::copy_n(data.data() + pos, n, out.data());
            pos += n;
            return {n, {}};
        };
    }
};
}  // namespace

TEST_CASE(
    "reader: the first unit's parse credit is 4096 plus 8 per resident "
    "byte",
    "[reader][work]")
{
    // One-byte reads.  The first byte is resident when the unit search begins,
    // so its credit starts at 4096 + 8 and grows by 8 per later byte; the
    // attempt on k resident bytes spends k.  After the first 98 bytes
    // (`*{`, 95 x, `}`) the credit is 4104 + 8 * 97 - (1 + ... + 98) = 29.  The
    // 99th byte (`*`) decides the game and earns 8 more, 37, but 99 > 37: the
    // reader gathers before it parses, asking ceil((99 - 37) / 7) = 9 bytes,
    // then 8, ..., 1, since each byte earns 8 and adds one to the cost.  A
    // credit eight times larger (the first transition would come near 270
    // bytes) parsed at once.
    auto const game = "*{" + std::string(95, 'x') + "}";
    REQUIRE(game.size() == 98);
    auto const in = game + "*" + std::string(30, ' ');
    SECTION("amortized: the transition to gathering is at the 99th byte")
    {
        recorded r {in, 1};
        stream_options o;
        o.read_bytes = 1;
        record_stream rs(r.source(), o);
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        CHECK(u.bytes == game);
        CHECK(u.seen.source_offset == 99 + 9);
        REQUIRE(r.asked.size() == 108);
        // calls 100..108 are the gathering calls
        for (std::size_t k = 0; k != 9; ++k) {
            INFO("gathering call " << k);
            CHECK(r.asked[99 + k] == 9 - k);
        }
    }
    SECTION("immediate: the deciding byte is parsed before any further call")
    {
        recorded r {in, 1};
        stream_options o;
        o.read_bytes = 1;
        o.reparse = reparse_policy::immediate;
        record_stream rs(r.source(), o);
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        CHECK(u.bytes == game);
        CHECK(u.seen.source_offset == 99);
        CHECK(r.asked.size() == 99);
    }
}

TEST_CASE(
    "reader: seen.eof is an observation at publication, not a function "
    "of the bytes",
    "[reader][work]")
{
    // The same 99 bytes with no padding after the deciding `*`.  A single read
    // delivers them all and decides the first unit without asking again, so
    // the end of the input is not observed.  One-byte reads arrive at byte 99
    // with a credit of 37 against a cost of 99: `amortized` gathers before it
    // parses, the gathering call returns the end of the input, and the same
    // unit is published with `eof` set.  Bytes, positions and the watermark do
    // not differ.
    auto const game = "*{" + std::string(95, 'x') + "}";
    auto const in = game + "*";
    REQUIRE(in.size() == 99);
    // `bytes` is a view into the stream: keep a copy beyond its lifetime.
    struct snapshot
    {
        std::string bytes;
        position begin, end;
        evidence seen;
    };
    auto const take = [&](std::size_t per_call, reparse_policy policy)
    {
        recorded r {in, per_call};
        stream_options o;
        o.read_bytes = per_call;  // ask for what the source serves per call
        o.reparse = policy;
        record_stream rs(r.source(), o);
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        auto const& u = std::get<unit>(s);
        return snapshot {std::string {u.bytes}, u.begin, u.end, u.seen};
    };
    for (auto policy : {reparse_policy::amortized, reparse_policy::immediate}) {
        INFO("policy " << static_cast<int>(policy));
        auto const whole = take(in.size(), policy);
        auto const bytewise = take(1, policy);
        CHECK(whole.bytes == game);
        CHECK(bytewise.bytes == whole.bytes);
        CHECK(bytewise.begin == whole.begin);
        CHECK(bytewise.end == whole.end);
        CHECK(whole.seen.source_offset == 99);
        CHECK(bytewise.seen.source_offset == 99);
        CHECK_FALSE(whole.seen.eof);
        // only the gathering policy asks again before it parses
        CHECK(bytewise.seen.eof == (policy == reparse_policy::amortized));
    }
}

TEST_CASE(
    "reader: a cancel that follows the source's end of input is not "
    "chunk-independent",
    "[reader][work][cancel]")
{
    // The input of the previous case.  The source sets a flag when it returns
    // the end of the input, and `cancel` returns that flag.  A single read
    // decides and publishes the first unit before the end is asked for; the
    // bytewise `amortized` gathering observes the end first and polls true
    // before it publishes, so the unit never appears.  Chunk independence of
    // the logical units holds only for runs in which no poll returns true.
    auto const game = "*{" + std::string(95, 'x') + "}";
    auto const in = game + "*";
    REQUIRE(in.size() == 99);
    for (auto const per_call : {in.size(), std::size_t {1}}) {
        INFO("bytes per call " << per_call);
        auto ended = std::make_shared<bool>(false);
        auto pos = std::make_shared<std::size_t>(0);
        stream_options o;
        o.read_bytes = per_call;
        o.reparse = reparse_policy::amortized;
        o.cancel = [ended] { return *ended; };
        record_stream rs(
            [&in, per_call, ended, pos](std::span<char> out) -> read_result
            {
                auto const n =
                    std::min({per_call, out.size(), in.size() - *pos});
                std::copy_n(in.data() + *pos, n, out.data());
                *pos += n;
                if (n == 0)
                    *ended = true;
                return {n, {}};
            },
            o);
        auto const r = drain(rs);
        if (per_call == in.size()) {
            REQUIRE(r.units.size() >= 1);
            CHECK(r.units[0].bytes == game);
            CHECK(r.units[0].seen.source_offset == 99);
            CHECK_FALSE(r.units[0].seen.eof);
        } else {
            CHECK(r.units.empty());
            CHECK(r.end.why == stop_reason::canceled);
            CHECK(r.end.seen.source_offset == 99);
            CHECK(r.end.seen.eof);
        }
    }
}

TEST_CASE(
    "reader: neither policy bounds the size of the refill that decides "
    "a unit",
    "[reader][work]")
{
    // Catch2 identifies a section by its name and position, so the policy loop
    // goes inside each section: a loop outside would enter every section only
    // on its first iteration and skip the second policy.
    SECTION("one refill reads past the deciding byte")
    {
        // `**` decides the first game at its second byte; the single
        // 4096-byte refill returned all the stars.
        for (auto policy :
             {reparse_policy::amortized, reparse_policy::immediate})
        {
            INFO("policy " << static_cast<int>(policy));
            recorded r {std::string(5000, '*'), 4096};
            stream_options o;
            o.read_bytes = 4096;
            o.reparse = policy;
            record_stream rs(r.source(), o);
            auto const s = rs.next();
            REQUIRE(std::holds_alternative<unit>(s));
            auto const& u = std::get<unit>(s);
            CHECK(u.bytes == "*");
            CHECK(u.seen.source_offset
                  == 4096);  // 4094 beyond the deciding one
            CHECK(r.asked == std::vector<std::size_t> {4096});
        }
    }
    SECTION(
        "a source that returns what it has is never called again once "
        "the deciding byte is in")
    {
        // `* *` with read_bytes = 1 asks for 1, 1, then 2 bytes: the third
        // byte decides, and the third call asks for two.  A producer that
        // has published three bytes returns them and is not called again.
        for (auto policy :
             {reparse_policy::amortized, reparse_policy::immediate})
        {
            INFO("policy " << static_cast<int>(policy));
            recorded r {"* *", 2};
            stream_options o;
            o.read_bytes = 1;
            o.reparse = policy;
            record_stream rs(r.source(), o);
            auto const s = rs.next();
            REQUIRE(std::holds_alternative<unit>(s));
            auto const& u = std::get<unit>(s);
            CHECK(u.bytes == "*");
            CHECK(u.seen.source_offset == 3);
            CHECK(r.asked == std::vector<std::size_t> {1, 1, 2});
        }
    }
}

namespace
{
// A stream buffer that serves `data` and flags every attempt to read beyond it:
// a live pipe would block there until the producer writes more.
class waiting_buf : public std::streambuf
{
  public:
    explicit waiting_buf(std::string d)
        : data_(std::move(d))
    {
        setg(data_.data(), data_.data(), data_.data() + data_.size());
    }
    bool would_block = false;

  protected:
    int_type underflow() override
    {
        would_block = true;  // a live stream waits here
        return traits_type::eof();
    }

  private:
    std::string data_;
};
}  // namespace

TEST_CASE(
    "reader: the istream adapter waits for its whole request; a source "
    "that returns what it has does not",
    "[reader][work][istream]")
{
    // `* *` with read_bytes = 1 under `immediate`: the third byte decides the
    // first game and the third call asks for two bytes, one of which does not
    // exist yet.  `istream::read` waits for it; a callback that returns the
    // bytes available does not.  The policy cannot change that.
    stream_options o;
    o.read_bytes = 1;
    o.reparse = reparse_policy::immediate;
    SECTION("make_source(istream) reaches for the fourth byte")
    {
        waiting_buf buf {"* *"};
        std::istream in {&buf};
        record_stream rs(make_source(in), o);
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        CHECK(std::get<unit>(s).bytes == "*");
        CHECK(buf.would_block);
    }
    SECTION("a callback that returns the bytes available does not")
    {
        auto waited = false;
        std::string const live = "* *";
        std::size_t pos = 0;
        record_stream rs(
            [&](std::span<char> out) -> read_result
            {
                if (pos == live.size()) {
                    waited = true;  // the producer would wait here
                    return {0, {}};
                }
                auto const n = std::min(out.size(), live.size() - pos);
                std::copy_n(live.data() + pos, n, out.data());
                pos += n;
                return {n, {}};
            },
            o);
        auto const s = rs.next();
        REQUIRE(std::holds_alternative<unit>(s));
        CHECK(std::get<unit>(s).bytes == "*");
        CHECK(std::get<unit>(s).seen.source_offset == 3);
        CHECK_FALSE(waited);
    }
}

TEST_CASE(
    "reader: the watermark counts the bytes accepted, not the bytes a "
    "call returned past the representable limit",
    "[reader][bounds]")
{
    constexpr auto top = std::numeric_limits<std::size_t>::max();
    auto const too_large = std::make_error_code(std::errc::value_too_large);
    // Column top - 2 leaves room for two bytes; the callback returns three.
    stream_options o;
    o.start = {0, 1, top - 2};
    source_log log;
    record_stream rs(scripted({{"***", {}, {}}}, log), o);
    auto const s = rs.next();
    REQUIRE(std::holds_alternative<unit>(s));
    auto const& u = std::get<unit>(s);
    CHECK(u.bytes == "*");
    CHECK(log.bytes == 3);  // the callback delivered three
    CHECK(u.seen.source_offset == 2);  // two were accepted
    CHECK(u.end.offset == 1);  // the resume cursor is the unit end
    auto const t = rs.next();
    REQUIRE(std::holds_alternative<stop>(t));
    auto const& st = std::get<stop>(t);
    CHECK(st.why == stop_reason::source_error);
    CHECK(st.ec == too_large);
    CHECK(st.seen.source_offset == 2);
    CHECK(st.resume.offset == 1);
    CHECK(log.calls == 1);
}
