#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "pgnlib/pgnlib.hpp"

#include <catch2/catch_test_macros.hpp>

#include "pgnlib/import.hpp"

// Resolve the test data directory supplied by CMake.
static const std::filesystem::path test_data_dir {PGNLIB_TEST_DATA_DIR};

// Minimal valid game used as a baseline across multiple tests.
static constexpr std::string_view minimal_pgn = R"(
[Event "Test"]
[Site "?"]
[Date "2024.01.01"]
[Round "1"]
[White "Smith, John"]
[Black "Jones, Bob"]
[Result "1-0"]

1. e4 e5 2. Nf3 Nc6 3. Bb5 1-0
)";

TEST_CASE("parse minimal game", "[parser]")
{
    auto result = pgn::parse_string(minimal_pgn);
    REQUIRE(result.has_value());
    REQUIRE(result->size() == 1);

    auto const& game = result->front();
    CHECK(game.tags.size() == 7);
    CHECK(game.tags[0].key == "Event");
    CHECK(game.tags[0].value == "Test");
    CHECK(game.moves.size() == 5);
    CHECK(game.result == pgn::result::white);
}

TEST_CASE("move numbers are parsed", "[parser]")
{
    auto result = pgn::parse_string(minimal_pgn);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;
    CHECK(moves[0].number == 1);
    CHECK(moves[0].san == "e4");
    CHECK(moves[1].number == 0);  // black reply — no move number token
    CHECK(moves[1].san == "e5");
    CHECK(moves[2].number == 2);
    CHECK(moves[2].san == "Nf3");
}

TEST_CASE("result tokens", "[parser]")
{
    auto check = [](std::string_view suffix, pgn::result expected)
    {
        auto pgn = std::string(R"([Event "?"][Site "?"][Date "?"][Round "?"])"
                               R"([White "?"][Black "?"][Result ")");
        pgn += suffix;
        pgn += "\"]\n\n";
        pgn += suffix;
        pgn += "\n";
        return pgn::parse_string(pgn).transform(
            [expected](auto games)
            { return games.front().result == expected; });
    };

    CHECK(check("1-0", pgn::result::white).value_or(false));
    CHECK(check("0-1", pgn::result::black).value_or(false));
    CHECK(check("1/2-1/2", pgn::result::draw).value_or(false));
    CHECK(check("*", pgn::result::unknown).value_or(false));
}

TEST_CASE("comment is captured", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "1-0"]

1. e4 { White opens with pawn to e4. } e5 1-0
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;
    REQUIRE(moves.size() == 2);
    REQUIRE(moves[0].comment.has_value());
    CHECK(moves[0].comment.value().find("White opens") != std::string::npos);
    CHECK_FALSE(moves[1].comment.has_value());
}

TEST_CASE("NAGs are parsed", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "1-0"]

1. e4 $1 e5 $2 1-0
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;
    REQUIRE(moves[0].nags.size() == 1);
    CHECK(moves[0].nags[0].value == 1);
    REQUIRE(moves[1].nags.size() == 1);
    CHECK(moves[1].nags[0].value == 2);
}

TEST_CASE("variation is parsed", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "1-0"]

1. e4 e5 2. Nf3 (2. d4 exd4) Nc6 1-0
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;
    // Move 2 (Nf3) has one variation
    auto const& nf3 = moves[2];
    CHECK(nf3.san == "Nf3");
    REQUIRE(nf3.variations.size() == 1);
    auto const& var = nf3.variations[0];
    REQUIRE(var.moves.size() == 2);
    CHECK(var.moves[0].san == "d4");
    CHECK(var.moves[1].san == "exd4");
}

TEST_CASE("deeply nested variations (depth >= 10)", "[parser]")
{
    // Build a string with 10 levels of nesting.
    std::string pgn;
    pgn += R"([Event "?"][Site "?"][Date "?"][Round "?"])";
    pgn += R"([White "?"][Black "?"][Result "*"])";
    pgn += "\n\n1. e4 ";
    for (int i = 0; i < 10; ++i)
        pgn += "(1. d4 ";
    pgn += "e5 ";
    for (int i = 0; i < 10; ++i)
        pgn += ")";
    pgn += " *\n";

    auto result = pgn::parse_string(pgn);
    CHECK(result.has_value());
}

TEST_CASE("null move --", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "*"]

1. -- e5 *
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());
    CHECK(result->front().moves[0].san == "--");
}

TEST_CASE("percent-sign line comments are skipped", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "1-0"]

1. e4 e5
%clk 0:01:30
2. Nf3 Nc6 1-0
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());
    CHECK(result->front().moves.size() == 4);
}

TEST_CASE("multiple games in one string", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "Game 1"][Site "?"][Date "?"][Round "1"]
[White "A"][Black "B"][Result "1-0"]

1. e4 1-0

[Event "Game 2"][Site "?"][Date "?"][Round "2"]
[White "C"][Black "D"][Result "0-1"]

1. d4 0-1
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());
    REQUIRE(result->size() == 2);
    CHECK((*result)[0].result == pgn::result::white);
    CHECK((*result)[1].result == pgn::result::black);
    CHECK((*result)[0].tags[0].value == "Game 1");
    CHECK((*result)[1].tags[0].value == "Game 2");
}

TEST_CASE("UTF-8 player names in tags", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "Zürich"][Date "?"][Round "?"]
[White "Capablanca, José Raúl"][Black "Réti, Richard"][Result "1/2-1/2"]

1/2-1/2
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());
    CHECK(result->front().tags[1].value == "Zürich");
    CHECK(result->front().tags[4].value == "Capablanca, José Raúl");
    CHECK(result->front().tags[5].value == "Réti, Richard");
    CHECK(result->front().result == pgn::result::draw);
}

TEST_CASE("backslash-escaped quotes and backslashes in tag values", "[parser]")
{
    constexpr std::string_view pgn = R"(
[Event "He said \"hello\""][Site "C:\\Games\\PGN"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "*"]

*
)";

    auto result = pgn::parse_string(pgn);
    REQUIRE(result.has_value());
    CHECK(result->front().tags[0].value == "He said \"hello\"");
    CHECK(result->front().tags[1].value == "C:\\Games\\PGN");
}

TEST_CASE("file_not_found error on missing file", "[parser]")
{
    auto result = pgn::parse_file("/nonexistent/path/game.pgn");
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == pgn::parse_error::file_not_found);
}

// ─── Zukertort vs Steinitz, World Championship 1886, game 9
// ───────────────────
//
// 38-move game (76 half-moves) with comments, NAGs ($19), variations nested up
// to three levels deep, castling (O-O), multi-line comments, and empty
// comments.

static const auto zukertort_path =
    test_data_dir / "zukertort_steinitz_1886.pgn";

TEST_CASE("Zukertort vs Steinitz 1886 - metadata", "[parser][zukertort]")
{
    auto result = pgn::parse_file(zukertort_path);
    REQUIRE(result.has_value());
    REQUIRE(result->size() == 1);

    auto const& game = result->front();
    CHECK(game.result == pgn::result::black);
    CHECK(game.tags.size() == 9);
    CHECK(game.tags[0].key == "Event");
    CHECK(game.tags[0].value == "Wch1");
    CHECK(game.tags[4].key == "White");
    CHECK(game.tags[4].value == "Zukertort, Johannes");
    CHECK(game.tags[5].key == "Black");
    CHECK(game.tags[5].value == "Steinitz, Wilhelm");
    CHECK(game.tags[8].key == "Annotator");
    CHECK(game.tags[8].value == "JvR");
}

TEST_CASE("Zukertort vs Steinitz 1886 - move sequence", "[parser][zukertort]")
{
    auto result = pgn::parse_file(zukertort_path);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;
    REQUIRE(moves.size() == 76);  // 38 full moves = 76 half-moves

    CHECK(moves[0].number == 1);
    CHECK(moves[0].san == "d4");
    CHECK(moves[1].number == 0);  // black reply carries no move number token
    CHECK(moves[1].san == "d5");
    CHECK(moves[2].number == 2);
    CHECK(moves[2].san == "c4");

    CHECK(moves[14].san == "O-O");  // 8.O-O
    CHECK(moves[15].san == "O-O");  // 8...O-O

    CHECK(moves[20].san == "Bf4");
    CHECK(moves[21].san == "Nbd5");
    CHECK(moves[21].number == 11);  // parsed from "11..."

    CHECK(moves[32].number == 17);  // "17.\nBh4" split across a line break
    CHECK(moves[32].san == "Bh4");

    CHECK(moves[74].san == "Rxe4");
    CHECK(moves[75].san == "Qxe4");
}

TEST_CASE("Zukertort vs Steinitz 1886 - comments", "[parser][zukertort]")
{
    auto result = pgn::parse_file(zukertort_path);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;

    REQUIRE(moves[17].comment.has_value());
    CHECK(moves[17].comment->find("blockades") != std::string::npos);

    REQUIRE(moves[32].comment.has_value());
    CHECK(moves[32].comment->find("18.Nxd5") != std::string::npos);

    REQUIRE(moves[35].comment.has_value());
    CHECK(moves[35].comment->find("hanging pawns") != std::string::npos);

    REQUIRE(moves[40].comment.has_value());
    CHECK(*moves[40].comment == "?!");

    REQUIRE(moves[75].comment.has_value());
    CHECK(moves[75].comment->find("New Orleans") != std::string::npos);

    // Empty comment {} inside the 25...fxe5 variation
    auto const& fxe5_var = moves[49].variations[0].moves;
    auto const& qh7 = fxe5_var.back();
    CHECK(qh7.san == "Qh7");
    REQUIRE(qh7.comment.has_value());
    CHECK(qh7.comment->empty());
}

TEST_CASE("Zukertort vs Steinitz 1886 - variations", "[parser][zukertort]")
{
    auto result = pgn::parse_file(zukertort_path);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;

    // 11.Bf4 has one variation: ( 11.Re1 {keeps the initiative.} )
    REQUIRE(moves[20].variations.size() == 1);
    auto const& re1_var = moves[20].variations[0].moves;
    REQUIRE(re1_var.size() == 1);
    CHECK(re1_var[0].san == "Re1");
    CHECK(re1_var[0].number == 11);
    REQUIRE(re1_var[0].comment.has_value());
    CHECK(re1_var[0].comment->find("initiative") != std::string::npos);

    // 25...h6 has a variation that itself contains a nested variation
    REQUIRE(moves[49].variations.size() == 1);
    auto const& fxe5_var = moves[49].variations[0].moves;
    CHECK(fxe5_var[0].san == "fxe5");
    auto const* rd7 = [&]() -> pgn::move_node const*
    {
        for (auto const& mv : fxe5_var)
            if (mv.san == "Rd7")
                return &mv;
        return nullptr;
    }();
    REQUIRE(rd7 != nullptr);
    REQUIRE(rd7->variations.size() == 1);
    CHECK(rd7->variations[0].moves[0].san == "Rc7");

    // 34.Rxe6 has a variation: ( 34.Qxe6 Rc1+ $19 )
    REQUIRE(moves[66].variations.size() == 1);
    auto const& qxe6_var = moves[66].variations[0].moves;
    REQUIRE(qxe6_var.size() == 2);
    CHECK(qxe6_var[0].san == "Qxe6");
    CHECK(qxe6_var[1].san == "Rc1+");
}

TEST_CASE("Zukertort vs Steinitz 1886 - NAGs", "[parser][zukertort]")
{
    auto result = pgn::parse_file(zukertort_path);
    REQUIRE(result.has_value());

    auto const& moves = result->front().moves;

    // ( 34.Qxe6 Rc1+ $19 )
    auto const& qxe6_var = moves[66].variations[0].moves;
    REQUIRE(qxe6_var[1].nags.size() == 1);
    CHECK(qxe6_var[1].nags[0].value == 19);

    // ( 35.Nf1 Qc7 $19 {!} )
    REQUIRE(moves[68].variations.size() == 1);
    auto const& nf1_var = moves[68].variations[0].moves;
    REQUIRE(nf1_var[1].san == "Qc7");
    REQUIRE(nf1_var[1].nags.size() == 1);
    CHECK(nf1_var[1].nags[0].value == 19);

    // ( 31.Nd1 f4 32.Rh3 e5 {!} 33.d5 Bd7 $19 )
    REQUIRE(moves[60].variations.size() == 1);
    auto const& nd1_var = moves[60].variations[0].moves;
    CHECK(nd1_var.back().san == "Bd7");
    REQUIRE(nd1_var.back().nags.size() == 1);
    CHECK(nd1_var.back().nags[0].value == 19);
}

// ─── game_stream
// ──────────────────────────────────────────────────────────────

static constexpr std::string_view two_games_pgn = R"([Event "Game 1"]
[Site "?"][Date "?"][Round "1"]
[White "A"][Black "B"][Result "1-0"]

1. e4 1-0

[Event "Game 2"]
[Site "?"][Date "?"][Round "2"]
[White "C"][Black "D"][Result "0-1"]

1. d4 0-1
)";

TEST_CASE("game_stream handles CRLF line endings", "[stream]")
{
    // Replace every \n with \r\n to simulate a Windows-exported PGN file.
    std::string crlf;
    for (char c : two_games_pgn)
        (c == '\n' ? (crlf += '\r', crlf += '\n') : (crlf += c));

    std::vector<pgn::game> games;
    for (auto& eg : pgn::game_stream {std::string_view {crlf}}) {
        REQUIRE(eg.has_value());
        games.push_back(std::move(*eg));
    }
    REQUIRE(games.size() == 2);
    CHECK(games[0].tags[0].value == "Game 1");
    CHECK(games[1].tags[0].value == "Game 2");
}

TEST_CASE("game_stream yields games one at a time from string", "[stream]")
{
    std::vector<pgn::game> games;
    for (auto& eg : pgn::game_stream {two_games_pgn}) {
        REQUIRE(eg.has_value());
        games.push_back(std::move(*eg));
    }
    REQUIRE(games.size() == 2);
    CHECK(games[0].tags[0].value == "Game 1");
    CHECK(games[0].result == pgn::result::white);
    CHECK(games[1].tags[0].value == "Game 2");
    CHECK(games[1].result == pgn::result::black);
}

TEST_CASE("game_stream yields games from file", "[stream]")
{
    std::vector<pgn::game> games;
    for (auto& eg : pgn::game_stream {zukertort_path}) {
        REQUIRE(eg.has_value());
        games.push_back(std::move(*eg));
    }
    REQUIRE(games.size() == 1);
    CHECK(games[0].result == pgn::result::black);
    CHECK(games[0].moves.size() == 76);
}

TEST_CASE("game_stream reports file_not_found for missing file", "[stream]")
{
    std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
    for (auto& eg :
         pgn::game_stream {std::filesystem::path {"/nonexistent/game.pgn"}})
        items.push_back(eg);

    REQUIRE(items.size() == 1);
    REQUIRE_FALSE(items[0].has_value());
    CHECK(items[0].error() == pgn::parse_error::file_not_found);
}

// A PGN missing a result token — clearly malformed, grammar requires one.
static constexpr std::string_view three_games_bad_middle = R"([Event "Good 1"]
[Site "?"][Date "?"][Round "1"]
[White "A"][Black "B"][Result "1-0"]

1. e4 1-0

[Event "Bad — no result token"]
[Site "?"][Date "?"][Round "2"]
[White "C"][Black "D"][Result "1-0"]

1. e4 e5

[Event "Good 2"]
[Site "?"][Date "?"][Round "3"]
[White "E"][Black "F"][Result "0-1"]

1. d4 0-1
)";

TEST_CASE("game_stream skips malformed game and continues", "[stream]")
{
    std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
    for (auto& eg : pgn::game_stream {three_games_bad_middle})
        items.push_back(eg);

    REQUIRE(items.size() == 3);
    REQUIRE(items[0].has_value());
    CHECK(items[0]->tags[0].value == "Good 1");
    REQUIRE_FALSE(items[1].has_value());
    CHECK(items[1].error() == pgn::parse_error::syntax_error);
    REQUIRE(items[2].has_value());
    CHECK(items[2]->tags[0].value == "Good 2");
}

TEST_CASE("game_stream handles indented % comment between games", "[stream]")
{
    // Whitespace-indented % comment in the inter-game gap must not break
    // splitting.
    constexpr std::string_view pgn =
        "[Event \"G1\"]\n"
        "[Site \"?\"][Date \"?\"][Round \"1\"]\n"
        "[White \"A\"][Black \"B\"][Result \"1-0\"]\n"
        "\n"
        "1. e4 1-0\n"
        "\n"
        "    % exported by tool\n"
        "[Event \"G2\"]\n"
        "[Site \"?\"][Date \"?\"][Round \"2\"]\n"
        "[White \"C\"][Black \"D\"][Result \"0-1\"]\n"
        "\n"
        "1. d4 0-1\n";

    std::vector<pgn::game> games;
    for (auto& eg : pgn::game_stream {pgn}) {
        REQUIRE(eg.has_value());
        games.push_back(std::move(*eg));
    }
    REQUIRE(games.size() == 2);
    CHECK(games[0].tags[0].value == "G1");
    CHECK(games[1].tags[0].value == "G2");
}

TEST_CASE("parse_string rejects leading garbage", "[parser]")
{
    auto r = pgn::parse_string("garbage");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error() == pgn::parse_error::syntax_error);
}

TEST_CASE("parse_string diagnostics overload captures message on failure",
          "[parser]")
{
    std::string diag;
    auto r = pgn::parse_string("garbage", diag);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error() == pgn::parse_error::syntax_error);
    CHECK_FALSE(diag.empty());
    CHECK(diag.find("EOF") != std::string::npos);
}

TEST_CASE(
    "parse_string diagnostics overload leaves string untouched on success",
    "[parser]")
{
    std::string diag = "unchanged";
    auto r = pgn::parse_string(minimal_pgn, diag);
    REQUIRE(r.has_value());
    CHECK(diag == "unchanged");  // no diagnostics written for a clean parse
}

