#pragma once

// Internal: byte-based source position arithmetic shared by the reader and the
// tree builder.

#include <algorithm>
#include <string_view>

#include "pgnlib/reader.hpp"

namespace pgn::detail
{

// Position after the bytes `v`, which start at position `p`.  A BOM at offset 0
// takes its offsets and no columns (a proper prefix of it, cut by a window end,
// likewise).
inline auto advance(position p, std::string_view v) -> position
{
    constexpr std::string_view bom {"\xEF\xBB\xBF"};
    if (v.empty())
        return p;
    if (p.offset == 0) {
        if (v.starts_with(bom)) {
            p.offset += bom.size();
            v.remove_prefix(bom.size());
        } else if (v.size() < bom.size() && bom.starts_with(v)) {
            p.offset += v.size();
            return p;
        }
    }
    p.offset += v.size();
    auto const nl =
        static_cast<std::size_t>(std::count(v.begin(), v.end(), '\n'));
    if (nl == 0) {
        p.column += v.size();
        return p;
    }
    p.line += nl;
    p.column = v.size() - v.rfind('\n');
    return p;
}

}  // namespace pgn::detail
