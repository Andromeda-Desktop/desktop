#include "output/held_planes.h"

#include <algorithm>

namespace andromeda {

  std::vector<HeldPlane> heldPicture(std::vector<HeldPlane> planes, int modeWidth, int modeHeight) {
    const wlr_box screen{.x = 0, .y = 0, .width = modeWidth, .height = modeHeight};
    const auto covers = [&screen](const HeldPlane& plane) { return wlr_box_equal(&plane.box, &screen); };
    std::erase_if(planes, [&screen](const HeldPlane& plane) {
      wlr_box shown{};
      return plane.cursor || !wlr_box_intersection(&shown, &plane.box, &screen);
    });
    if (std::ranges::none_of(planes, covers)) {
      return {};
    }
    // Stable: a driver without zpos lists its planes from the lowest up.
    std::ranges::stable_sort(planes, {}, &HeldPlane::zpos);
    const auto hides = [&covers](const HeldPlane& plane) { return plane.opaque && covers(plane); };
    const auto top = std::find_if(planes.rbegin(), planes.rend(), hides);
    if (top != planes.rend()) {
      planes.erase(planes.begin(), top.base() - 1);
    }
    return planes;
  }

} // namespace andromeda