TEST_CASE("parse_string rejects trailing garbage", "[parser]")
{
    auto r = pgn::parse_string(std::string(minimal_pgn) + "\ngarbage\n");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error() == pgn::parse_error::syntax_error);
}

TEST_CASE("game_stream iterator byte_offset", "[stream]")
{
    pgn::game_stream stream {two_games_pgn};
    auto it = stream.begin();

    CHECK(it.byte_offset() == 0);  // first game starts at byte 0

    ++it;
    auto off2 = it.byte_offset();
    CHECK(off2 > 0);
    CHECK(off2 < two_games_pgn.size());
    CHECK(two_games_pgn[off2]
          == '[');  // offset lands on the opening tag bracket
}

// ─── 100K-game throughput (design.md: 100K games < 10 s) ─────────────────────

namespace
{

std::string generate_synthetic_pgn(int n)
{
    std::string out;
    out.reserve(static_cast<std::size_t>(n) * 130);
    for (int i = 1; i <= n; ++i) {
        out +=
            "[Event \"Synthetic\"]\n"
            "[Site \"?\"]\n"
            "[Date \"2024.01.01\"]\n"
            "[Round \"";
        out += std::to_string(i);
        out +=
            "\"]\n"
            "[White \"A\"]\n"
            "[Black \"B\"]\n"
            "[Result \"1-0\"]\n"
            "\n"
            "1. e4 e5 2. Nf3 Nc6 3. Bb5 1-0\n"
            "\n";
    }
    return out;
}

}  // namespace

// ─── import_stream
// ────────────────────────────────────────────────────────────

TEST_CASE("import_stream - tags as string_views", "[import]")
{
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {minimal_pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.tags.size() == 7);
    CHECK(game.tags[0].key == "Event");
    CHECK(game.tags[0].value == "Test");
    CHECK(game.tags[4].key == "White");
    CHECK(game.tags[4].value == "Smith, John");
    CHECK(game.tags[5].key == "Black");
    CHECK(game.tags[5].value == "Jones, Bob");
}

TEST_CASE("import_stream - moves as string_views", "[import]")
{
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {minimal_pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 5);
    CHECK(game.moves[0].number == 1);
    CHECK(game.moves[0].san == "e4");
    CHECK(game.moves[1].number == 0);  // black reply — no token
    CHECK(game.moves[1].san == "e5");
    CHECK(game.moves[2].number == 2);
    CHECK(game.moves[2].san == "Nf3");
    CHECK(game.result == pgn::result::white);
}

TEST_CASE("import_stream - skips comments", "[import]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "1-0"]

1. e4 { White opens with pawn to e4. } e5 1-0
)";
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 2);
    CHECK(game.moves[0].san == "e4");
    CHECK(game.moves[1].san == "e5");
}

TEST_CASE("import_stream ignores semicolon comments and their delimiters",
          "[import]")
{
    constexpr std::string_view source =
        "[Event \"one\"]\n\n1. e4; mainline {\"\n"
        "(1. d4; variation ) }\"\n d5) e5 1-0\n"
        "[Event \"two\"]\n\n1. c4 *\n";
    pgn::import_stream stream {source};
    auto it = stream.begin();
    REQUIRE(it != stream.end());
    REQUIRE(it->has_value());
    REQUIRE((*it)->moves.size() == 2);
    CHECK((*it)->moves[0].san == "e4");
    CHECK((*it)->moves[1].san == "e5");
    CHECK((*it)->result == pgn::result::white);
    ++it;
    REQUIRE(it != stream.end());
    REQUIRE(it->has_value());
    REQUIRE((*it)->moves.size() == 1);
    CHECK((*it)->moves[0].san == "c4");
    ++it;
    CHECK(it == stream.end());
}

TEST_CASE("import_stream - skips NAGs", "[import]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "1-0"]

1. e4 $1 e5 $2 1-0
)";
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 2);
    CHECK(game.moves[0].san == "e4");
    CHECK(game.moves[1].san == "e5");
}

TEST_CASE("import_stream - skips variations, keeps mainline", "[import]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "1-0"]

1. e4 e5 2. Nf3 (2. d4 exd4 (2... cxd4 3. Qxd4)) Nc6 1-0
)";
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 4);
    CHECK(game.moves[0].san == "e4");
    CHECK(game.moves[1].san == "e5");
    CHECK(game.moves[2].san == "Nf3");
    CHECK(game.moves[3].san == "Nc6");
}

TEST_CASE("import_stream - game with no moves", "[import]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "*"]

*
)";
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    CHECK(game.moves.empty());
    CHECK(game.result == pgn::result::unknown);
}

TEST_CASE("import_stream - multiple games", "[import]")
{
    std::vector<pgn::import_game> games;
    for (auto& eg : pgn::import_stream {two_games_pgn}) {
        REQUIRE(eg.has_value());
        games.push_back(std::move(*eg));
    }
    REQUIRE(games.size() == 2);
    CHECK(games[0].tags[0].value == "Game 1");
    CHECK(games[0].result == pgn::result::white);
    CHECK(games[1].tags[0].value == "Game 2");
    CHECK(games[1].result == pgn::result::black);
    REQUIRE(games[0].moves.size() == 1);
    CHECK(games[0].moves[0].san == "e4");
}

TEST_CASE("import_stream - malformed game recovery", "[import]")
{
    std::vector<tl::expected<pgn::import_game, pgn::parse_error>> items;
    for (auto& eg : pgn::import_stream {three_games_bad_middle})
        items.push_back(eg);

    REQUIRE(items.size() == 3);
    REQUIRE(items[0].has_value());
    CHECK(items[0]->tags[0].value == "Good 1");
    REQUIRE_FALSE(items[1].has_value());
    CHECK(items[1].error() == pgn::parse_error::syntax_error);
    REQUIRE(items[2].has_value());
    CHECK(items[2]->tags[0].value == "Good 2");
}

TEST_CASE("import_stream - file loading", "[import]")
{
    // The views of an import_game point into the stream's buffer (a file read
    // into memory): the stream must outlive every use of them.
    pgn::import_stream stream {zukertort_path};
    std::vector<pgn::import_game> games;
    for (auto& eg : stream) {
        REQUIRE(eg.has_value());
        games.push_back(std::move(*eg));
    }
    REQUIRE(games.size() == 1);
    auto const& g = games[0];
    CHECK(g.result == pgn::result::black);
    REQUIRE(g.moves.size() == 76);
    CHECK(g.moves[0].number == 1);
    CHECK(g.moves[0].san == "d4");
    CHECK(g.moves[14].san == "O-O");
    CHECK(g.moves[15].san == "O-O");
    REQUIRE(g.tags.size() == 9);
    CHECK(g.tags[4].key == "White");
    CHECK(g.tags[4].value == "Zukertort, Johannes");
}

TEST_CASE("import_stream - null move --", "[import]")
{
    constexpr std::string_view pgn = R"(
[Event "?"][Site "?"][Date "?"][Round "?"]
[White "?"][Black "?"][Result "*"]

1. -- e5 *
)";
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 2);
    CHECK(game.moves[0].san == "--");
}

TEST_CASE("import_stream - string_views point into source buffer", "[import]")
{
    // Verify that string_views from import_game are actual views into the
    // source, not copies, by checking pointer containment.
    std::string src {minimal_pgn};
    pgn::import_game game;
    for (auto& eg : pgn::import_stream {std::string_view {src}}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    const char* src_begin = src.data();
    const char* src_end = src_begin + src.size();
    for (auto const& t : game.tags) {
        CHECK(t.key.data() >= src_begin);
        CHECK(t.key.data() < src_end);
        CHECK(t.value.data() >= src_begin);
        CHECK(t.value.data() < src_end);
    }
    for (auto const& m : game.moves) {
        CHECK(m.san.data() >= src_begin);
        CHECK(m.san.data() < src_end);
    }
}

TEST_CASE("import_stream - file_not_found", "[import]")
{
    std::vector<tl::expected<pgn::import_game, pgn::parse_error>> items;
    for (auto& eg :
         pgn::import_stream {std::filesystem::path {"/nonexistent/game.pgn"}})
        items.push_back(eg);
    REQUIRE(items.size() == 1);
    REQUIRE_FALSE(items[0].has_value());
    CHECK(items[0].error() == pgn::parse_error::file_not_found);
}

TEST_CASE("import_stream - result tokens", "[import]")
{
    auto check = [](std::string_view suffix, pgn::result expected)
    {
        auto src = std::string(R"([Event "?"][Site "?"][Date "?"][Round "?"])"
                               R"([White "?"][Black "?"][Result ")");
        src += suffix;
        src += "\"]\n\n";
        src += suffix;
        src += "\n";
        for (auto& eg : pgn::import_stream {std::string_view {src}}) {
            if (eg.has_value())
                return eg->result == expected;
        }
        return false;
    };
    CHECK(check("1-0", pgn::result::white));
    CHECK(check("0-1", pgn::result::black));
    CHECK(check("1/2-1/2", pgn::result::draw));
    CHECK(check("*", pgn::result::unknown));
}

TEST_CASE("import_stream - istream overload streams all games", "[import]")
{
    // Views are only valid until the iterator next advances (see import.hpp);
    // assert on each game inside the loop body, not after it.
    std::istringstream input {std::string {two_games_pgn}};
    int count = 0;
    for (auto& eg : pgn::import_stream {input}) {
        REQUIRE(eg.has_value());
        ++count;
        if (count == 1) {
            CHECK(eg->tags[0].value == "Game 1");
            CHECK(eg->result == pgn::result::white);
        } else {
            CHECK(eg->tags[0].value == "Game 2");
            CHECK(eg->result == pgn::result::black);
        }
    }
    CHECK(count == 2);
}

TEST_CASE(
    "import_stream - istream overload with tiny buffer_size matches "
    "whole-buffer parse",
    "[import]")
{
    // 32-byte buffer forces dozens of refills within this ~1.8KB game.
    std::ifstream file {zukertort_path, std::ios::binary};
    REQUIRE(file.is_open());

    int count = 0;
    for (auto& eg : pgn::import_stream {file, 32U}) {
        REQUIRE(eg.has_value());
        ++count;
        CHECK(eg->result == pgn::result::black);
        REQUIRE(eg->moves.size() == 76);
        CHECK(eg->moves[0].number == 1);
        CHECK(eg->moves[0].san == "d4");
        CHECK(eg->moves[14].san == "O-O");
        CHECK(eg->moves[15].san == "O-O");
        REQUIRE(eg->tags.size() == 9);
        CHECK(eg->tags[4].key == "White");
        CHECK(eg->tags[4].value == "Zukertort, Johannes");
    }
    CHECK(count == 1);
}

TEST_CASE(
    "import_stream - istream overload handles a comment/variation spanning a "
    "chunk boundary",
    "[import]")
{
    // pgn_split_game re-scans owned_buf from position 0 each refill, so a
    // boundary-looking line inside a comment or variation should never cause
    // a false split. Fake "[Event" line inside braces exercises exactly that.
    constexpr std::string_view pgn = R"([Event "Game 1"]
[Site "?"][Date "?"][Round "1"]
[White "A"][Black "B"][Result "1-0"]

1. e4 {a comment long enough to span several 16-byte refills, containing a

fake boundary line: [Event "not a real game"] that must not split the
stream mid-comment} e5 2. Nf3 (2. Nc3 Nc6 (2... d6 3. d4) 3. Bb5) Nc6 3. Bb5 1-0

[Event "Game 2"]
[Site "?"][Date "?"][Round "2"]
[White "C"][Black "D"][Result "0-1"]

1. d4 0-1
)";
    std::istringstream input {std::string {pgn}};
    int count = 0;
    for (auto& eg : pgn::import_stream {input, 16U}) {
        REQUIRE(eg.has_value());
        ++count;
        if (count == 1) {
            CHECK(eg->result == pgn::result::white);
            REQUIRE(eg->moves.size() == 5);
            CHECK(eg->moves[0].san == "e4");
            CHECK(eg->moves[1].san == "e5");
            CHECK(eg->moves[2].san == "Nf3");
            CHECK(eg->moves[3].san == "Nc6");
            CHECK(eg->moves[4].san == "Bb5");
        } else {
            CHECK(eg->result == pgn::result::black);
            REQUIRE(eg->moves.size() == 1);
            CHECK(eg->moves[0].san == "d4");
        }
    }
    CHECK(count == 2);
}

TEST_CASE("import_stream does not reparse escape lines after an abandoned gap",
          "[import]")
{
    for (std::string_view payload : {"[not a tag", "{", "\""}) {
        for (std::string_view after_escape : {"", "\n", "\nmore\n\n"}) {
            CAPTURE(payload, after_escape);
            std::string source = "[Event \"G1\"]\n\n1. e4 1-0\n\n % ";
            source += payload;
            source += after_escape;
            auto const next_offset = source.size();
            if (!after_escape.empty())
                source += "[Event \"G2\"]\n\n1. d4 *\n";

            auto check = [&](pgn::import_stream& stream)
            {
                auto it = stream.begin();
                REQUIRE(it != stream.end());
                REQUIRE(it->has_value());
                REQUIRE_FALSE(it->value().tags.empty());
                CHECK(it->value().tags.front().value == "G1");
                CHECK(it.byte_offset() == 0);
                ++it;
                if (!after_escape.empty()) {
                    REQUIRE(it != stream.end());
                    REQUIRE(it->has_value());
                    REQUIRE_FALSE(it->value().tags.empty());
                    CHECK(it->value().tags.front().value == "G2");
                    CHECK(it.byte_offset() == next_offset);
                    ++it;
                }
                CHECK(it == stream.end());
            };

            pgn::import_stream view {std::string_view {source}};
            check(view);
            std::istringstream input {source};
            pgn::import_stream chunked {input, 3U};
            check(chunked);
        }
    }
}

TEST_CASE("import_stream preserves games at the framing probe cutoff",
          "[import]")
{
    for (std::size_t offset : {4093U, 4094U, 4095U, 4096U, 4097U}) {
        for (bool quoted : {false, true}) {
            CAPTURE(offset, quoted);
            std::string source = "[Event \"G1\"]\n[Remark \"";
            if (quoted) {
                source.append(offset - source.size(), 'x');
                source += "\n\n[fake]\"]\n\n1. e4 1-0";
            } else {
                constexpr std::string_view tail = "\"]\n\n1. e4 1-0";
                source.append(offset - source.size() - tail.size(), 'x');
                source += tail;
            }
            source += "\n\n";
            auto const next = source.size();
            source += "[Event \"G2\"]\n\n1. d4 *\n";

            auto check = [next](pgn::import_stream& stream)
            {
                auto it = stream.begin();
                REQUIRE(it != stream.end());
                REQUIRE(it->has_value());
                REQUIRE(it->value().moves.size() == 1);
                CHECK(it->value().moves.front().san == "e4");
                ++it;
                REQUIRE(it != stream.end());
                REQUIRE(it->has_value());
                CHECK(it.byte_offset() == next);
                REQUIRE(it->value().moves.size() == 1);
                CHECK(it->value().moves.front().san == "d4");
                ++it;
                CHECK(it == stream.end());
            };
            pgn::import_stream view {std::string_view {source}};
            check(view);
            std::istringstream input {source};
            pgn::import_stream chunked {input, 7U};
            check(chunked);
        }
    }
}

TEST_CASE("import_stream ignores consecutive CRLF gap escapes", "[import]")
{
    for (std::string_view suffix :
         {"",
          "\r\n[Event \"G2\"]\r\n\r\n1. d4 *\r\n",
          "\r\njunk\r\n\r\n[Event \"G2\"]\r\n\r\n1. d4 *\r\n"})
    {
        CAPTURE(suffix);
        std::string source =
            "[Event \"G1\"]\r\n\r\n1. e4 1-0\r\n\r\n"
            " % {\r\n\t% [fake";
        source += suffix;
        auto check = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK(it->value().result == pgn::result::white);
            ++it;
            if (!suffix.empty()) {
                REQUIRE(it != stream.end());
                REQUIRE(it->has_value());
                CHECK(it.byte_offset() == source.find("[Event \"G2\"]"));
                REQUIRE(it->value().moves.size() == 1);
                CHECK(it->value().moves.front().san == "d4");
                ++it;
            }
            CHECK(it == stream.end());
        };
        pgn::import_stream view {std::string_view {source}};
        check(view);
        std::istringstream input {source};
        pgn::import_stream chunked {input, 3U};
        check(chunked);
    }
}

TEST_CASE("import_stream frames bounded LF probes and non-LF endings",
          "[import]")
{
    // The first separator is beyond the private fast-path probe.  Every form
    // must therefore take the full scanner without losing the later records.
    std::string lf = "[Event \"G1\"]\n[Result \"1-0\"]\n\n1. e4 {";
    lf.append(5000, 'x');
    lf +=
        "} 1-0\n\n[Event \"G2\"]\n[Result \"0-1\"]\n\n1. d4 0-1\n\n"
        "[Event \"G3\"]\n[Result \"*\"]\n\n1. c4 *\n";

    auto endings = [](std::string_view input, int form)
    {
        std::string output;
        output.reserve(input.size() * 2U);
        std::size_t line = 0;
        for (char c : input) {
            if (c != '\n') {
                output += c;
            } else if (form == 1 || (form == 2 && (++line % 2U) == 0U)) {
                output += "\r\n";
            } else {
                output += '\n';
            }
        }
        return output;
    };
    auto check = [](pgn::import_stream& stream,
                    std::string_view source,
                    bool borrows_source)
    {
        auto it = stream.begin();
        for (std::string_view event : {"G1", "G2", "G3"}) {
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            REQUIRE_FALSE(it->value().tags.empty());
            // import_stream promises these views until this increment.
            auto const& tag = it->value().tags.front();
            CHECK(tag.value == event);
            if (borrows_source) {
                CHECK(tag.value.data() >= source.data());
                CHECK(tag.value.data() < source.data() + source.size());
            }
            ++it;
        }
        CHECK(it == stream.end());
    };

    for (int form : {0, 1, 2}) {  // LF, all-CRLF, and alternating mixed endings
        auto source = endings(lf, form);
        pgn::import_stream from_view {std::string_view {source}};
        check(from_view, source, true);

        std::istringstream input {source};
        pgn::import_stream from_input {input, 7U};
        check(from_input, source, false);
    }
}

