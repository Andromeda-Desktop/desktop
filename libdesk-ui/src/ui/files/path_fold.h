#pragma once

#include <cstddef>
#include <vector>

// Which parts of a clickable path show in a given width: the last ones that fit, behind a "…" button for the rest. The
// current folder always shows; alone it ellipsizes.
namespace path_fold {
  // `parts` are the widths of the path's parts, `chevron` the width between two of them, `more` the "…" button's.
  // Returns the index of the first part that shows; 0 = the whole path fits.
  [[nodiscard]] inline std::size_t firstShown(const std::vector<float>& parts, float chevron, float more, float available) {
    if (parts.empty()) {
      return 0;
    }
    float total = 0.0F;
    for (const float part : parts) {
      total += part;
    }
    total += chevron * static_cast<float>(parts.size() - 1);
    if (total <= available) {
      return 0;
    }
    total += more + chevron; // "…" and the chevron after it; each dropped part takes one chevron with it
    for (std::size_t first = 1; first < parts.size(); ++first) {
      total -= parts[first - 1] + chevron;
      if (total <= available) {
        return first;
      }
    }
    return parts.size() - 1;
  }
} // namespace path_fold
