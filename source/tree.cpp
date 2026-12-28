#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pgnlib/tree.hpp"

#include "position.hpp"

namespace pgn
{
namespace
{

// Source locations of event offsets.  Events come in source order except for
// the trivia inside a tag pair, which precedes its pair.  A cursor serves the
// forward queries; the first query that goes back builds an index of the line
// breaks once, which then answers every query in logarithmic time (a unit never
// starts with a byte-order mark, so a column is plain arithmetic).
class locator
{
  public:
    explicit locator(unit const& u)
        : u_(&u)
        , pos_(u.begin)
    {
    }
    auto at(std::uint32_t rel) -> source_location
    {
        if (indexed_)
            return indexed(rel);
        if (rel < off_) {
            index();
            return indexed(rel);
        }
        pos_ = detail::advance(pos_, u_->bytes.substr(off_, rel - off_));
        off_ = rel;
        return {pos_.offset, pos_.line, pos_.column};
    }

  private:
    void index()
    {
        for (auto i = u_->bytes.find('\n'); i != std::string_view::npos;
             i = u_->bytes.find('\n', i + 1))
            breaks_.push_back(i);
        indexed_ = true;
    }
    auto indexed(std::size_t rel) const -> source_location
    {
        // lines begun before `rel`: the breaks at offsets below it
        auto const lines = static_cast<std::size_t>(
            std::ranges::lower_bound(breaks_, rel) - breaks_.begin());
        auto const& b = u_->begin;
        return {b.offset + rel,
                b.line + lines,
                lines == 0 ? b.column + rel : rel - breaks_[lines - 1]};
    }

    unit const* u_;
    std::size_t off_ = 0;
    position pos_;
    bool indexed_ = false;
    std::vector<std::size_t> breaks_;
};

struct builder
{
    unit const& u;
    std::span<event const> ev;
    std::size_t i = 0;
    locator loc;

    explicit builder(unit const& source)
        : u(source)
        , ev(source.events)
        , loc(source)
    {
    }

    [[nodiscard]] auto text(event const& e) const -> std::string_view
    {
        return u.bytes.substr(e.begin, e.end - e.begin);
    }

    auto error_at(build_error::code c, event const& e) -> build_error
    {
        return {c, loc.at(e.begin)};
    }

    // {text} without the braces, or ;text without the semicolon.
    auto make_comment(event const& e) -> comment
    {
        auto t = text(e);
        t.remove_prefix(1);
        if (e.kind == token::cmt)
            t.remove_suffix(1);
        return comment {std::string {t}, loc.at(e.begin)};
    }

    static void add_comment(move_node& move, comment const& c)
    {
        move.annotations.push_back(
            {annotation_kind::comment, c.text, {}, 0, c.location});
        if (move.comment)
            *move.comment += " " + c.text;
        else
            move.comment = c.text;
    }

    // [Key "value"]: the events are tag, key, val.  Only \" and \\ are escapes
    // (the grammar rejects every other backslash).
    auto make_tag() -> tag
    {
        auto const& t = ev[i];
        auto const key = text(ev[i + 1]);
        auto raw = text(ev[i + 2]);
        raw.remove_prefix(1);
        raw.remove_suffix(1);
        std::string value;
        value.reserve(raw.size());
        for (std::size_t k = 0; k != raw.size(); ++k) {
            if (raw[k] == '\\' && k + 1 != raw.size())
                ++k;
            value.push_back(raw[k]);
        }
        auto where = loc.at(t.begin);
        i += 3;
        return tag {std::string {key}, std::move(value), where};
    }