TEST_CASE(
    "import_stream - istream overload byte_offset tracks stream position "
    "across refills",
    "[import]")
{
    std::istringstream input {std::string {two_games_pgn}};
    auto stream = pgn::import_stream {input, 8U};
    auto it = stream.begin();
    REQUIRE(it != std::default_sentinel);
    CHECK(it.byte_offset() == two_games_pgn.find("[Event \"Game 1\""));
    ++it;
    REQUIRE(it != std::default_sentinel);
    CHECK(it.byte_offset() == two_games_pgn.find("[Event \"Game 2\""));
    ++it;
    CHECK(it == std::default_sentinel);
}

TEST_CASE("import_stream - istream overload malformed game recovery",
          "[import]")
{
    // Assert inside the loop body; see "streams all games" test above.
    std::istringstream input {std::string {three_games_bad_middle}};
    int count = 0;
    for (auto& eg : pgn::import_stream {input, 16U}) {
        ++count;
        if (count == 1) {
            REQUIRE(eg.has_value());
            CHECK(eg->tags[0].value == "Good 1");
        } else if (count == 2) {
            REQUIRE_FALSE(eg.has_value());
            CHECK(eg.error() == pgn::parse_error::syntax_error);
        } else {
            REQUIRE(eg.has_value());
            CHECK(eg->tags[0].value == "Good 2");
        }
    }
    CHECK(count == 3);
}

TEST_CASE("import_stream - istream overload rejects zero buffer_size",
          "[import]")
{
    std::istringstream input {std::string {two_games_pgn}};
    int count = 0;
    for (auto& eg : pgn::import_stream {input, 0U}) {
        ++count;
        REQUIRE_FALSE(eg.has_value());
        CHECK(eg.error() == pgn::parse_error::syntax_error);
    }
    CHECK(count == 1);
}

TEST_CASE("import_stream - istream overload yields nothing for an empty stream",
          "[import]")
{
    std::istringstream input {std::string {}};
    int count = 0;
    for (auto& eg : pgn::import_stream {input, 8U}) {
        (void)eg;
        ++count;
    }
    CHECK(count == 0);
}

TEST_CASE(
    "import_stream - istream overload yields nothing for a game-free stream",
    "[import]")
{
    // Regression test: the EOF branch used to hand any non-empty leftover
    // buffer to iscan_parse_one unconditionally, so a stream containing only
    // whitespace or a %-comment (no game at all) produced a spurious
    // syntax_error, unlike the path/string_view overloads on the same input.
    for (auto const* pgn : {"% exported by tool\n", "   \n"}) {
        std::istringstream input {std::string {pgn}};
        int count = 0;
        for (auto& eg : pgn::import_stream {input, 8U}) {
            (void)eg;
            ++count;
        }
        CHECK(count == 0);
    }
}

TEST_CASE(
    "import_stream - istream overload terminates on a bad stream instead of "
    "looping forever",
    "[import]")
{
    // Regression test for an infinite loop on a bad stream; count is capped
    // so a regression fails loudly instead of hanging the suite.
    std::istringstream input {std::string {"[Event \"x\"]\n\n1. e4 *\n"}};
    input.setstate(std::ios::badbit);

    int count = 0;
    constexpr int max_iterations = 10;
    for (auto& eg : pgn::import_stream {input, 8U}) {
        REQUIRE_FALSE(eg.has_value());
        CHECK(eg.error() == pgn::parse_error::file_not_found);
        ++count;
        REQUIRE(count <= max_iterations);
    }
    CHECK(count == 1);
}

// ─── Shared malformed-input rejects and stream annotation fidelity ───────────

TEST_CASE("game_stream rejects malformed movetext tokens", "[stream]")
{
    auto rejects = [](std::string_view movetext)
    {
        auto src = std::string(R"([Event "?"][Site "?"][Date "?"][Round "?"])"
                               R"([White "?"][Black "?"][Result "*"])")
            + "\n\n" + std::string(movetext) + "\n*\n";
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& eg : pgn::game_stream {std::string_view {src}})
            items.push_back(eg);
        return items.size() == 1 && !items[0].has_value()
            && items[0].error() == pgn::parse_error::syntax_error;
    };

    CHECK(rejects("1. e4 <junk> e5"));
    CHECK(rejects("1. e4 ... e5"));
    CHECK(rejects("1. e4 .. e5"));
    CHECK(rejects("1. e4 . e5"));
    CHECK(rejects("1. e4 >> e5"));
    CHECK(rejects("1. e4 e4< e5"));
    CHECK(rejects("1. e4 e4. e5"));
    CHECK(rejects("1. e4 0-0 e5"));
    CHECK(rejects("1. e4 1-0! e5"));
    CHECK(rejects("1. e4 ?? e5"));
    CHECK(rejects("1. e4 {a {b} c} e5"));
}

TEST_CASE("game_stream preserves raw SAN and null moves", "[stream]")
{
    constexpr std::string_view pgn =
        "[Event \"x\"]\n[Result \"*\"]\n\n"
        "1. e4!? 1...e5 2. exd8=Q+ O-O-O 3. -- -- *\n";

    pgn::game game;
    for (auto& eg : pgn::game_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 6);
    CHECK(game.moves[0].number == 1);
    CHECK(game.moves[0].san == "e4!?");
    CHECK(game.moves[1].number == 1);
    CHECK(game.moves[1].san == "e5");
    CHECK(game.moves[2].number == 2);
    CHECK(game.moves[2].san == "exd8=Q+");
    CHECK(game.moves[3].san == "O-O-O");
    CHECK(game.moves[4].number == 3);
    CHECK(game.moves[4].san == "--");
    CHECK(game.moves[5].number == 0);
    CHECK(game.moves[5].san == "--");
}

TEST_CASE("game_stream enforces NAG range 0..255", "[stream]")
{
    {
        constexpr std::string_view pgn =
            "[Event \"x\"]\n[Result \"*\"]\n\n1. e4 $255 e5 $0 *\n";
        pgn::game game;
        for (auto& eg : pgn::game_stream {pgn}) {
            REQUIRE(eg.has_value());
            game = std::move(*eg);
        }
        REQUIRE(game.moves.size() == 2);
        REQUIRE(game.moves[0].nags.size() == 1);
        CHECK(game.moves[0].nags[0].value == 255);
        REQUIRE(game.moves[1].nags.size() == 1);
        CHECK(game.moves[1].nags[0].value == 0);
    }
    {
        constexpr std::string_view pgn =
            "[Event \"x\"]\n[Result \"*\"]\n\n1. e4 $256 e5 *\n";
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& eg : pgn::game_stream {pgn})
            items.push_back(eg);
        REQUIRE(items.size() == 1);
        REQUIRE_FALSE(items[0].has_value());
        CHECK(items[0].error() == pgn::parse_error::syntax_error);
    }
}

TEST_CASE("game_stream rejects invalid tag keys and escapes", "[stream]")
{
    auto rejects = [](std::string_view tag_line)
    {
        auto src = std::string(tag_line) + "\n[Result \"*\"]\n\n*\n";
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& eg : pgn::game_stream {std::string_view {src}})
            items.push_back(eg);
        return items.size() == 1 && !items[0].has_value()
            && items[0].error() == pgn::parse_error::syntax_error;
    };

    CHECK(rejects("[1Event \"x\"]"));
    CHECK(rejects("[Eve#nt \"x\"]"));
    CHECK(rejects("[E-vent \"x\"]"));
    CHECK(rejects("[Event \"a\\qb\"]"));
    CHECK(rejects("[Event \"x\\\"]"));
    CHECK_FALSE(rejects("[White_Elo \"2700\"]"));
    CHECK_FALSE(rejects("[Event \"a\\\"b\"]"));
}

TEST_CASE("game_stream preserves annotation order around a move", "[stream]")
{
    constexpr std::string_view pgn =
        "[Event \"x\"]\n[Result \"*\"]\n\n"
        "1. e4 {a} $1 {b} (1... d5) {c} e5 *\n";

    pgn::game game;
    for (auto& eg : pgn::game_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 2);
    auto const& e4 = game.moves[0];
    CHECK(e4.comment == "a b c");
    REQUIRE(e4.nags.size() == 1);
    CHECK(e4.nags[0].value == 1);
    REQUIRE(e4.variations.size() == 1);
    REQUIRE(e4.variations[0].moves.size() == 1);
    CHECK(e4.variations[0].moves[0].san == "d5");
    REQUIRE(e4.annotations.size() == 5);
    CHECK(e4.annotations[0].kind == pgn::annotation_kind::comment);
    CHECK(e4.annotations[0].comment == "a");
    CHECK(e4.annotations[1].kind == pgn::annotation_kind::nag);
    CHECK(e4.annotations[1].nag_value.value == 1);
    CHECK(e4.annotations[2].kind == pgn::annotation_kind::comment);
    CHECK(e4.annotations[2].comment == "b");
    CHECK(e4.annotations[3].kind == pgn::annotation_kind::variation);
    CHECK(e4.annotations[3].variation_index == 0);
    CHECK(e4.annotations[4].kind == pgn::annotation_kind::comment);
    CHECK(e4.annotations[4].comment == "c");
}

TEST_CASE("game_stream parses deeply nested variations", "[stream]")
{
    std::string pgn = "[Event \"?\"]\n[Result \"*\"]\n\n1. e4 ";
    for (int i = 0; i != 10; ++i)
        pgn += "(1. d4 ";
    pgn += "e5 ";
    for (int i = 0; i != 10; ++i)
        pgn += ")";
    pgn += " *\n";

    pgn::game game;
    for (auto& eg : pgn::game_stream {std::string_view {pgn}}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.moves.size() == 1);
    pgn::move_node const* move = &game.moves[0];
    CHECK(move->san == "e4");
    for (int level = 0; level != 10; ++level) {
        REQUIRE(move->variations.size() == 1);
        auto const& variation = move->variations[0];
        REQUIRE(variation.moves.size() == (level == 9 ? 2 : 1));
        CHECK(variation.moves[0].number == 1);
        CHECK(variation.moves[0].san == "d4");
        if (level == 9)
            CHECK(variation.moves[1].san == "e5");
        move = &variation.moves[0];
    }
}

TEST_CASE("game_stream accepts only column-one percent escape lines",
          "[stream]")
{
    {
        // % at column one is an escape line: skipped inside the movetext.
        constexpr std::string_view pgn =
            "[Event \"x\"]\n[Result \"*\"]\n\n"
            "1. e4 e5\n%clk 0:01:30\n2. Nf3 Nc6 *\n";
        pgn::game game;
        for (auto& eg : pgn::game_stream {pgn}) {
            REQUIRE(eg.has_value());
            game = std::move(*eg);
        }
        REQUIRE(game.moves.size() == 4);
        CHECK(game.moves[2].number == 2);
        CHECK(game.moves[2].san == "Nf3");
    }
    {
        // Indented % is not an escape line per the PGN standard.
        constexpr std::string_view pgn =
            "[Event \"x\"]\n[Result \"*\"]\n\n"
            "1. e4 e5\n  %clk 0:01:30\n2. Nf3 Nc6 *\n";
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& eg : pgn::game_stream {pgn})
            items.push_back(eg);
        REQUIRE(items.size() == 1);
        REQUIRE_FALSE(items[0].has_value());
        CHECK(items[0].error() == pgn::parse_error::syntax_error);
    }
}

TEST_CASE("game_stream parses semicolon comments with placement", "[stream]")
{
    constexpr std::string_view pgn =
        "[Event \"x\"]\n[Result \"*\"]\n\n"
        "; opening note\n"
        "1. e4 ; king's pawn\n"
        "1...e5 ; reply\n"
        "(; alt start\n1. d4)\n"
        "2. Nf3 *\n"
        "; trailing note\n";

    pgn::game game;
    for (auto& eg : pgn::game_stream {pgn}) {
        REQUIRE(eg.has_value());
        game = std::move(*eg);
    }
    REQUIRE(game.leading_comments.size() == 1);
    CHECK(game.leading_comments[0].text == " opening note");
    REQUIRE(game.moves.size() == 3);
    CHECK(game.moves[0].san == "e4");
    REQUIRE(game.moves[0].annotations.size() == 1);
    CHECK(game.moves[0].annotations[0].kind == pgn::annotation_kind::comment);
    CHECK(game.moves[0].comment == " king's pawn");
    CHECK(game.moves[1].san == "e5");
    CHECK(game.moves[1].comment == " reply");
    REQUIRE(game.moves[1].variations.size() == 1);
    auto const& var = game.moves[1].variations[0];
    REQUIRE(var.leading_comments.size() == 1);
    CHECK(var.leading_comments[0].text == " alt start");
    REQUIRE(var.moves.size() == 1);
    CHECK(var.moves[0].number == 1);
    CHECK(var.moves[0].san == "d4");
    CHECK(game.moves[2].san == "Nf3");
    REQUIRE(game.trailing_comments.size() == 1);
    CHECK(game.trailing_comments[0].text == " trailing note");
}

TEST_CASE("game_stream semicolon comments survive istream chunk sweep",
          "[incremental]")
{
    constexpr std::string_view source =
        "[Event \"x\"]\n[Result \"*\"]\n\n"
        "; opening note\n"
        "1. e4 ; king's pawn\n%clk 0:01:30\n"
        "1...e5 ; reply\n"
        "(; alt start\n1. d4)\n"
        "2. Nf3 *\n"
        "; trailing note\n";

    pgn::game baseline;
    for (auto& value : pgn::game_stream {source}) {
        REQUIRE(value.has_value());
        baseline = std::move(*value);
    }
    REQUIRE(baseline.leading_comments.size() == 1);
    REQUIRE(baseline.moves.size() == 3);
    REQUIRE(baseline.moves[1].variations.size() == 1);
    REQUIRE(baseline.moves[1].variations[0].leading_comments.size() == 1);
    REQUIRE(baseline.trailing_comments.size() == 1);

    for (std::size_t chunk = 1; chunk != source.size(); ++chunk) {
        std::istringstream input {std::string {source}};
        pgn::game game;
        std::size_t count = 0;
        for (auto& value :
             pgn::game_stream {input, {.input_buffer_bytes = chunk}})
        {
            REQUIRE(value.has_value());
            game = std::move(*value);
            ++count;
        }
        REQUIRE(count == 1);
        REQUIRE(game.leading_comments.size() == 1);
        CHECK(game.leading_comments[0].text
              == baseline.leading_comments[0].text);
        REQUIRE(game.moves.size() == baseline.moves.size());
        CHECK(game.moves[0].comment == baseline.moves[0].comment);
        CHECK(game.moves[1].comment == baseline.moves[1].comment);
        REQUIRE(game.moves[1].variations.size() == 1);
        REQUIRE(game.moves[1].variations[0].leading_comments.size() == 1);
        CHECK(game.moves[1].variations[0].leading_comments[0].text
              == baseline.moves[1].variations[0].leading_comments[0].text);
        REQUIRE(game.trailing_comments.size() == 1);
        CHECK(game.trailing_comments[0].text
              == baseline.trailing_comments[0].text);
    }
}

TEST_CASE("parse_string rejects malformed movetext tokens", "[parser]")
{
    auto rejects = [](std::string_view movetext)
    {
        auto src = std::string(R"([Event "?"][Site "?"][Date "?"][Round "?"])"
                               R"([White "?"][Black "?"][Result "*"])")
            + "\n\n" + std::string(movetext) + "\n";
        auto r = pgn::parse_string(src);
        return !r.has_value() && r.error() == pgn::parse_error::syntax_error;
    };

    CHECK(rejects("1. e4 <junk> e5 *"));
    CHECK(rejects("1. e4 ... e5 *"));
    CHECK(rejects("1. e4 .. e5 *"));
    CHECK(rejects("1. e4 . e5 *"));
    CHECK(rejects("1. e4 >> e5 *"));
    CHECK(rejects("1. e4 e4< e5 *"));
    CHECK(rejects("1. e4 e4. e5 *"));
    CHECK(rejects("1. e4 0-0 e5 *"));
    CHECK(rejects("1. e4 1-0! e5 *"));
    CHECK(rejects("1. e4 ?? e5 *"));
    CHECK(rejects("1. e4 {a {b} c} e5 *"));
    CHECK_FALSE(rejects("1. e4!? e5 *"));
    CHECK_FALSE(rejects("1...e5 2. Nf3 *"));
    CHECK_FALSE(rejects("1. -- e5 *"));
}

TEST_CASE("parse_string rejects invalid tag keys and escapes", "[parser]")
{
    auto rejects = [](std::string_view tag_line)
    {
        auto src = std::string(tag_line) + "\n[Result \"*\"]\n\n*\n";
        auto r = pgn::parse_string(src);
        return !r.has_value();
    };

    CHECK(rejects("[1Event \"x\"]"));
    CHECK(rejects("[Eve#nt \"x\"]"));
    CHECK(rejects("[E-vent \"x\"]"));
    CHECK(rejects("[Event \"a\\qb\"]"));
    CHECK(rejects("[Event \"x\\\"]"));
    CHECK_FALSE(rejects("[White_Elo \"2700\"]"));
    CHECK_FALSE(rejects("[Event \"a\\\"b\"]"));
}

TEST_CASE("parse_string rejects NAG overflow", "[parser]")
{
    auto rejects = [](std::string_view movetext)
    {
        auto src = std::string(R"([Event "?"][Site "?"][Date "?"][Round "?"])"
                               R"([White "?"][Black "?"][Result "*"])")
            + "\n\n" + std::string(movetext) + "\n";
        auto r = pgn::parse_string(src);
        return !r.has_value();
    };

    CHECK(rejects("1. e4 $256 e5 *"));
    CHECK_FALSE(rejects("1. e4 $255 e5 *"));
    CHECK_FALSE(rejects("1. e4 $0 e5 *"));
}

