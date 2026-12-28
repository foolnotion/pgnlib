// Memory regression of the tree builder.  It lives in its own executable
// because it replaces the global allocation functions to measure the peak, and
// it is built only against a static pgnlib: a shared library may allocate
// through its own runtime and escape the replacement.  Each test also checks
// that the interception took place, so a measurement of nothing cannot pass.

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "pgnlib/tree.hpp"

#include <catch2/catch_test_macros.hpp>

#include "pgnlib/reader.hpp"

namespace
{

// Live bytes and their peak since the last `reset_peak`.  Each block carries
// its size in a header that keeps the user pointer 16-byte aligned.
constexpr std::size_t header = 16;
std::atomic<std::size_t> live {0};
std::atomic<std::size_t> peak {0};

void reset_peak()
{
    peak = live.load();
}

// What `build_game` adds: the peak above the bytes live before it, and the
// bytes still live after it (the tree).
struct measured
{
    tl::expected<pgn::game, pgn::build_error> tree;
    std::size_t used;
    std::size_t retained;
};

auto measure(pgn::unit const& u) -> measured
{
    reset_peak();
    auto const before = live.load();
    auto tree = pgn::build_game(u);
    return {std::move(tree), peak.load() - before, live.load() - before};
}

// The cost of building `count` comments of the text "c" into one vector with
// the same growth as the tree's: what the comments alone take on this standard
// library, including any bookkeeping it allocates per string (the iterator
// debugging of MSVC allocates a proxy for each `std::string`, even an empty or
// small one).
struct control
{
    std::size_t used;
    std::size_t retained;
    std::size_t block;  // bytes of the final capacity
};

auto build_control(std::size_t count) -> control
{
    reset_peak();
    auto const before = live.load();
    std::vector<pgn::comment> comments;
    for (std::size_t i = 0; i != count; ++i)
        comments.push_back(pgn::comment {std::string {"c"}, {}});
    return {peak.load() - before,
            live.load() - before,
            comments.capacity() * sizeof(pgn::comment)};
}

}  // namespace

void* operator new(std::size_t n)
{
    auto* p = static_cast<char*>(std::malloc(n + header));
    if (p == nullptr)
        throw std::bad_alloc {};
    std::memcpy(p, &n, sizeof n);
    auto const now = live.fetch_add(n) + n;
    auto seen = peak.load();
    while (now > seen && !peak.compare_exchange_weak(seen, now)) {}
    return p + header;
}

void operator delete(void* ptr) noexcept
{
    if (ptr == nullptr)
        return;
    auto* p = static_cast<char*>(ptr) - header;
    std::size_t n = 0;
    std::memcpy(&n, p, sizeof n);
    live -= n;
    std::free(p);
}

void operator delete(void* ptr, std::size_t) noexcept
{
    operator delete(ptr);
}

TEST_CASE(
    "tree: scratch memory follows the events, not the line breaks of the unit",
    "[tree][memory]")
{
    // One in-tag comment makes the builder locate the tag behind a later
    // position; four million line breaks must not cost memory per break.
    constexpr std::size_t lines = 4U << 20;
    auto const text =
        "[A {c} \"x\"]" + std::string(lines, '\n') + "e4 *{after}";
    pgn::stream_options options;
    options.max_events = 7;  // cmt, tag, key, val, san, res, cmt
    pgn::record_stream rs(pgn::make_source(text), options);
    auto step = rs.next();
    auto const* u = std::get_if<pgn::unit>(&step);
    REQUIRE(u != nullptr);
    REQUIRE(u->events.size() == 7);

    auto const m = measure(*u);
    REQUIRE(m.tree.has_value());
    auto const& g = *m.tree;
    // The vector of tags is a block of the tree: the library's allocations are
    // seen, so a small peak is a measurement and not a blind spot.
    REQUIRE(g.tags.size() == 1);
    REQUIRE(m.retained >= g.tags.capacity() * sizeof(pgn::tag));
    CHECK(m.used < (64U << 10));  // 32 MiB and more when indexed per line break
    CHECK(g.tags[0].location.line == 1);
    CHECK(g.tags[0].location.column == 1);
    REQUIRE(g.leading_comments.size() == 1);
    CHECK(g.leading_comments[0].location.byte_offset == 3);
    CHECK(g.leading_comments[0].location.column == 4);
    REQUIRE(g.moves.size() == 1);
    CHECK(g.moves[0].location.line == lines + 1);
    CHECK(g.moves[0].location.column == 1);
    CHECK(g.moves[0].location.byte_offset == 11 + lines);
    REQUIRE(g.trailing_comments.size() == 1);
    CHECK(g.trailing_comments[0].location.line == lines + 1);
    CHECK(g.trailing_comments[0].location.column == 5);
}

TEST_CASE(
    "tree: a unit with many events and no backward query needs no scratch "
    "beyond its tree",
    "[tree][memory]")
{
    // Every event is located in source order.  The tree holds the comments in
    // one vector; a locator that kept a record per event would hold a second
    // block of the same order of size next to it.
    // One past a power of two: a vector that doubles has just grown, so the
    // peak of the tree and that of any scratch of the same order coincide.
    constexpr std::size_t comments = (std::size_t {1} << 19) + 1;
    std::string text = "[Event \"G\"]\n";
    text.reserve(text.size() + comments * 4 + 16);
    for (std::size_t i = 0; i != comments; ++i)
        text += "{c}\n";
    text += "1. e4 *";
    pgn::stream_options options;
    options.max_events = comments + 8;
    pgn::record_stream rs(pgn::make_source(text), options);
    auto step = rs.next();
    auto const* u = std::get_if<pgn::unit>(&step);
    REQUIRE(u != nullptr);
    REQUIRE(u->events.size() == comments + 6);  // tag, key, val, n, san, res

    // What the comments alone cost, measured on this standard library; the
    // control is gone before the tree is built.
    auto const alone = build_control(comments);
    REQUIRE(alone.retained >= alone.block);

    auto const m = measure(*u);
    REQUIRE(m.tree.has_value());
    auto const& g = *m.tree;
    REQUIRE(g.leading_comments.size() == comments);
    REQUIRE(g.moves.size() == 1);
    CHECK(g.moves[0].location.line == comments + 2);
    // The comments are a block of the tree, so the library's allocations are
    // seen: a failed interception retains nothing and stops here.
    auto const block = g.leading_comments.capacity() * sizeof(pgn::comment);
    REQUIRE(m.retained >= block);
    // The tree's own growth, string bookkeeping included, is the control's.
    // Whatever the locator holds beyond it is scratch: a record per event of
    // the former checkpoint locator adds tens of MiB here.
    INFO("peak " << m.used << " bytes, comments alone " << alone.used
                 << " bytes, tree block " << block << " bytes");
    CHECK(m.used <= alone.used + (64U << 10));
}