    // The events of one line of play, up to its `)` or, for the main line, its
    // result.  The grammar balances parentheses and ends a game with exactly
    // one result.
    auto sequence(std::vector<move_node>& seq,
                  std::vector<comment>& leading,
                  std::optional<result>& res,
                  std::vector<comment>* trailing) -> std::optional<build_error>
    {
        std::uint32_t next_number = 0;
        event const* number_ev = nullptr;
        while (i != ev.size()) {
            auto const& e = ev[i];
            switch (e.kind) {
                case token::esc:
                    ++i;
                    break;
                case token::cmt:
                case token::semi: {
                    auto c = make_comment(e);
                    if (seq.empty())
                        leading.push_back(std::move(c));
                    else
                        add_comment(seq.back(), c);
                    ++i;
                    break;
                }
                case token::num:
                    // A bare run of periods has value 0 and starts with '.'; a
                    // number, an explicit zero included, starts with a digit.
                    if (text(e).front() != '.') {
                        next_number = e.value;
                        number_ev = &e;
                    }
                    ++i;
                    break;
                case token::san: {
                    // A glued `1.e4` is located at its `1`.
                    auto const glued =
                        number_ev != nullptr && number_ev->end == e.begin;
                    auto where = loc.at(glued ? number_ev->begin : e.begin);
                    seq.push_back({static_cast<int>(next_number),
                                   std::string {text(e)},
                                   std::nullopt,
                                   {},
                                   {},
                                   {},
                                   where});
                    next_number = 0;
                    number_ev = nullptr;
                    ++i;
                    break;
                }
                case token::nag: {
                    if (seq.empty())
                        return error_at(build_error::orphan_nag, e);
                    auto where = loc.at(e.begin);
                    auto const n = static_cast<int>(e.value);
                    seq.back().nags.push_back({n});
                    seq.back().annotations.push_back(
                        {annotation_kind::nag, {}, {n}, 0, where});
                    ++i;
                    break;
                }
                case token::open: {
                    if (seq.empty())
                        return error_at(build_error::orphan_variation, e);
                    auto where = loc.at(e.begin);
                    ++i;
                    std::vector<move_node> child;
                    std::vector<comment> child_leading;
                    std::optional<result> ignored;
                    if (auto failure =
                            sequence(child, child_leading, ignored, nullptr))
                        return failure;
                    auto& node = seq.back();
                    node.variations.push_back(
                        {std::move(child), std::move(child_leading)});
                    node.annotations.push_back({annotation_kind::variation,
                                                {},
                                                {},
                                                node.variations.size() - 1,
                                                where});
                    break;
                }
                case token::close:
                    ++i;
                    return std::nullopt;
                case token::res: {
                    static constexpr result by_value[] = {result::white,
                                                          result::black,
                                                          result::draw,
                                                          result::unknown};
                    res = by_value[e.value];
                    ++i;
                    for (; i != ev.size(); ++i) {  // what follows the result:
                                                   // comments and escapes
                        if (ev[i].kind == token::esc)
                            continue;
                        if (trailing != nullptr)
                            trailing->push_back(make_comment(ev[i]));
                    }
                    return std::nullopt;
                }
                case token::tag:
                case token::key:
                case token::val:
                    ++i;
                    break;  // handled before the movetext; cannot occur here
            }
        }
        return std::nullopt;
    }
};

}  // namespace

auto build_game(unit const& u) -> tl::expected<game, build_error>
{
    if (u.kind != unit_kind::game)
        return tl::unexpected(
            build_error {build_error::not_a_game,
                         {u.begin.offset, u.begin.line, u.begin.column}});
    if (u.events_truncated)
        return tl::unexpected(
            build_error {build_error::events_truncated,
                         {u.begin.offset, u.begin.line, u.begin.column}});
    builder b {u};
    game g;
    g.location = {u.begin.offset, u.begin.line, u.begin.column};
    // The tag section: tags and trivia up to the first movetext token.
    for (; b.i != b.ev.size();) {
        auto const& e = b.ev[b.i];
        if (e.kind == token::tag)
            g.tags.push_back(b.make_tag());
        else if (e.kind == token::cmt || e.kind == token::semi) {
            g.leading_comments.push_back(b.make_comment(e));
            ++b.i;
        } else if (e.kind == token::esc)
            ++b.i;
        else
            break;
    }
    std::optional<result> res;
    if (auto failure =
            b.sequence(g.moves, g.leading_comments, res, &g.trailing_comments))
        return tl::unexpected(*failure);
    g.result = res.value_or(result::unknown);
    return g;
}

}  // namespace pgn