TEST_CASE("incremental game_stream preserves full annotation fidelity",
          "[incremental]")
{
    constexpr std::string_view source =
        "[Event \"Escaped \\\"value\\\"\"]\n"
        "[Result \"*\"]\n\n"
        "{before} 1. e4 $1 {after nag} (1... -- {variation}) e5 * {tail}";
    std::istringstream input {std::string {source}};
    pgn::game_stream stream {input, {.input_buffer_bytes = 3U}};
    auto it = stream.begin();
    REQUIRE(it != stream.end());
    REQUIRE(it->has_value());
    auto const& game = it->value();
    REQUIRE(game.tags.size() == 2);
    CHECK(game.tags[0].value == "Escaped \"value\"");
    REQUIRE(game.leading_comments.size() == 1);
    CHECK(game.leading_comments[0].text == "before");
    REQUIRE(game.moves.size() == 2);
    CHECK(game.moves[0].number == 1);
    CHECK(game.moves[0].san == "e4");
    REQUIRE(game.moves[0].nags.size() == 1);
    CHECK(game.moves[0].nags[0].value == 1);
    REQUIRE(game.moves[0].annotations.size() == 3);
    REQUIRE(game.moves[0].variations.size() == 1);
    CHECK(game.moves[0].variations[0].moves[0].san == "--");
    REQUIRE(game.trailing_comments.size() == 1);
    CHECK(game.trailing_comments[0].text == "tail");
}

// ─── framing: adjacency, percent gaps, recovery, positions ───────────────────

namespace
{

bool same_location(pgn::source_location const& a, pgn::source_location const& b)
{
    return a.byte_offset == b.byte_offset && a.line == b.line
        && a.column == b.column;
}

std::size_t line_at(std::string_view src, std::size_t offset)
{
    std::size_t line = 1;
    for (std::size_t i = 0; i < offset && i < src.size(); ++i)
        if (src[i] == '\n')
            ++line;
    return line;
}

std::size_t column_at(std::string_view src, std::size_t offset)
{
    std::size_t column = 1;
    for (std::size_t i = 0; i < offset && i < src.size(); ++i)
        column = src[i] == '\n' ? 1 : column + 1;
    return column;
}
// The same two lookups for inputs that also use bare-CR line endings: a
// CRLF pair counts once (at its LF), a lone CR counts by itself.
std::size_t line_at_any(std::string_view src, std::size_t offset)
{
    std::size_t line = 1;
    for (std::size_t i = 0; i < offset && i < src.size(); ++i)
        if (src[i] == '\n'
            || (src[i] == '\r' && (i + 1 == src.size() || src[i + 1] != '\n')))
            ++line;
    return line;
}

std::size_t column_at_any(std::string_view src, std::size_t offset)
{
    std::size_t column = 1;
    for (std::size_t i = 0; i < offset && i < src.size(); ++i)
        column =
            (src[i] == '\n'
             || (src[i] == '\r' && (i + 1 == src.size() || src[i + 1] != '\n')))
            ? 1
            : column + 1;
    return column;
}

// One yielded stream item reduced to comparable fields.
struct yield_sig
{
    bool ok = false;
    pgn::parse_error::code code = pgn::parse_error::syntax_error;
    pgn::source_location error_location {};
    std::string event;
    pgn::result result = pgn::result::white;
    pgn::source_location game_location {};
    std::size_t byte_offset = 0;
};

std::vector<yield_sig> collect(pgn::game_stream& stream)
{
    std::vector<yield_sig> items;
    for (auto it = stream.begin(); it != stream.end(); ++it) {
        yield_sig sig;
        sig.ok = it->has_value();
        if (sig.ok) {
            sig.event = it->value().tags.at(0).value;
            sig.result = it->value().result;
            sig.game_location = it->value().location;
        } else {
            sig.code = it->error().value;
            sig.error_location = it->error().location;
        }
        sig.byte_offset = it.byte_offset();
        items.push_back(std::move(sig));
    }
    return items;
}

void check_same_sig(yield_sig const& got, yield_sig const& want)
{
    REQUIRE(got.ok == want.ok);
    if (got.ok) {
        CHECK(got.event == want.event);
        CHECK(got.result == want.result);
        CHECK(same_location(got.game_location, want.game_location));
    } else {
        CHECK(got.code == want.code);
        CHECK(same_location(got.error_location, want.error_location));
    }
    CHECK(got.byte_offset == want.byte_offset);
}

// Scratch file so the path constructor can be exercised with custom content.
struct scratch_pgn_file
{
    std::filesystem::path path;

    explicit scratch_pgn_file(std::string_view content)
        : path {std::filesystem::temp_directory_path()
                / "pgnlib_stream_framing_test.pgn"}
    {
        std::ofstream file {path, std::ios::binary | std::ios::trunc};
        file.write(content.data(),
                   static_cast<std::streamsize>(content.size()));
        REQUIRE(file.good());
    }

    ~scratch_pgn_file()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    scratch_pgn_file(scratch_pgn_file const&) = delete;
    scratch_pgn_file& operator=(scratch_pgn_file const&) = delete;
};

}  // namespace

TEST_CASE("game_stream splits adjacent games after result without blank line",
          "[stream]")
{
    // PGN import format allows the next game's tag section to follow the
    // result token with no blank separator line.
    constexpr std::string_view source =
        "[Event \"G1\"]\n"
        "[Result \"1-0\"]\n\n"
        "1. e4 1-0\n"
        "[Event \"G2\"]\n"
        "[Result \"0-1\"]\n\n"
        "1. d4 0-1\n";
    auto const off2 = source.find("[Event \"G2\"]");

    pgn::game_stream from_string {source};
    auto items = collect(from_string);
    REQUIRE(items.size() == 2);
    REQUIRE(items[0].ok);
    CHECK(items[0].event == "G1");
    CHECK(items[0].result == pgn::result::white);
    CHECK(items[0].byte_offset == 0);
    REQUIRE(items[1].ok);
    CHECK(items[1].event == "G2");
    CHECK(items[1].result == pgn::result::black);
    CHECK(items[1].byte_offset == off2);
    CHECK(source[items[1].byte_offset] == '[');
    CHECK(items[1].game_location.byte_offset == off2);
    CHECK(items[1].game_location.line == line_at(source, off2));
    CHECK(items[1].game_location.column == 1);

    scratch_pgn_file file {source};
    pgn::game_stream from_file {file.path};
    auto file_items = collect(from_file);
    REQUIRE(file_items.size() == 2);
    check_same_sig(file_items[0], items[0]);
    check_same_sig(file_items[1], items[1]);

    std::istringstream chunked_input {std::string {source}};
    pgn::game_stream chunked {chunked_input, {.input_buffer_bytes = 5U}};
    auto chunked_items = collect(chunked);
    REQUIRE(chunked_items.size() == 2);
    check_same_sig(chunked_items[0], items[0]);
    check_same_sig(chunked_items[1], items[1]);
}

TEST_CASE(
    "import_stream splits games across whitespace-rich gaps and earlier "
    "abandoned gaps",
    "[import]")
{
    // Blank lines that must not end the first record: one inside the last
    // quoted tag value, the tag/movetext separator, and a mid-movetext gap
    // the record abandons.  The inter-game gaps are whitespace-rich
    // ("\n\n \t\n\n") or do not end at their delimiter ("\n\n\n"), so the
    // next tag still has to be found through the gap.  Every game must come
    // out whole and start exactly at its '[' offset, in both the view and
    // the tiny-istream modes.
    constexpr std::string_view source =
        "[Event \"G1\"]\n"
        "[Result \"1-0\"]\n"
        "[Remark \"spans\n"
        "\n"
        "blank lines\"]\n"
        "\n"
        "1. e4\n"
        "\n"
        "e5 1-0\n"
        "\n \t\n\n"
        "[Event \"G2\"]\n"
        "[Result \"0-1\"]\n"
        "\n"
        "1. d4 0-1\n"
        "\n\n"
        "[Event \"G3\"]\n"
        "[Result \"*\"]\n"
        "\n"
        "1. c4 *\n";
    auto const off2 = source.find("[Event \"G2\"]");
    auto const off3 = source.find("[Event \"G3\"]");

    auto check = [off2, off3](pgn::import_stream& stream)
    {
        auto it = stream.begin();

        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        auto const& first = it->value();
        REQUIRE(first.tags.size() == 3);
        CHECK(first.tags[0].value == "G1");
        // Raw quote bytes survive: the blank line inside the value did not
        // end the record or move its content.
        CHECK(first.tags[2].value == "spans\n\nblank lines");
        REQUIRE(first.moves.size() == 2);
        CHECK(first.moves[0].number == 1);
        CHECK(first.moves[0].san == "e4");
        CHECK(first.moves[1].number == 0);
        CHECK(first.moves[1].san == "e5");
        CHECK(first.result == pgn::result::white);
        CHECK(it.byte_offset() == 0);
        ++it;

        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        CHECK(it->value().tags.front().value == "G2");
        REQUIRE(it->value().moves.size() == 1);
        CHECK(it->value().moves[0].san == "d4");
        CHECK(it->value().result == pgn::result::black);
        CHECK(it.byte_offset() == off2);
        ++it;

        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        CHECK(it->value().tags.front().value == "G3");
        REQUIRE(it->value().moves.size() == 1);
        CHECK(it->value().moves[0].san == "c4");
        CHECK(it->value().result == pgn::result::unknown);
        CHECK(it.byte_offset() == off3);
        ++it;
        CHECK(it == stream.end());
    };

    pgn::import_stream from_view {source};
    check(from_view);

    std::istringstream input {std::string {source}};
    pgn::import_stream from_input {input, 7U};
    check(from_input);
}

TEST_CASE("import_stream splits adjacent games after a top-level result",
          "[import]")
{
    auto check = [](pgn::import_stream& stream)
    {
        auto it = stream.begin();
        for (std::string_view event : {"G1", "G2", "G3"}) {
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            REQUIRE_FALSE(it->value().tags.empty());
            CHECK(it->value().tags.front().value == event);
            ++it;
        }
        CHECK(it == stream.end());
    };

    for (std::string_view gap : {"\n", " ", "\n\n  "}) {
        CAPTURE(gap);
        std::string source = "[Event \"G1\"]\n[Result \"1-0\"]\n\n1. e4 1-0";
        source += gap;
        source +=
            "[Event \"G2\"]\n[Result \"0-1\"]\n\n1. d4 0-1\n\n"
            "[Event \"G3\"]\n\n1. c4 *\n";
        pgn::import_stream from_view {std::string_view {source}};
        check(from_view);
        std::istringstream input {source};
        pgn::import_stream from_input {input, 7U};
        check(from_input);
    }
}

TEST_CASE(
    "game_stream framing ignores brackets inside quoted tags and comments",
    "[stream]")
{
    // A '[' at column one inside a multi-line tag value or a brace comment
    // (even with a blank line before it) must not start a new game.
    constexpr std::string_view source =
        "[Event \"G1\"]\n"
        "[Remark \"spans lines\n"
        "[Not a tag]\"]\n"
        "[Result \"1-0\"]\n\n"
        "1. e4 {comment with\n"
        "\n"
        "[Event \"fake\"] brackets} 1-0\n";

    pgn::game_stream from_string {source};
    auto items = collect(from_string);
    REQUIRE(items.size() == 1);
    REQUIRE(items[0].ok);
    CHECK(items[0].event == "G1");
    CHECK(items[0].result == pgn::result::white);
    CHECK(items[0].byte_offset == 0);

    std::istringstream chunked_input {std::string {source}};
    pgn::game_stream chunked {chunked_input, {.input_buffer_bytes = 4U}};
    auto chunked_items = collect(chunked);
    REQUIRE(chunked_items.size() == 1);
    check_same_sig(chunked_items[0], items[0]);
}

TEST_CASE("game_stream framing ignores quotes inside semicolon notes",
          "[stream]")
{
    // The stray '"' inside the ';' note must not toggle quote framing and
    // glue game 2 onto game 1.
    constexpr std::string_view source =
        "[Event \"G1\"]\n"
        "[Result \"1-0\"]\n\n"
        "1. e4 1-0 ; tangled \" quote\n"
        "[Event \"G2\"]\n"
        "[Result \"0-1\"]\n\n"
        "1. d4 0-1\n";

    pgn::game_stream from_string {source};
    auto items = collect(from_string);
    REQUIRE(items.size() == 2);
    REQUIRE(items[0].ok);
    CHECK(items[0].event == "G1");
    CHECK(items[0].result == pgn::result::white);
    REQUIRE(items[1].ok);
    CHECK(items[1].event == "G2");
    CHECK(items[1].result == pgn::result::black);
    CHECK(items[1].byte_offset == source.find("[Event \"G2\"]"));

    std::istringstream chunked_input {std::string {source}};
    pgn::game_stream chunked {chunked_input, {.input_buffer_bytes = 3U}};
    auto chunked_items = collect(chunked);
    REQUIRE(chunked_items.size() == 2);
    check_same_sig(chunked_items[0], items[0]);
    check_same_sig(chunked_items[1], items[1]);
}

TEST_CASE("game_stream percent gap and EOF escape lines are chunk invariant",
          "[stream][incremental]")
{
    // Exercises every percent-line framing case: leading escape lines, gap
    // escape lines (column one and indented), a semicolon note, adjacent
    // games, and an unterminated escape line at end of stream.  Every chunk
    // size must produce exactly the string-mode items.
    constexpr std::string_view source =
        "% leading escape\n"
        "[Event \"G1\"]\n"
        "[Result \"1-0\"]\n\n"
        "1. e4 1-0\n"
        "\n"
        "% gap escape\n"
        "    % indented gap escape\n"
        "[Event \"G2\"]\n"
        "[Result \"0-1\"]\n\n"
        "1. d4 0-1 ; note with \" quote\n"
        "[Event \"G3\"]\n"
        "[Result \"*\"]\n\n"
        "1. Nf3 *\n"
        "\n"
        "% unterminated tail escape";

    pgn::game_stream from_string {source};
    auto const want = collect(from_string);
    REQUIRE(want.size() == 3);
    CHECK(want[0].event == "G1");
    CHECK(want[1].event == "G2");
    CHECK(want[2].event == "G3");
    CHECK(want[2].result == pgn::result::unknown);
    CHECK(want[1].byte_offset == source.find("[Event \"G2\"]"));
    CHECK(want[2].byte_offset == source.find("[Event \"G3\"]"));

    scratch_pgn_file file {source};
    pgn::game_stream from_file {file.path};
    auto file_items = collect(from_file);
    REQUIRE(file_items.size() == want.size());
    for (std::size_t i = 0; i != want.size(); ++i)
        check_same_sig(file_items[i], want[i]);

    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("chunk size " << chunk);
        std::istringstream input {std::string {source}};
        pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
        auto items = collect(chunked);
        REQUIRE(items.size() == want.size());
        for (std::size_t i = 0; i != want.size(); ++i)
            check_same_sig(items[i], want[i]);
    }
}

TEST_CASE("game_stream ends cleanly on percent-only input", "[stream]")
{
    // A stream made only of escape lines yields no games and no error.
    constexpr std::string_view source =
        "% the whole stream is escape lines\n% including the last one";

    pgn::game_stream from_string {source};
    CHECK(collect(from_string).empty());

    std::istringstream chunked_input {std::string {source}};
    pgn::game_stream chunked {chunked_input, {.input_buffer_bytes = 3U}};
    CHECK(collect(chunked).empty());

    scratch_pgn_file file {source};
    pgn::game_stream from_file {file.path};
    CHECK(collect(from_file).empty());
}

TEST_CASE(
    "game_stream resynchronizes after oversized record within recovery budget",
    "[incremental]")
{
    // Game 2 is oversized: its brace comment never closes, so framing cannot
    // find the record's end.  A valid blank-line-separated game follows within
    // the recovery budget; the stream must report the oversized record once
    // at its exact start and resume there.  Recovery budgets are only settable
    // on the istream constructor.
    std::string const source =
        "[Event \"G1\"]\n[Result \"1-0\"]\n\n1. e4 1-0\n\n"
        "[Event \"Bad\"]\n[Result \"1-0\"]\n\n"
        "{ malformed comment never closed\n"
        "[Event \"Swallowed\"]\n[Result \"*\"]\n\n1. e4 *\n\n"
        "[Event \"G3\"]\n[Result \"0-1\"]\n\n1. d4 0-1\n";
    auto const bad = source.find("[Event \"Bad\"]");
    auto const g3 = source.find("[Event \"G3\"]");

    pgn::parse_options options;
    options.max_game_bytes = 64;
    options.max_recovery_bytes = 512;
    options.input_buffer_bytes = 5;

    std::istringstream input {source};
    pgn::game_stream stream {input, options};
    auto items = collect(stream);
    REQUIRE(items.size() == 3);
    REQUIRE(items[0].ok);
    CHECK(items[0].event == "G1");
    CHECK(items[0].byte_offset == 0);
    REQUIRE_FALSE(items[1].ok);
    CHECK(items[1].code == pgn::parse_error::input_limit);
    CHECK(items[1].byte_offset == bad);
    CHECK(items[1].error_location.byte_offset == bad);
    CHECK(items[1].error_location.line == line_at(source, bad));
    CHECK(items[1].error_location.column == 1);
    REQUIRE(items[2].ok);
    CHECK(items[2].event == "G3");
    CHECK(items[2].result == pgn::result::black);
    CHECK(items[2].byte_offset == g3);
    CHECK(items[2].game_location.byte_offset == g3);
    CHECK(items[2].game_location.line == line_at(source, g3));
    CHECK(items[2].game_location.column == 1);
}

