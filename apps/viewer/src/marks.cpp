#include "marks.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace viewer {

  const HighlightColor& highlightColor(std::string_view name) {
    const auto it = std::ranges::find(kHighlightColors, name, &HighlightColor::name);
    return it != kHighlightColors.end() ? *it : kHighlightColors.front();
  }

  const HighlightColor* highlightColor(std::uint32_t rgb) {
    const auto it = std::ranges::find(kHighlightColors, rgb, &HighlightColor::rgb);
    return it != kHighlightColors.end() ? &*it : nullptr;
  }

  std::vector<Mark> readMarks(std::span<const std::uint8_t> bytes, std::size_t count) {
    static_assert(sizeof(Mark) == sizeof(RectF) + 3 * sizeof(std::uint32_t)); // the record as the helper writes it
    if (count == 0 || count > bytes.size() / sizeof(Mark)) {
      return {};
    }
    std::vector<Mark> out(count);
    std::memcpy(out.data(), bytes.data(), count * sizeof(Mark));
    return out;
  }

  const Mark* markAt(const std::vector<Mark>& marks, float x, float y) {
    const auto size = [](const Mark& m) { return (m.area.x1 - m.area.x0) * (m.area.y1 - m.area.y0); };
    const Mark* found = nullptr;
    for (const Mark& mark : marks) {
      const RectF& a = mark.area;
      if (x >= a.x0 && x <= a.x1 && y >= a.y0 && y <= a.y1 && (found == nullptr || size(mark) <= size(*found))) {
        found = &mark;
      }
    }
    return found;
  }

  std::size_t forgetRemoved(std::vector<Edit>& edits, std::size_t depth) {
    const auto end = edits.begin() + static_cast<std::ptrdiff_t>(std::min(depth, edits.size()));
    std::set<std::uint32_t> gone;
    for (auto it = edits.begin(); it != end; ++it) {
      if (it->change == Edit::Change::Remove) {
        gone.insert(it->id);
      }
    }
    const auto kept = std::remove_if(edits.begin(), end, [&](const Edit& e) { return gone.contains(e.id); });
    const auto left = static_cast<std::size_t>(kept - edits.begin());
    edits.erase(kept, end);
    return left;
  }

} // namespace viewer