TEST_CASE(
    "game_stream prefers real boundaries to recovery candidates in comments",
    "[incremental]")
{
    std::string const oversized = "[Event \"oversized\"]\n\n1. e4 {"
        + std::string(64, 'x') + "\n\n[Event \"fake\"]\n\n1. d4 *\n} *\n";
    for (bool following_game : {false, true}) {
        auto const source =
            oversized + (following_game ? "[Event \"real\"]\n\n*\n" : "");
        for (auto const chunk : {1U, 7U, 256U}) {
            CAPTURE(following_game, chunk);
            std::istringstream input {source};
            pgn::game_stream stream {input,
                                     {.input_buffer_bytes = chunk,
                                      .max_game_bytes = 64,
                                      .max_recovery_bytes = 256}};
            auto const items = collect(stream);
            REQUIRE(items.size() == (following_game ? 2U : 1U));
            REQUIRE_FALSE(items[0].ok);
            CHECK(items[0].code == pgn::parse_error::input_limit);
            if (following_game) {
                REQUIRE(items[1].ok);
                CHECK(items[1].event == "real");
                CHECK(items[1].byte_offset == oversized.size());
            }
        }
    }
}

TEST_CASE(
    "game_stream reports recovery_limit when recovery budget is exhausted",
    "[incremental]")
{
    // The oversized record has no plausible boundary within max_recovery_bytes,
    // so the stream terminates with one recovery_limit item at the exact byte,
    // line and column where the game budget ran out — and nothing after it.
    std::string const source =
        "[Event \"G1\"]\n[Result \"1-0\"]\n\n1. e4 1-0\n\n"
        "[Event \"Bad\"]\n[Result \"1-0\"]\n\n{ "
        + std::string(200, 'x') + "\n\n[Event \"too far\"]\n\n*\n";
    auto const bad = source.find("[Event \"Bad\"]");
    auto const limit_off = bad + 64;

    pgn::parse_options options;
    options.max_game_bytes = 64;
    options.max_recovery_bytes = 48;
    for (auto const chunk : {5U, 512U}) {
        CAPTURE(chunk);
        options.input_buffer_bytes = chunk;
        std::istringstream input {source};
        pgn::game_stream stream {input, options};
        auto items = collect(stream);
        REQUIRE(items.size() == 2);
        REQUIRE(items[0].ok);
        CHECK(items[0].event == "G1");
        REQUIRE_FALSE(items[1].ok);
        CHECK(items[1].code == pgn::parse_error::recovery_limit);
        CHECK(items[1].byte_offset == bad);
        CHECK(items[1].error_location.byte_offset == limit_off);
        CHECK(items[1].error_location.line == line_at(source, limit_off));
        CHECK(items[1].error_location.column == column_at(source, limit_off));
    }
}

TEST_CASE(
    "game_stream reports input_limit at record start for oversized EOF record",
    "[incremental]")
{
    // The oversized record runs to EOF with no boundary anywhere: the actual
    // issue (record exceeds max_game_bytes) is reported once at the record
    // start, not recovery_limit, because the recovery budget was not used up.
    std::string const source =
        "[Event \"G1\"]\n[Result \"1-0\"]\n\n1. e4 1-0\n\n"
        "[Event \"Bad\"]\n[Result \"1-0\"]\n\n{ "
        + std::string(80, 'x');
    auto const bad = source.find("[Event \"Bad\"]");

    pgn::parse_options options;
    options.max_game_bytes = 64;
    options.max_recovery_bytes = 512;
    options.input_buffer_bytes = 7;

    std::istringstream input {source};
    pgn::game_stream stream {input, options};
    auto items = collect(stream);
    REQUIRE(items.size() == 2);
    REQUIRE(items[0].ok);
    CHECK(items[0].event == "G1");
    REQUIRE_FALSE(items[1].ok);
    CHECK(items[1].code == pgn::parse_error::input_limit);
    CHECK(items[1].byte_offset == bad);
    CHECK(items[1].error_location.byte_offset == bad);
    CHECK(items[1].error_location.line == line_at(source, bad));
    CHECK(items[1].error_location.column == 1);
}

TEST_CASE("game_stream validates parse_options and prefailed streams",
          "[stream]")
{
    auto invalid = [&](pgn::parse_options options)
    {
        std::istringstream input {std::string {two_games_pgn}};
        pgn::game_stream stream {input, options};
        auto items = collect(stream);
        REQUIRE(items.size() == 1);
        REQUIRE_FALSE(items[0].ok);
        CHECK(items[0].code == pgn::parse_error::input_limit);
    };

    pgn::parse_options options;
    options.input_buffer_bytes = 0;
    invalid(options);

    options = {};
    options.max_game_bytes = 0;
    invalid(options);

    options = {};
    options.max_recovery_bytes = 0;
    invalid(options);

    options = {};
    options.max_game_bytes = std::numeric_limits<std::size_t>::max();
    options.max_recovery_bytes = 1;
    invalid(options);

    options = {};
    options.input_buffer_bytes =
        static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())
        + 1U;
    invalid(options);

    // A stream that already carries badbit reports io_error exactly once.
    std::istringstream bad_input {std::string {two_games_pgn}};
    bad_input.setstate(std::ios::badbit);
    pgn::game_stream bad_stream {bad_input, {}};
    auto bad_items = collect(bad_stream);
    REQUIRE(bad_items.size() == 1);
    REQUIRE_FALSE(bad_items[0].ok);
    CHECK(bad_items[0].code == pgn::parse_error::io_error);
    CHECK(bad_items[0].byte_offset == 0);

    // A non-EOF failure must not be mistaken for an empty archive.
    std::istringstream failed_input {std::string {two_games_pgn}};
    failed_input.setstate(std::ios::failbit);
    pgn::game_stream failed_stream {failed_input, {}};
    auto failed_items = collect(failed_stream);
    REQUIRE(failed_items.size() == 1);
    REQUIRE_FALSE(failed_items[0].ok);
    CHECK(failed_items[0].code == pgn::parse_error::io_error);
}

TEST_CASE("game_stream positions track exactly across many games",
          "[stream][incremental]")
{
    // Location tracking is incremental, so positions stay exact at scale in
    // both whole-buffer and chunked modes.
    constexpr std::size_t total = 2000;
    std::string source;
    std::vector<std::size_t> starts;
    source.reserve(total * 48);
    for (std::size_t i = 0; i != total; ++i) {
        starts.push_back(source.size());
        source += "[Event \"G";
        source += std::to_string(i);
        source += "\"]\n[Result \"1-0\"]\n\n1. e4 1-0\n\n";
    }

    pgn::game_stream from_string {std::string_view {source}};
    std::size_t index = 0;
    for (auto it = from_string.begin(); it != from_string.end(); ++it) {
        REQUIRE(it->has_value());
        CHECK(it.byte_offset() == starts[index]);
        CHECK(it->value().location.byte_offset == starts[index]);
        CHECK(it->value().location.line == 5 * index + 1);
        CHECK(it->value().location.column == 1);
        ++index;
    }
    CHECK(index == total);

    std::istringstream input {source};
    pgn::game_stream chunked {input, {.input_buffer_bytes = 97U}};
    index = 0;
    for (auto it = chunked.begin(); it != chunked.end(); ++it) {
        REQUIRE(it->has_value());
        CHECK(it.byte_offset() == starts[index]);
        CHECK(it->value().location.byte_offset == starts[index]);
        CHECK(it->value().location.line == 5 * index + 1);
        CHECK(it->value().location.column == 1);
        ++index;
    }
    CHECK(index == total);
}

TEST_CASE("incremental game_stream is chunk invariant", "[incremental]")
{
    constexpr std::string_view source =
        "[Event \"München\"]\n[Result \"1-0\"]\n\n"
        "1. e4 {split me} (1... -- $7) 1-0\n\n"
        "[Event \"two\"]\n[Result \"0-1\"]\n\n1. d4 0-1\n";
    std::vector<pgn::game> baseline;
    for (auto& value : pgn::game_stream {source}) {
        REQUIRE(value.has_value());
        baseline.push_back(std::move(*value));
    }
    for (std::size_t chunk = 1; chunk != 12; ++chunk) {
        std::istringstream input {std::string {source}};
        std::vector<pgn::game> games;
        for (auto& value :
             pgn::game_stream {input, {.input_buffer_bytes = chunk}})
        {
            REQUIRE(value.has_value());
            games.push_back(std::move(*value));
        }
        REQUIRE(games.size() == baseline.size());
        CHECK(games[0].tags[0].value == baseline[0].tags[0].value);
        CHECK(games[0].moves[0].comment == baseline[0].moves[0].comment);
        CHECK(games[0].moves[0].variations[0].moves[0].san == "--");
        CHECK(games[1].result == pgn::result::black);
    }
}

TEST_CASE("incremental game_stream recovers after malformed game",
          "[incremental]")
{
    std::istringstream input {std::string {three_games_bad_middle}};
    std::vector<tl::expected<pgn::game, pgn::parse_error>> values;
    for (auto& value : pgn::game_stream {input, {.input_buffer_bytes = 5U}})
        values.push_back(std::move(value));
    REQUIRE(values.size() == 3);
    REQUIRE(values[0].has_value());
    REQUIRE_FALSE(values[1].has_value());
    CHECK(values[1].error() == pgn::parse_error::syntax_error);
    CHECK(values[1].error().location.byte_offset > 0);
    REQUIRE(values[2].has_value());
    CHECK(values[2]->tags[0].value == "Good 2");
}

TEST_CASE("incremental game_stream reports limit positions", "[incremental]")
{
    constexpr std::string_view source =
        "[Event \"x\"]\n[Result \"*\"]\n\n1. e4 {too long} *\n";
    std::istringstream input {std::string {source}};
    pgn::parse_options options;
    options.input_buffer_bytes = 2;
    options.max_comment_bytes = 3;
    pgn::game_stream stream {input, options};
    auto it = stream.begin();
    REQUIRE(it != std::default_sentinel);
    REQUIRE_FALSE(it->has_value());
    CHECK(it->error() == pgn::parse_error::comment_limit);
    CHECK(it->error().location.byte_offset > source.find("{"));
    CHECK(it->error().location.line == 4);
}

TEST_CASE("incremental game_stream enforces structural limits", "[incremental]")
{
    auto check = [](std::string_view source,
                    pgn::parse_options options,
                    pgn::parse_error::code expected)
    {
        std::istringstream input {std::string {source}};
        pgn::game_stream stream {input, options};
        auto it = stream.begin();
        REQUIRE(it != stream.end());
        REQUIRE_FALSE(it->has_value());
        CHECK(it->error() == expected);
        CHECK(it->error().location.byte_offset < source.size());
    };

    auto options = pgn::parse_options {.input_buffer_bytes = 2U};
    options.max_tag_bytes = 1;
    check("[Event \"xx\"] [Result \"*\"] *",
          options,
          pgn::parse_error::tag_limit);

    options = {.input_buffer_bytes = 2U};
    options.max_token_bytes = 1;
    check("[Event \"x\"] [Result \"*\"] 1. e4 *",
          options,
          pgn::parse_error::token_limit);

    options = {.input_buffer_bytes = 2U};
    options.max_moves = 1;
    check("[Event \"x\"] [Result \"*\"] 1. e4 e5 *",
          options,
          pgn::parse_error::move_limit);

    options = {.input_buffer_bytes = 2U};
    options.max_variation_depth = 0;
    check("[Event \"x\"] [Result \"*\"] 1. e4 (1. d4) *",
          options,
          pgn::parse_error::variation_depth_limit);

    options = {.input_buffer_bytes = 2U};
    options.max_variations = 0;
    check("[Event \"x\"] [Result \"*\"] 1. e4 (1. d4) *",
          options,
          pgn::parse_error::variation_count_limit);

    options = {.input_buffer_bytes = 2U};
    options.max_game_bytes = 8;
    check("[Event \"x\"] [Result \"*\"] 1. e4 *",
          options,
          pgn::parse_error::input_limit);
}

TEST_CASE("game_stream recovers a valid game after an unclosed variation",
          "[stream][recovery]")
{
    constexpr std::string_view source =
        "[Event \"a\"]\n[Result \"*\"]\n\n1. e4 (1. d4 e5\n\n"
        "[Event \"b\"]\n[Result \"*\"]\n\n1. e4 *\n";
    auto const expected_error = pgn::parse_error {
        pgn::parse_error::syntax_error, pgn::source_location {43, 6, 1}};

    auto check = [&](pgn::game_stream stream)
    {
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& item : stream)
            items.push_back(item);
        REQUIRE(items.size() == 2);
        REQUIRE_FALSE(items[0].has_value());
        CHECK(items[0].error() == expected_error);
        REQUIRE(items[1].has_value());
        CHECK(items[1]->tags[0].value == "b");
        REQUIRE(items[1]->moves.size() == 1);
        CHECK(items[1]->moves[0].san == "e4");
    };

    check(pgn::game_stream {source});
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("chunk " << chunk);
        std::istringstream input {std::string {source}};
        check(pgn::game_stream {input, {.input_buffer_bytes = chunk}});
    }
}

TEST_CASE("game_stream recovers a valid game after an unclosed brace comment",
          "[stream][recovery]")
{
    // The malformed game is below max_game_bytes, so only the EOF-time
    // brace fallback can split it from the following game.
    std::string const source =
        "[Event \"a\"]\n[Result \"*\"]\n\n1. e4 {never closed\n\n"
        "[Event \"b\"]\n[Result \"*\"]\n\n1. e4 *\n";
    auto const b = source.find("[Event \"b\"]");

    auto check = [&](pgn::game_stream stream)
    {
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& item : stream)
            items.push_back(item);
        REQUIRE(items.size() == 2);
        REQUIRE_FALSE(items[0].has_value());
        CHECK(items[0].error().value == pgn::parse_error::syntax_error);
        CHECK(items[0].error().location.byte_offset == b);
        CHECK(items[0].error().location.line == line_at(source, b));
        CHECK(items[0].error().location.column == 1);
        REQUIRE(items[1].has_value());
        REQUIRE_FALSE(items[1]->tags.empty());
        CHECK(items[1]->tags.front().value == "b");
        CHECK(items[1]->location.byte_offset == b);
        CHECK(items[1]->location.line == line_at(source, b));
        CHECK(items[1]->location.column == 1);
        REQUIRE(items[1]->moves.size() == 1);
        CHECK(items[1]->moves[0].san == "e4");
    };

    check(pgn::game_stream {std::string_view {source}});
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("chunk " << chunk);
        std::istringstream input {source};
        check(pgn::game_stream {input, {.input_buffer_bytes = chunk}});
    }
}

TEST_CASE(
    "game_stream skips invalid brace fallback candidates before a valid tag "
    "pair",
    "[stream][recovery]")
{
    // Neither an invalid escape nor an unterminated tag pair may restart the
    // stream. The later [Site ...] deliberately proves that Event is not a
    // recovery requirement.
    std::string const source =
        "[Event \"a\"]\n[Result \"*\"]\n\n1. e4 {never closed\n\n"
        "[Event \"bad\\q\"]\n\n"
        "[Round \"missing closure\"\n\n"
        "[Site \"recovered\"]\n[Result \"*\"]\n\n1. d4 *\n";
    auto const recovered = source.find("[Site \"recovered\"]");

    auto check = [&](pgn::game_stream stream)
    {
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& item : stream)
            items.push_back(item);
        REQUIRE(items.size() == 2);
        REQUIRE_FALSE(items[0].has_value());
        CHECK(items[0].error().value == pgn::parse_error::syntax_error);
        CHECK(items[0].error().location.byte_offset == recovered);
        REQUIRE(items[1].has_value());
        REQUIRE(items[1]->tags.size() == 2);
        CHECK(items[1]->tags.front().key == "Site");
        CHECK(items[1]->tags.front().value == "recovered");
        CHECK(items[1]->location.byte_offset == recovered);
        REQUIRE(items[1]->moves.size() == 1);
        CHECK(items[1]->moves[0].san == "d4");
    };

    check(pgn::game_stream {std::string_view {source}});
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("chunk " << chunk);
        std::istringstream input {source};
        check(pgn::game_stream {input, {.input_buffer_bytes = chunk}});
    }
}

TEST_CASE(
    "game_stream does not restart an unclosed brace at invalid candidates",
    "[stream][recovery]")
{
    std::string const source =
        "[Event \"a\"]\n[Result \"*\"]\n\n1. e4 {never closed\n\n"
        "[Event \"bad\\q\"]\n\n"
        "[Round \"missing closure\"\n";

    auto check = [&](pgn::game_stream stream)
    {
        std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
        for (auto& item : stream)
            items.push_back(item);
        REQUIRE(items.size() == 1);
        REQUIRE_FALSE(items.front().has_value());
        CHECK(items.front().error().value == pgn::parse_error::syntax_error);
        CHECK(items.front().error().location.byte_offset == source.size());
    };

    check(pgn::game_stream {std::string_view {source}});
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("chunk " << chunk);
        std::istringstream input {source};
        check(pgn::game_stream {input, {.input_buffer_bytes = chunk}});
    }
}

TEST_CASE(
    "game_stream brace fallback resets UTF-8 continuation bounds per lead",
    "[stream][recovery]")
{
    // A rejected continuation byte after an ED or E0 lead must not leave the
    // narrowed bound (upper 0x9F or lower 0xA0) for a later two-byte lead.
    struct sample
    {
        std::string bad;  // malformed value in the rejected candidate
        std::string good;  // valid two-byte value in the recovered game
    };
    std::vector<sample> const samples {
        {"\xED\xA0\x80", "\xC3\xA9"},  // stale upper bound 0x9F vs 0xA9
        {"\xE0\x80\x80", "\xC3\x89"},  // stale lower bound 0xA0 vs 0x89
    };

    for (auto const& s : samples) {
        std::string const source =
            "[Event \"a\"]\n[Result \"*\"]\n\n1. e4 {never closed\n\n"
            "[Event \"" + s.bad + "\"]\n\n"
            "[Site \"" + s.good + "\"]\n[Result \"*\"]\n\n1. d4 *\n";
        auto const malformed = source.find(s.bad);
        auto const recovered = source.find("[Site ");

        auto check = [&](pgn::game_stream stream)
        {
            std::vector<tl::expected<pgn::game, pgn::parse_error>> items;
            for (auto& item : stream)
                items.push_back(item);
            REQUIRE(items.size() == 2);
            REQUIRE_FALSE(items[0].has_value());
            CHECK(items[0].error().value == pgn::parse_error::syntax_error);
            // The bad UTF-8 in the comment is diagnosed before its missing
            // brace.
            CHECK(items[0].error().location.byte_offset == malformed);
            CHECK(items[0].error().location.line == line_at(source, malformed));
            CHECK(items[0].error().location.column
                  == column_at(source, malformed));
            REQUIRE(items[1].has_value());
            REQUIRE(items[1]->tags.size() == 2);
            CHECK(items[1]->tags.front().key == "Site");
            CHECK(items[1]->tags.front().value == s.good);
            CHECK(items[1]->location.byte_offset == recovered);
            REQUIRE(items[1]->moves.size() == 1);
            CHECK(items[1]->moves[0].san == "d4");
        };

        check(pgn::game_stream {std::string_view {source}});
        for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
            INFO("chunk " << chunk);
            std::istringstream input {source};
            check(pgn::game_stream {input, {.input_buffer_bytes = chunk}});
        }
    }
}

TEST_CASE(
    "game_stream keeps a closed brace comment with tag-like content whole",
    "[stream][recovery]")
{
    std::string const source =
        "[Event \"a\"]\n[Result \"*\"]\n\n1. e4 {note\n\n[Event \"x\"]\n\n} "
        "*\n\n"
        "[Event \"b\"]\n[Result \"*\"]\n\n1. d4 *\n";

    auto check = [](pgn::game_stream stream)
    {
        auto it = stream.begin();
        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        auto const& game = it->value();
        REQUIRE_FALSE(game.tags.empty());
        CHECK(game.tags.front().value == "a");
        REQUIRE(game.moves.size() == 1);
        CHECK(game.moves.front().comment == "note\n\n[Event \"x\"]\n\n");
        ++it;
        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        REQUIRE_FALSE(it->value().tags.empty());
        CHECK(it->value().tags.front().value == "b");
        ++it;
        CHECK(it == stream.end());
    };
    check(pgn::game_stream {std::string_view {source}});
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("chunk " << chunk);
        std::istringstream input {source};
        check(pgn::game_stream {input, {.input_buffer_bytes = chunk}});
    }
}

TEST_CASE("game_stream keeps blank lines inside valid variations and comments",
          "[stream][recovery]")
{
    constexpr std::string_view source =
        "[Event \"a\"]\n[Result \"*\"]\n\n"
        "1. e4 (1. d4\n\n1... d5 {note\n\n[Event \"x\"]\n}) 1... e5 *\n\n"
        "[Event \"b\"]\n[Result \"*\"]\n\n1. c4 *\n";

    auto check = [&](pgn::game_stream stream)
    {
        std::vector<std::string> events;
        for (auto& item : stream) {
            REQUIRE(item.has_value());
            events.push_back(item->tags[0].value);
        }
        CHECK(events == std::vector<std::string> {"a", "b"});
    };
    check(pgn::game_stream {source});
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("chunk " << chunk);
        std::istringstream input {std::string {source}};
        check(pgn::game_stream {input, {.input_buffer_bytes = chunk}});
    }
}

namespace
{
// First item from game_stream over the string path and over the istream
// path at every chunk size, in that order.
std::vector<tl::expected<pgn::game, pgn::parse_error>> first_items_all_paths(
    std::string const& source)
{
    std::vector<tl::expected<pgn::game, pgn::parse_error>> out;
    for (auto& item : pgn::game_stream {std::string_view {source}}) {
        out.push_back(item);
        break;
    }
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        std::istringstream input {source};
        for (auto& item :
             pgn::game_stream {input, {.input_buffer_bytes = chunk}})
        {
            out.push_back(item);
            break;
        }
    }
    return out;
}
}  // namespace

TEST_CASE(
    "game_stream preserves valid UTF-8 in tags and comments across chunks",
    "[stream][utf8]")
{
    std::string const source =
        "[Event \"café \xE2\x82\xAC \xF0\x9F\x98\x80\"]\n[Result "
        "\"*\"]\n\n"
        "1. e4 {\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80} ; \xC3\xA9\n*\n";
    auto const items = first_items_all_paths(source);
    REQUIRE(items.size() == source.size() + 1);
    for (auto const& item : items) {
        REQUIRE(item.has_value());
        CHECK(item->tags[0].value == "café \xE2\x82\xAC \xF0\x9F\x98\x80");
        CHECK(item->moves[0].comment
              == "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80  \xC3\xA9");
    }
}

TEST_CASE("game_stream rejects malformed UTF-8 with a positioned syntax error",
          "[stream][utf8]")
{
    std::vector<std::string> const bad = {
        "\xC0\x80",  // overlong NUL
        "\xC1\xBF",  // overlong
        "\xE0\x80\x80",  // overlong 3-byte
        "\xF0\x80\x80\x80",  // overlong 4-byte
        "\xED\xA0\x80",  // surrogate U+D800
        "\xF4\x90\x80\x80",  // above U+10FFFF
        "\xF5\x80\x80\x80",  // invalid lead
        "\xE2\x82",  // truncated 3-byte
        "\xF0\x9F\x98",  // truncated 4-byte
        "\x80",  // stray continuation
    };
    for (auto const& seq : bad) {
        INFO("first byte " << static_cast<unsigned>(
                 static_cast<unsigned char>(seq[0]))
                           << ", length " << seq.size());

        // Tag value: error at the lead byte (offset 9, column 10).
        std::string const tag_src =
            "[Event \"a" + seq + "b\"]\n[Result \"*\"]\n\n1. e4 *\n";
        for (auto const& item : first_items_all_paths(tag_src)) {
            REQUIRE_FALSE(item.has_value());
            CHECK(item.error()
                  == pgn::parse_error {pgn::parse_error::syntax_error,
                                       pgn::source_location {9, 1, 10}});
        }
        CHECK_FALSE(pgn::parse_string(tag_src).has_value());

        // Brace and semicolon comments: error at the lead byte.
        std::string const head = "[Event \"x\"]\n\n1. e4 ";
        for (std::string const& comment :
             {"{a" + seq + "b}", ";a" + seq + "b\n"})
        {
            std::string const src = head + comment + " *\n";
            for (auto const& item : first_items_all_paths(src)) {
                REQUIRE_FALSE(item.has_value());
                CHECK(item.error()
                      == pgn::parse_error {
                          pgn::parse_error::syntax_error,
                          pgn::source_location {head.size() + 2, 3, 9}});
            }
        }
        CHECK_FALSE(
            pgn::parse_string(head + "{a" + seq + "b} *\n").has_value());
    }
}

TEST_CASE(
    "semicolon comments before termination marker and followed by another game",
    "[parser][import]")
{
    constexpr std::string_view k_pgn = R"pgn([Event "Semi1"]
[Site "A;B"]
[Result "1-0"]

; standalone comment with { and } before moves
1. e4 ; mid-movetext comment with " and {
e5 (1... c5 ; comment with ) inside variation
2. Nf3) ; pre-result comment with {
1-0

[Event "Semi2"]
[Result "0-1"]

1. d4 { ; semicolon inside brace must not hide close } d5 ; before result
0-1 ; trailing comment with {

[Event "Semi3"]
[Result "*"]

; comment before result-only termination
*

[Event "Semi4"]
[Result "1/2-1/2"]

1. c4 c5 ; comment right before draw marker
1/2-1/2 ; trailing without newline)pgn";

    SECTION("import_stream string_view")
    {
        std::vector<pgn::result> results;
        std::vector<std::size_t> move_counts;
        std::vector<std::string> events;
        std::string semi1_site;

        for (auto& eg : pgn::import_stream {k_pgn}) {
            REQUIRE(eg.has_value());
            results.push_back(eg->result);
            move_counts.push_back(eg->moves.size());
            for (auto const& tag : eg->tags) {
                if (tag.key == "Event")
                    events.emplace_back(tag.value);
                if (tag.key == "Site")
                    semi1_site = std::string {tag.value};
            }
        }

        REQUIRE(
            events
            == std::vector<std::string> {"Semi1", "Semi2", "Semi3", "Semi4"});
        CHECK(semi1_site == "A;B");
        CHECK(results
              == std::vector<pgn::result> {pgn::result::white,
                                           pgn::result::black,
                                           pgn::result::unknown,
                                           pgn::result::draw});
        CHECK(move_counts == std::vector<std::size_t> {2, 2, 0, 2});
    }

    SECTION("import_stream istream with small refill buffer")
    {
        std::istringstream input {std::string {k_pgn}};
        std::vector<pgn::result> results;
        std::vector<std::string> events;

        for (auto& eg : pgn::import_stream {input, 16U}) {
            REQUIRE(eg.has_value());
            results.push_back(eg->result);
            for (auto const& tag : eg->tags) {
                if (tag.key == "Event")
                    events.emplace_back(tag.value);
            }
        }

        REQUIRE(
            events
            == std::vector<std::string> {"Semi1", "Semi2", "Semi3", "Semi4"});
        CHECK(results
              == std::vector<pgn::result> {pgn::result::white,
                                           pgn::result::black,
                                           pgn::result::unknown,
                                           pgn::result::draw});
    }

    SECTION("parse_string and game_stream")
    {
        auto parsed = pgn::parse_string(k_pgn);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 4);
        CHECK((*parsed)[0].moves.size() == 2);
        CHECK((*parsed)[0].result == pgn::result::white);
        CHECK((*parsed)[1].moves.size() == 2);
        REQUIRE((*parsed)[1].moves[0].comment.has_value());
        CHECK((*parsed)[1].moves[0].comment->find("; semicolon inside brace")
              != std::string::npos);
        CHECK((*parsed)[1].result == pgn::result::black);
        CHECK((*parsed)[2].moves.empty());
        CHECK((*parsed)[2].result == pgn::result::unknown);
        CHECK((*parsed)[3].moves.size() == 2);
        CHECK((*parsed)[3].result == pgn::result::draw);

        std::vector<pgn::result> stream_results;
        for (auto& eg : pgn::game_stream {k_pgn}) {
            REQUIRE(eg.has_value());
            stream_results.push_back(eg->result);
        }
        CHECK(stream_results
              == std::vector<pgn::result> {pgn::result::white,
                                           pgn::result::black,
                                           pgn::result::unknown,
                                           pgn::result::draw});
    }
}

TEST_CASE("parse_string accepts line comments that end at end of input",
          "[parser]")
{
    for (std::string_view const tail : {"; no newline", "%no newline"}) {
        std::string const src =
            std::string {"[Event \"x\"]\n[Result \"*\"]\n\n1. e4 *\n"}
            + std::string {tail};
        auto parsed = pgn::parse_string(src);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 1);
        CHECK(parsed->front().moves.size() == 1);
    }
}

TEST_CASE("file-leading semicolon comments yield the same games everywhere",
          "[parser][import][stream]")
{
    constexpr std::string_view k_pgn =
        R"pgn(; banner at the very start of the file
[Event "a"]
[Result "1-0"]

1. e4 1-0
; banner between games with no blank line
[Event "b"]
[Result "0-1"]

1. d4 0-1
; trailing banner without newline)pgn";

    auto const first = k_pgn.find("[Event \"a\"]");
    auto const second = k_pgn.find("[Event \"b\"]");

    SECTION("parse_string and parse_file")
    {
        auto parsed = pgn::parse_string(k_pgn);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);
        CHECK((*parsed)[0].tags.at(0).value == "a");
        CHECK((*parsed)[0].result == pgn::result::white);
        CHECK((*parsed)[0].moves.size() == 1);
        CHECK((*parsed)[1].tags.at(0).value == "b");
        CHECK((*parsed)[1].result == pgn::result::black);

        scratch_pgn_file file {k_pgn};
        auto from_file = pgn::parse_file(file.path);
        REQUIRE(from_file.has_value());
        REQUIRE(from_file->size() == 2);
        CHECK((*from_file)[0].result == pgn::result::white);
        CHECK((*from_file)[1].tags.at(0).value == "b");
    }

    SECTION("import_stream from string_view and path")
    {
        auto const check = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK((*it)->tags.at(0).value == "a");
            CHECK((*it)->result == pgn::result::white);
            CHECK(it.byte_offset() == first);
            ++it;
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK((*it)->tags.at(0).value == "b");
            CHECK((*it)->result == pgn::result::black);
            CHECK(it.byte_offset() == second);
            ++it;
            CHECK(it == stream.end());
        };
        pgn::import_stream from_view {k_pgn};
        check(from_view);
        scratch_pgn_file file {k_pgn};
        pgn::import_stream from_file {file.path};
        check(from_file);
    }

    SECTION("import_stream from istream with a small refill buffer")
    {
        std::istringstream input {std::string {k_pgn}};
        pgn::import_stream stream {input, 16U};
        auto it = stream.begin();
        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        CHECK((*it)->tags.at(0).value == "a");
        ++it;
        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        CHECK((*it)->tags.at(0).value == "b");
        CHECK((*it)->result == pgn::result::black);
        ++it;
        CHECK(it == stream.end());
    }

    SECTION("game_stream placement and chunk invariance")
    {
        pgn::game_stream from_view {k_pgn};
        auto const want = collect(from_view);
        REQUIRE(want.size() == 2);
        REQUIRE(want[0].ok);
        CHECK(want[0].event == "a");
        CHECK(want[0].result == pgn::result::white);
        CHECK(want[0].byte_offset == first);
        REQUIRE(want[1].ok);
        CHECK(want[1].event == "b");
        CHECK(want[1].result == pgn::result::black);
        CHECK(want[1].byte_offset == second);

        // Banners inside a record stay attached as fidelity comments; the
        // file-leading banner is gap content, like a leading '%' escape.
        pgn::game_stream detail {k_pgn};
        std::vector<pgn::game> games;
        for (auto& item : detail) {
            REQUIRE(item.has_value());
            games.push_back(std::move(*item));
        }
        REQUIRE(games.size() == 2);
        REQUIRE(games[0].trailing_comments.size() == 1);
        CHECK(games[0].trailing_comments[0].text
              == " banner between games with no blank line");
        REQUIRE(games[1].trailing_comments.size() == 1);
        CHECK(games[1].trailing_comments[0].text
              == " trailing banner without newline");
        CHECK(games[1].leading_comments.empty());

        for (std::size_t chunk = 1; chunk <= k_pgn.size(); ++chunk) {
            INFO("chunk " << chunk);
            std::istringstream input {std::string {k_pgn}};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            auto items = collect(chunked);
            REQUIRE(items.size() == want.size());
            for (std::size_t i = 0; i != items.size(); ++i)
                check_same_sig(items[i], want[i]);
        }
    }

    SECTION("CRLF line endings")
    {
        std::string const crlf =
            "; banner\r\n"
            "[Event \"a\"]\r\n[Result \"1-0\"]\r\n\r\n"
            "1. e4 1-0\r\n"
            "; between games\r\n"
            "[Event \"b\"]\r\n[Result \"0-1\"]\r\n\r\n"
            "1. d4 0-1\r\n"
            "; trailing\r\n";
        auto parsed = pgn::parse_string(crlf);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);

        std::size_t count = 0;
        for (auto& item : pgn::import_stream {std::string_view {crlf}}) {
            REQUIRE(item.has_value());
            ++count;
        }
        REQUIRE(count == 2);

        std::istringstream input {crlf};
        count = 0;
        for (auto& item : pgn::import_stream {input, 13U}) {
            REQUIRE(item.has_value());
            ++count;
        }
        REQUIRE(count == 2);

        count = 0;
        for (auto& item : pgn::game_stream {std::string_view {crlf}}) {
            REQUIRE(item.has_value());
            ++count;
        }
        REQUIRE(count == 2);
    }

    SECTION("percent escape banner behaves the same")
    {
        constexpr std::string_view percent_pgn =
            "% banner\n"
            "[Event \"a\"]\n[Result \"1-0\"]\n\n1. e4 1-0\n"
            "% between games\n"
            "[Event \"b\"]\n[Result \"0-1\"]\n\n1. d4 0-1\n";
        auto parsed = pgn::parse_string(percent_pgn);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);

        std::size_t count = 0;
        for (auto& item : pgn::import_stream {percent_pgn}) {
            REQUIRE(item.has_value());
            ++count;
        }
        REQUIRE(count == 2);

        std::istringstream input {std::string {percent_pgn}};
        count = 0;
        for (auto& item : pgn::import_stream {input, 7U}) {
            REQUIRE(item.has_value());
            ++count;
        }
        REQUIRE(count == 2);

        count = 0;
        for (auto& item : pgn::game_stream {percent_pgn}) {
            REQUIRE(item.has_value());
            ++count;
        }
        REQUIRE(count == 2);
    }
}

TEST_CASE("semicolon comments between tag pairs parse in every profile",
          "[parser][import][stream]")
{
    constexpr std::string_view k_pgn = R"pgn([Event "b1"]
; note between the tag pairs
[Site "s"] ; note on a tag line
[Result "*"]

1. e4 *
)pgn";

    SECTION("parse_string")
    {
        auto parsed = pgn::parse_string(k_pgn);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 1);
        auto const& game = parsed->front();
        REQUIRE(game.tags.size() == 3);
        CHECK(game.tags.at(0).value == "b1");
        CHECK(game.tags.at(1).key == "Site");
        CHECK(game.tags.at(1).value == "s");
        CHECK(game.tags.at(2).key == "Result");
        CHECK(game.result == pgn::result::unknown);
        REQUIRE(game.moves.size() == 1);
    }

    SECTION("game_stream")
    {
        pgn::game_stream stream {k_pgn};
        auto it = stream.begin();
        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        auto const& game = it->value();
        REQUIRE(game.tags.size() == 3);
        CHECK(game.tags.at(1).value == "s");
        CHECK(game.result == pgn::result::unknown);
        REQUIRE(game.moves.size() == 1);
        // Unlike '{...}' — which is not accepted between tag pairs, where
        // it ends the tag loop and the next tag pair fails — ';' stays
        // inside the tag loop as a leading comment.
        REQUIRE(game.leading_comments.size() == 2);
        CHECK(game.leading_comments[0].text == " note between the tag pairs");
        CHECK(game.leading_comments[1].text == " note on a tag line");
        ++it;
        CHECK(it == stream.end());
    }

    SECTION("import_stream")
    {
        auto const check = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            REQUIRE((*it)->tags.size() == 3);
            CHECK((*it)->tags.at(0).value == "b1");
            CHECK((*it)->tags.at(1).value == "s");
            CHECK((*it)->result == pgn::result::unknown);
            ++it;
            CHECK(it == stream.end());
        };
        pgn::import_stream from_view {k_pgn};
        check(from_view);
        scratch_pgn_file file {k_pgn};
        pgn::import_stream from_file {file.path};
        check(from_file);
        std::istringstream input {std::string {k_pgn}};
        pgn::import_stream chunked {input, 16U};
        check(chunked);
    }
}

TEST_CASE("streams keep a lone game preceded by semicolon comments",
          "[import][stream]")
{
    // A banner ahead of the only record reaches the EOF gate without any
    // framing boundary; it used to end the archive before the game.
    constexpr std::string_view source =
        "; banner line\n"
        "; second banner line\n"
        "[Event \"only\"]\n"
        "[Result \"*\"]\n\n"
        "1. e4 *\n";

    auto parsed = pgn::parse_string(source);
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->size() == 1);
    CHECK(parsed->front().tags.at(0).value == "only");

    auto const check = [&](auto& stream)
    {
        std::size_t count = 0;
        for (auto& item : stream) {
            REQUIRE(item.has_value());
            CHECK(item->tags.at(0).value == "only");
            CHECK(item->result == pgn::result::unknown);
            REQUIRE(item->moves.size() == 1);
            ++count;
        }
        REQUIRE(count == 1);
    };

    pgn::import_stream imported {source};
    check(imported);
    scratch_pgn_file file {source};
    pgn::import_stream from_file {file.path};
    check(from_file);
    pgn::game_stream fidelity {source};
    check(fidelity);

    // Every refill pattern must survive the leading gap.
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("import chunk " << chunk);
        std::istringstream input {std::string {source}};
        pgn::import_stream chunked {input, chunk};
        check(chunked);
    }
    for (std::size_t chunk = 1; chunk <= source.size(); ++chunk) {
        INFO("stream chunk " << chunk);
        std::istringstream input {std::string {source}};
        pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
        check(chunked);
    }
}

TEST_CASE("bare-CR semicolon comments end at the carriage return",
          "[parser][import][stream]")
{
    // A ';' note in a file with bare-CR line endings used to run on to the
    // next LF, swallowing whole lines — tag pairs, moves, whole games.
    constexpr std::string_view k_cr =
        "; banner\r"
        "[Event \"a\"]\n[Result \"1-0\"]\n\n"
        "1. e4 ; note\r"
        "1-0\n"
        "; between\r"
        "[Event \"b\"]\n[Result \"0-1\"]\n\n"
        "1. d4 0-1\n"
        "; trailing\r";
    auto const first = k_cr.find("[Event \"a\"]");
    auto const second = k_cr.find("[Event \"b\"]");

    SECTION("review repro: a leading banner over a lone game")
    {
        constexpr std::string_view lone =
            "; banner\r[Event \"only\"]\n[Result \"*\"]\n\n1. e4 *\n";
        auto parsed = pgn::parse_string(lone);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 1);
        REQUIRE(parsed->front().tags.size() == 2);
        CHECK(parsed->front().tags.at(0).value == "only");

        auto const check_lone = [&](auto& stream)
        {
            std::size_t count = 0;
            for (auto& item : stream) {
                REQUIRE(item.has_value());
                REQUIRE(item->tags.size() == 2);
                CHECK(item->tags.at(0).value == "only");
                ++count;
            }
            REQUIRE(count == 1);
        };
        pgn::import_stream imported {lone};
        check_lone(imported);
        pgn::game_stream fidelity {lone};
        check_lone(fidelity);
    }

    SECTION("parse_string and parse_file keep both games whole")
    {
        auto parsed = pgn::parse_string(k_cr);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);
        REQUIRE((*parsed)[0].tags.size() == 2);
        CHECK((*parsed)[0].tags.at(0).value == "a");
        CHECK((*parsed)[0].result == pgn::result::white);
        // The eager grammar skips ';' notes as whitespace; what must
        // survive is the game around them, not the note text.
        REQUIRE((*parsed)[0].moves.size() == 1);
        REQUIRE((*parsed)[1].tags.size() == 2);
        CHECK((*parsed)[1].tags.at(0).value == "b");
        CHECK((*parsed)[1].result == pgn::result::black);

        scratch_pgn_file file {k_cr};
        auto from_file = pgn::parse_file(file.path);
        REQUIRE(from_file.has_value());
        REQUIRE(from_file->size() == 2);
        CHECK((*from_file)[1].tags.at(0).value == "b");
    }

    SECTION("import_stream keeps every tag of both games")
    {
        auto const check = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            REQUIRE((*it)->tags.size() == 2);
            CHECK((*it)->tags.at(0).value == "a");
            CHECK((*it)->result == pgn::result::white);
            CHECK(it.byte_offset() == first);
            ++it;
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            REQUIRE((*it)->tags.size() == 2);
            CHECK((*it)->tags.at(0).value == "b");
            CHECK((*it)->result == pgn::result::black);
            CHECK(it.byte_offset() == second);
            ++it;
            CHECK(it == stream.end());
        };
        pgn::import_stream from_view {k_cr};
        check(from_view);
        scratch_pgn_file file {k_cr};
        pgn::import_stream from_file {file.path};
        check(from_file);
        for (std::size_t chunk = 1; chunk <= k_cr.size(); ++chunk) {
            INFO("import chunk " << chunk);
            std::istringstream input {std::string {k_cr}};
            pgn::import_stream chunked {input, chunk};
            check(chunked);
        }
    }

    SECTION("game_stream keeps whole games and comment text")
    {
        pgn::game_stream from_view {k_cr};
        auto want = collect(from_view);
        REQUIRE(want.size() == 2);
        REQUIRE(want[0].ok);
        CHECK(want[0].event == "a");
        CHECK(want[0].result == pgn::result::white);
        CHECK(want[0].byte_offset == first);
        REQUIRE(want[1].ok);
        CHECK(want[1].event == "b");
        CHECK(want[1].result == pgn::result::black);
        CHECK(want[1].byte_offset == second);

        pgn::game_stream detail {k_cr};
        std::vector<pgn::game> games;
        for (auto& item : detail) {
            REQUIRE(item.has_value());
            games.push_back(std::move(*item));
        }
        REQUIRE(games.size() == 2);
        CHECK(games[0].leading_comments.empty());  // the banner was gap
        REQUIRE(games[0].moves.size() == 1);
        CHECK(games[0].moves[0].comment == " note");
        REQUIRE(games[0].trailing_comments.size() == 1);
        CHECK(games[0].trailing_comments[0].text == " between");
        CHECK(games[1].leading_comments.empty());
        REQUIRE(games[1].moves.size() == 1);
        CHECK(games[1].moves[0].san == "d4");
        REQUIRE(games[1].trailing_comments.size() == 1);
        CHECK(games[1].trailing_comments[0].text == " trailing");

        for (std::size_t chunk = 1; chunk <= k_cr.size(); ++chunk) {
            INFO("stream chunk " << chunk);
            std::istringstream input {std::string {k_cr}};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            auto items = collect(chunked);
            REQUIRE(items.size() == want.size());
            for (std::size_t i = 0; i != items.size(); ++i)
                check_same_sig(items[i], want[i]);
        }
        for (std::size_t chunk = 1; chunk <= k_cr.size(); ++chunk) {
            INFO("stream comment chunk " << chunk);
            std::istringstream input {std::string {k_cr}};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            std::vector<pgn::game> chunk_games;
            for (auto& item : chunked) {
                REQUIRE(item.has_value());
                chunk_games.push_back(std::move(*item));
            }
            REQUIRE(chunk_games.size() == 2);
            CHECK(chunk_games[0].moves[0].comment == " note");
            CHECK(chunk_games[0].trailing_comments[0].text == " between");
            CHECK(chunk_games[1].trailing_comments[0].text == " trailing");
        }
    }
}

TEST_CASE("CRLF semicolon comments stay CR-free across profiles and chunks",
          "[parser][import][stream]")
{
    // Sweeping every refill size splits some CR from its LF mid-comment and
    // lands comment terminators on chunk edges.
    constexpr std::string_view k_crlf =
        "[Event \"x\"]\r\n[Result \"*\"]\r\n\r\n"
        "1. e4 ; king's pawn\r\n"
        "1...e5 *\r\n"
        "; trailing\r\n";

    SECTION("parse_string")
    {
        // The eager grammar skips ';' notes as whitespace, so only the
        // game shape is observable here; comment text is a game_stream
        // concern, asserted in the section below.
        auto parsed = pgn::parse_string(k_crlf);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 1);
        auto const& game = parsed->front();
        REQUIRE(game.moves.size() == 2);
        CHECK(game.moves[0].san == "e4");
        CHECK(game.result == pgn::result::unknown);
    }

    SECTION("game_stream under every chunk size")
    {
        pgn::game_stream from_view {k_crlf};
        std::vector<pgn::game> games;
        for (auto& item : from_view) {
            REQUIRE(item.has_value());
            games.push_back(std::move(*item));
        }
        REQUIRE(games.size() == 1);
        CHECK(games[0].moves[0].comment == " king's pawn");
        CHECK(games[0].trailing_comments[0].text == " trailing");

        for (std::size_t chunk = 1; chunk <= k_crlf.size(); ++chunk) {
            INFO("stream chunk " << chunk);
            std::istringstream input {std::string {k_crlf}};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            std::vector<pgn::game> chunk_games;
            for (auto& item : chunked) {
                REQUIRE(item.has_value());
                chunk_games.push_back(std::move(*item));
            }
            REQUIRE(chunk_games.size() == 1);
            CHECK(chunk_games[0].moves[0].comment == " king's pawn");
            CHECK(chunk_games[0].trailing_comments[0].text == " trailing");
        }
    }

    SECTION("import_stream under every chunk size")
    {
        auto const check = [&](pgn::import_stream& stream)
        {
            std::size_t count = 0;
            for (auto& item : stream) {
                REQUIRE(item.has_value());
                REQUIRE(item->tags.at(0).value == "x");
                REQUIRE(item->result == pgn::result::unknown);
                REQUIRE(item->moves.size() == 2);
                ++count;
            }
            REQUIRE(count == 1);
        };
        pgn::import_stream from_view {k_crlf};
        check(from_view);
        scratch_pgn_file file {k_crlf};
        pgn::import_stream from_file {file.path};
        check(from_file);
        for (std::size_t chunk = 1; chunk <= k_crlf.size(); ++chunk) {
            INFO("import chunk " << chunk);
            std::istringstream input {std::string {k_crlf}};
            pgn::import_stream chunked {input, chunk};
            check(chunked);
        }
    }

    SECTION("a trailing note without its terminator at EOF")
    {
        auto const base = std::string {
            "[Event \"x\"]\r\n[Result \"*\"]\r\n"
            "\r\n1. e4 ; king's pawn\r\n1...e5 "
            "*\r\n"};
        for (auto const tail : {std::string_view {"; trailing"},
                                std::string_view {"; trailing\r"},
                                std::string_view {"; trailing\r\n"}})
        {
            auto const src = base + std::string {tail};
            CAPTURE(tail);

            auto parsed = pgn::parse_string(src);
            REQUIRE(parsed.has_value());
            REQUIRE(parsed->size() == 1);

            pgn::game_stream fidelity {std::string_view {src}};
            std::size_t count = 0;
            for (auto& item : fidelity) {
                REQUIRE(item.has_value());
                REQUIRE(item->trailing_comments.size() == 1);
                CHECK(item->trailing_comments[0].text == " trailing");
                ++count;
            }
            REQUIRE(count == 1);

            count = 0;
            for (auto& item : pgn::import_stream {std::string_view {src}}) {
                REQUIRE(item.has_value());
                ++count;
            }
            REQUIRE(count == 1);
        }
    }
}

TEST_CASE("percent escape lines start after any line ending",
          "[parser][import][stream]")
{
    // Review repro: a '%' line whose line ending is a bare CR.  game_stream
    // accepted '%' only right after an LF, so it glued the escape line into
    // the preceding game's movetext and lost that game to a syntax error,
    // while eager and import moved on.  A '%' escape line now behaves like
    // a ';' note everywhere: it starts at column one after any line ending
    // and ends at the next one, so both games come out complete in every
    // profile, whatever ending the file uses.
    auto const make = [](std::string_view ending)
    {
        return "[Event \"a\"]\n[Result \"1-0\"]\n\n1. e4 1-0"
            + std::string {ending} + "% esc" + std::string {ending}
        + "[Event \"b\"]\n[Result \"0-1\"]\n\n1. e5 0-1\n";
    };

    for (auto const ending : {std::string_view {"\n"},
                              std::string_view {"\r\n"},
                              std::string_view {"\r"}})
    {
        auto const src = make(ending);
        auto const game_b = src.find("[Event \"b\"]");
        CAPTURE(ending);

        auto const check_game_b = [&](auto const& tags)
        {
            REQUIRE(tags.size() == 2);
            CHECK(tags[0].key == "Event");
            CHECK(tags[0].value == "b");
            CHECK(tags[1].key == "Result");
            CHECK(tags[1].value == "0-1");
        };

        auto parsed = pgn::parse_string(src);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);
        CHECK((*parsed)[0].tags.at(0).value == "a");
        CHECK((*parsed)[0].result == pgn::result::white);
        REQUIRE((*parsed)[0].moves.size() == 1);
        CHECK((*parsed)[1].result == pgn::result::black);
        REQUIRE((*parsed)[1].moves.size() == 1);
        CHECK((*parsed)[1].moves.at(0).san == "e5");
        check_game_b((*parsed)[1].tags);

        scratch_pgn_file file {src};
        auto from_file = pgn::parse_file(file.path);
        REQUIRE(from_file.has_value());
        REQUIRE(from_file->size() == 2);
        check_game_b((*from_file)[1].tags);

        auto const check_import = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK(it.byte_offset() == 0);
            REQUIRE((*it)->tags.size() == 2);
            CHECK((*it)->tags.at(0).value == "a");
            CHECK((*it)->result == pgn::result::white);
            REQUIRE((*it)->moves.size() == 1);
            CHECK((*it)->moves.at(0).san == "e4");
            ++it;
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK(it.byte_offset() == game_b);
            check_game_b((*it)->tags);
            CHECK((*it)->result == pgn::result::black);
            REQUIRE((*it)->moves.size() == 1);
            CHECK((*it)->moves.at(0).san == "e5");
            ++it;
            CHECK(it == stream.end());
        };
        pgn::import_stream imported {std::string_view {src}};
        check_import(imported);
        scratch_pgn_file ifile {src};
        pgn::import_stream import_file {ifile.path};
        check_import(import_file);
        for (std::size_t chunk = 1; chunk <= src.size(); ++chunk) {
            INFO("import chunk " << chunk);
            std::istringstream input {src};
            pgn::import_stream chunked {input, chunk};
            check_import(chunked);
        }

        pgn::game_stream fidelity {std::string_view {src}};
        auto want = collect(fidelity);
        REQUIRE(want.size() == 2);
        REQUIRE(want[0].ok);
        CHECK(want[0].event == "a");
        CHECK(want[0].result == pgn::result::white);
        CHECK(want[0].byte_offset == 0);
        CHECK(want[0].game_location.line == 1);
        CHECK(want[0].game_location.column == 1);
        REQUIRE(want[1].ok);
        CHECK(want[1].result == pgn::result::black);
        CHECK(want[1].byte_offset == game_b);
        CHECK(want[1].game_location.line == line_at_any(src, game_b));
        CHECK(want[1].game_location.column == column_at_any(src, game_b));
        CHECK(want[1].event == "b");

        {
            pgn::game_stream detail {std::string_view {src}};
            std::vector<pgn::game> games;
            for (auto& item : detail) {
                REQUIRE(item.has_value());
                games.push_back(std::move(*item));
            }
            REQUIRE(games.size() == 2);
            REQUIRE(games[0].moves.size() == 1);
            CHECK(games[0].moves.at(0).san == "e4");
            REQUIRE(games[1].moves.size() == 1);
            CHECK(games[1].moves.at(0).san == "e5");
            check_game_b(games[1].tags);
        }

        for (std::size_t chunk = 1; chunk <= src.size(); ++chunk) {
            INFO("stream chunk " << chunk);
            std::istringstream input {src};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            auto items = collect(chunked);
            REQUIRE(items.size() == want.size());
            for (std::size_t i = 0; i != items.size(); ++i)
                check_same_sig(items[i], want[i]);
        }
    }

    // A '%' line at EOF without its terminator stays a tail escape line of
    // the last game instead of junk movetext — with or without the CR.
    auto const base =
        std::string {"[Event \"x\"]\r[Result \"*\"]\r\r1. e4 *\r"};
    for (auto const tail : {std::string_view {"% note"},
                            std::string_view {"% note\r"},
                            std::string_view {"% note\r\n"}})
    {
        auto const src = base + std::string {tail};
        CAPTURE(tail);

        auto parsed = pgn::parse_string(src);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 1);
        CHECK(parsed->front().moves.size() == 1);

        pgn::game_stream fidelity {std::string_view {src}};
        auto items = collect(fidelity);
        REQUIRE(items.size() == 1);
        REQUIRE(items[0].ok);
        CHECK(items[0].event == "x");
        CHECK(items[0].byte_offset == 0);

        std::size_t count = 0;
        for (auto& item : pgn::import_stream {std::string_view {src}}) {
            REQUIRE(item.has_value());
            CHECK(item->moves.size() == 1);
            ++count;
        }
        REQUIRE(count == 1);

        for (auto const chunk : {1U, 5U}) {
            INFO("eof tail chunk " << chunk);
            std::istringstream input {src};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            auto chunked_items = collect(chunked);
            REQUIRE(chunked_items.size() == 1);
            check_same_sig(chunked_items[0], items[0]);
        }
    }
}

TEST_CASE("game_stream keeps column one across bare-CR record boundaries",
          "[parser][import][stream]")
{
    // A pure-CR file with '%' lines in every position: between the games,
    // inside game B's movetext, and as a tail after its result.  Game B
    // also starts directly after game A's '\r'-ended movetext line.  All
    // of it needs the line/column bookkeeping and the framing to treat a
    // bare CR as a full line ending; without it game B started mid-column,
    // its '%' lines were rejected as junk, and an escape line ran on to
    // the next LF, swallowing the record that followed.
    constexpr std::string_view k_pure_cr =
        "[Event \"a\"]\n[Result \"1-0\"]\n\n1. e4 1-0\r% esc a\r"
        "[Event \"b\"]\r[Result \"0-1\"]\r\r1. e5\r%clk 0:01\r0-1\r"
        "% tail note\r";
    auto const b = k_pure_cr.find("[Event \"b\"]");

    SECTION("both games parse complete in every profile")
    {
        auto parsed = pgn::parse_string(k_pure_cr);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);
        CHECK((*parsed)[0].result == pgn::result::white);
        REQUIRE((*parsed)[1].tags.size() == 2);
        CHECK((*parsed)[1].tags.at(0).key == "Event");
        CHECK((*parsed)[1].tags.at(0).value == "b");
        CHECK((*parsed)[1].tags.at(1).key == "Result");
        CHECK((*parsed)[1].tags.at(1).value == "0-1");
        CHECK((*parsed)[1].result == pgn::result::black);
        REQUIRE((*parsed)[1].moves.size() == 1);
        CHECK((*parsed)[1].moves.at(0).san == "e5");

        auto const check_import = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK(it.byte_offset() == 0);
            CHECK((*it)->tags.at(0).value == "a");
            CHECK((*it)->result == pgn::result::white);
            ++it;
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK(it.byte_offset() == b);
            REQUIRE((*it)->tags.size() == 2);
            CHECK((*it)->tags.at(0).key == "Event");
            CHECK((*it)->tags.at(0).value == "b");
            CHECK((*it)->tags.at(1).key == "Result");
            CHECK((*it)->tags.at(1).value == "0-1");
            CHECK((*it)->result == pgn::result::black);
            REQUIRE((*it)->moves.size() == 1);
            CHECK((*it)->moves.at(0).san == "e5");
            ++it;
            CHECK(it == stream.end());
        };
        pgn::import_stream imported {k_pure_cr};
        check_import(imported);
        for (std::size_t chunk = 1; chunk <= k_pure_cr.size(); ++chunk) {
            INFO("import chunk " << chunk);
            std::istringstream input {std::string {k_pure_cr}};
            pgn::import_stream chunked {input, chunk};
            check_import(chunked);
        }

        pgn::game_stream fidelity {k_pure_cr};
        auto want = collect(fidelity);
        REQUIRE(want.size() == 2);
        REQUIRE(want[0].ok);
        CHECK(want[0].event == "a");
        CHECK(want[0].result == pgn::result::white);
        CHECK(want[0].byte_offset == 0);
        REQUIRE(want[1].ok);
        CHECK(want[1].event == "b");
        CHECK(want[1].result == pgn::result::black);
        CHECK(want[1].byte_offset == b);
        CHECK(want[1].game_location.line == line_at_any(k_pure_cr, b));
        CHECK(want[1].game_location.column == column_at_any(k_pure_cr, b));

        {
            pgn::game_stream detail {k_pure_cr};
            std::vector<pgn::game> games;
            for (auto& item : detail) {
                REQUIRE(item.has_value());
                games.push_back(std::move(*item));
            }
            REQUIRE(games.size() == 2);
            REQUIRE(games[1].tags.size() == 2);
            CHECK(games[1].tags.at(0).key == "Event");
            CHECK(games[1].tags.at(0).value == "b");
            CHECK(games[1].tags.at(1).key == "Result");
            CHECK(games[1].tags.at(1).value == "0-1");
            REQUIRE(games[1].moves.size() == 1);
            CHECK(games[1].moves.at(0).san == "e5");
        }

        for (std::size_t chunk = 1; chunk <= k_pure_cr.size(); ++chunk) {
            INFO("stream chunk " << chunk);
            std::istringstream input {std::string {k_pure_cr}};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            auto items = collect(chunked);
            REQUIRE(items.size() == want.size());
            for (std::size_t i = 0; i != items.size(); ++i)
                check_same_sig(items[i], want[i]);
        }
    }

    SECTION("a mid-line '%' stays junk under CR endings")
    {
        // The fix must not make '%' lenient: only a line start counts, and
        // under CR endings a line start still means directly after a '\r'.
        constexpr std::string_view junk =
            "[Event \"x\"]\r[Result \"*\"]\r\r1. e4 % mid\r*\r";
        pgn::game_stream stream {junk};
        auto items = collect(stream);
        REQUIRE(items.size() == 1);
        REQUIRE_FALSE(items[0].ok);
        CHECK(items[0].code == pgn::parse_error::syntax_error);
    }
}

TEST_CASE("LF and CRLF percent lines keep framing across chunk boundaries",
          "[parser][import][stream]")
{
    // The bare-CR fix shares code paths with the LF and CRLF framing; this
    // pins that their behavior is unchanged: a '%' line inside the
    // movetext, one in the inter-game gap, and the boundaries around them,
    // under every refill size.
    constexpr std::string_view k_lf =
        "[Event \"x\"]\n[Result \"*\"]\n\n"
        "1. e4\n%clk 0:01:30\n2. Nf3 *\n"
        "\n"
        "% gap escape\n"
        "[Event \"y\"]\n[Result \"1-0\"]\n\n1. d4 1-0\n";
    std::string crlf;
    for (char c : k_lf)
        (c == '\n' ? (crlf += '\r', crlf += '\n') : (crlf += c));

    for (auto const src : {std::string_view {k_lf}, std::string_view {crlf}}) {
        CAPTURE(src);

        auto parsed = pgn::parse_string(src);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);
        REQUIRE((*parsed)[0].moves.size() == 2);
        CHECK((*parsed)[0].moves.at(1).san == "Nf3");
        CHECK((*parsed)[0].result == pgn::result::unknown);
        CHECK((*parsed)[1].result == pgn::result::white);

        auto const check_import = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK((*it)->tags.at(0).value == "x");
            REQUIRE((*it)->moves.size() == 2);
            CHECK((*it)->moves.at(1).san == "Nf3");
            ++it;
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK((*it)->tags.at(0).value == "y");
            CHECK((*it)->result == pgn::result::white);
            ++it;
            CHECK(it == stream.end());
        };
        pgn::import_stream imported {src};
        check_import(imported);
        for (std::size_t chunk = 1; chunk <= src.size(); ++chunk) {
            INFO("import chunk " << chunk);
            std::istringstream input {std::string {src}};
            pgn::import_stream chunked {input, chunk};
            check_import(chunked);
        }

        pgn::game_stream fidelity {std::string_view {src}};
        auto want = collect(fidelity);
        REQUIRE(want.size() == 2);
        REQUIRE(want[0].ok);
        CHECK(want[0].event == "x");
        CHECK(want[0].result == pgn::result::unknown);
        REQUIRE(want[1].ok);
        CHECK(want[1].event == "y");
        CHECK(want[1].result == pgn::result::white);

        for (std::size_t chunk = 1; chunk <= src.size(); ++chunk) {
            INFO("stream chunk " << chunk);
            std::istringstream input {std::string {src}};
            pgn::game_stream chunked {input, {.input_buffer_bytes = chunk}};
            auto items = collect(chunked);
            REQUIRE(items.size() == want.size());
            for (std::size_t i = 0; i != items.size(); ++i)
                check_same_sig(items[i], want[i]);
        }
    }
}

TEST_CASE("oversized-record recovery locations count bare-CR lines",
          "[incremental][stream]")
{
    // recovery_limit reports where the game byte budget ran out; with
    // bare-CR endings that position's line and column must count '\r' as a
    // line ending, exactly like the record start locations do.
    std::string const source =
        "[Event \"G1\"]\r[Result \"1-0\"]\r\r1. e4 1-0\r"
        "[Event \"Bad\"]\r[Result \"1-0\"]\r\r1. e4 "
        + std::string(90, 'x') + "\r";

    pgn::parse_options options;
    options.max_game_bytes = 64;
    options.max_recovery_bytes = 16;
    auto const bad = source.find("[Event \"Bad\"]");
    auto const limit_off = bad + options.max_game_bytes;

    for (auto const chunk : {1U, 7U, 512U}) {
        CAPTURE(chunk);
        options.input_buffer_bytes = chunk;
        std::istringstream input {source};
        pgn::game_stream stream {input, options};
        auto items = collect(stream);
        REQUIRE(items.size() == 2);
        REQUIRE(items[0].ok);
        CHECK(items[0].event == "G1");
        CHECK(items[0].result == pgn::result::white);
        REQUIRE_FALSE(items[1].ok);
        CHECK(items[1].code == pgn::parse_error::recovery_limit);
        CHECK(items[1].byte_offset == bad);
        CHECK(items[1].error_location.byte_offset == limit_off);
        CHECK(items[1].error_location.line == line_at_any(source, limit_off));
        CHECK(items[1].error_location.column
              == column_at_any(source, limit_off));
    }
}

TEST_CASE("semicolons inside strings and brace comments stay literal",
          "[parser][import][stream]")
{
    constexpr std::string_view k_semi =
        "[Event \"a;b\"]\n[Site \"{;}\"]\n[Result \"1-0\"]\n\n"
        "1. e4 { ; brace ; text } 1-0\n\n"
        "[Event \"c;d\"]\n[Result \"0-1\"]\n\n1. d4 0-1\n";

    SECTION("parse_string and parse_file")
    {
        auto parsed = pgn::parse_string(k_semi);
        REQUIRE(parsed.has_value());
        REQUIRE(parsed->size() == 2);
        CHECK((*parsed)[0].tags.at(0).value == "a;b");
        CHECK((*parsed)[0].tags.at(1).value == "{;}");
        CHECK((*parsed)[0].moves[0].comment == " ; brace ; text ");
        CHECK((*parsed)[1].tags.at(0).value == "c;d");

        scratch_pgn_file file {k_semi};
        auto from_file = pgn::parse_file(file.path);
        REQUIRE(from_file.has_value());
        REQUIRE(from_file->size() == 2);
        CHECK((*from_file)[0].tags.at(1).value == "{;}");
    }

    SECTION("game_stream")
    {
        pgn::game_stream stream {k_semi};
        std::vector<pgn::game> games;
        for (auto& item : stream) {
            REQUIRE(item.has_value());
            games.push_back(std::move(*item));
        }
        REQUIRE(games.size() == 2);
        CHECK(games[0].tags.at(0).value == "a;b");
        CHECK(games[0].tags.at(1).value == "{;}");
        CHECK(games[0].moves[0].comment == " ; brace ; text ");
        CHECK(games[1].tags.at(0).value == "c;d");
        CHECK(games[1].result == pgn::result::black);
    }

    SECTION("import_stream keeps raw tag bytes under every chunk size")
    {
        auto const check = [&](pgn::import_stream& stream)
        {
            auto it = stream.begin();
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK((*it)->tags.at(0).value == "a;b");
            CHECK((*it)->tags.at(1).value == "{;}");
            REQUIRE((*it)->moves.size() == 1);
            ++it;
            REQUIRE(it != stream.end());
            REQUIRE(it->has_value());
            CHECK((*it)->tags.at(0).value == "c;d");
            ++it;
            CHECK(it == stream.end());
        };
        pgn::import_stream from_view {k_semi};
        check(from_view);
        scratch_pgn_file file {k_semi};
        pgn::import_stream from_file {file.path};
        check(from_file);
        for (std::size_t chunk = 1; chunk <= k_semi.size(); ++chunk) {
            INFO("import chunk " << chunk);
            std::istringstream input {std::string {k_semi}};
            pgn::import_stream chunked {input, chunk};
            check(chunked);
        }
    }
}

TEST_CASE("semicolon comment lines at EOF end cleanly everywhere",
          "[parser][import][stream]")
{
    SECTION("comment-only input holds no game")
    {
        for (auto const src : {std::string_view {"; only a comment"},
                               std::string_view {"; only a comment\r"},
                               std::string_view {"; one\r; two"}})
        {
            CAPTURE(src);
            // The grammar's file rule is an optional game list, so a
            // comment-only input eagerly parses to zero games.
            auto parsed = pgn::parse_string(src);
            REQUIRE(parsed.has_value());
            CHECK(parsed->empty());

            pgn::game_stream fidelity {src};
            CHECK(collect(fidelity).empty());

            std::size_t count = 0;
            for (auto& item : pgn::import_stream {src}) {
                (void)item;
                ++count;
            }
            CHECK(count == 0);
        }
    }

    SECTION("a trailing note after the last game, at EOF")
    {
        auto const base = std::string {
            "[Event \"x\"]\n[Result \"*\"]\n\n"
            "1. e4 *\n"};
        for (auto const tail : {std::string_view {"; eof note"},
                                std::string_view {"; eof note\r"},
                                std::string_view {"; eof note\r\n"}})
        {
            auto const src = base + std::string {tail};
            CAPTURE(tail);

            auto parsed = pgn::parse_string(src);
            REQUIRE(parsed.has_value());
            REQUIRE(parsed->size() == 1);

            pgn::game_stream fidelity {std::string_view {src}};
            std::size_t count = 0;
            for (auto& item : fidelity) {
                REQUIRE(item.has_value());
                REQUIRE(item->trailing_comments.size() == 1);
                CHECK(item->trailing_comments[0].text == " eof note");
                ++count;
            }
            REQUIRE(count == 1);

            count = 0;
            for (auto& item : pgn::import_stream {std::string_view {src}}) {
                REQUIRE(item.has_value());
                ++count;
            }
            REQUIRE(count == 1);
        }
    }
}

TEST_CASE("brace comment between tag pairs is not accepted there",
          "[parser][import][stream]")
{
    // Only ';' is accepted between tag pairs; the parser's tag-loop comment
    // says the same.  A '{...}' there ends the tag loop and the next tag
    // pair fails, on both parsers — pinned here so a future "fix" does not
    // quietly change that contract.
    constexpr std::string_view k_pgn =
        "[Event \"b1\"]\n{ note }\n[Site \"s\"]\n[Result \"*\"]\n\n1. e4 *\n";

    CHECK_FALSE(pgn::parse_string(k_pgn).has_value());

    pgn::game_stream games {k_pgn};
    auto items = collect(games);
    REQUIRE(items.size() == 1);
    REQUIRE_FALSE(items[0].ok);
    CHECK(items[0].code == pgn::parse_error::syntax_error);

    pgn::import_stream imported {k_pgn};
    auto it = imported.begin();
    REQUIRE(it != imported.end());
    REQUIRE_FALSE(it->has_value());
    CHECK(it->error() == pgn::parse_error::syntax_error);
    ++it;
    CHECK(it == imported.end());
}

TEST_CASE("import_stream surfaces leading junk instead of dropping the archive",
          "[import]")
{
    constexpr std::string_view source =
        "junk where the first game should start\n\n"
        "[Event \"G1\"]\n[Result \"1-0\"]\n\n1. e4 1-0\n\n"
        "[Event \"G2\"]\n[Result \"0-1\"]\n\n1. d4 0-1\n";

    // Eager parsing is all-or-nothing: the whole input is rejected.
    CHECK_FALSE(pgn::parse_string(source).has_value());

    auto const check = [&](pgn::import_stream& stream)
    {
        auto it = stream.begin();
        REQUIRE(it != stream.end());
        REQUIRE_FALSE(it->has_value());
        CHECK(it->error() == pgn::parse_error::syntax_error);
        ++it;
        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        CHECK((*it)->tags.at(0).value == "G1");
        CHECK((*it)->result == pgn::result::white);
        ++it;
        REQUIRE(it != stream.end());
        REQUIRE(it->has_value());
        CHECK((*it)->tags.at(0).value == "G2");
        CHECK((*it)->result == pgn::result::black);
        ++it;
        CHECK(it == stream.end());
    };

    pgn::import_stream from_view {source};
    check(from_view);
    scratch_pgn_file file {source};
    pgn::import_stream from_file {file.path};
    check(from_file);
    std::istringstream input {std::string {source}};
    pgn::import_stream chunked {input, 7U};
    check(chunked);

    // game_stream has always framed this way; the import overloads agree.
    pgn::game_stream games {source};
    auto items = collect(games);
    REQUIRE(items.size() == 3);
    REQUIRE_FALSE(items[0].ok);
    CHECK(items[0].code == pgn::parse_error::syntax_error);
    REQUIRE(items[1].ok);
    CHECK(items[1].event == "G1");
    REQUIRE(items[2].ok);
    CHECK(items[2].event == "G2");
}

TEST_CASE("100K synthetic games parsed under 10 seconds", "[.][throughput]")
{
    static constexpr int num_games = 100'000;
    auto const pgn = generate_synthetic_pgn(num_games);

    auto const start = std::chrono::steady_clock::now();

    int count = 0;
    int errors = 0;
    for (auto& eg : pgn::game_stream {std::string_view {pgn}}) {
        if (eg.has_value())
            ++count;
        else
            ++errors;
    }

    auto const elapsed = std::chrono::steady_clock::now() - start;
    auto const seconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
        / 1000.0;

    INFO("Parsed " << count << " games in " << seconds << " s");
    CHECK(errors == 0);
    CHECK(count == num_games);
    CHECK(seconds < 10.0);
}
