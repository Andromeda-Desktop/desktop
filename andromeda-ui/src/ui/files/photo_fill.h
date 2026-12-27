#pragma once

#include "ui/files/photo_edit.h"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Something taken out of a photo, and what stands in its place: pieces from the rest of the same photo, fitted to each
// other and to the rim (rulebook 9.19). Everything runs on this computer, and nothing is made up that the photo has not.
// The search for the pieces is PatchMatch (Barnes, Shechtman, Finkelstein, Goldman 2009) from coarse to fine, as Wexler,
// Shechtman and Irani fill a hole with it (2007). Pure functions on plain buffers; a large hole takes a second or two.
namespace photo_fill {

  // Pixels of the untouched photo that go: a rectangle of it, and in it 1 for each of them.
  struct Hole {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> in;
  };
  // What a mask covers, and a little around it, so that nothing of its rim stays.
  [[nodiscard]] Hole holeOf(const photo_edit::Mask& mask, photo_edit::Size photo);
  // The hole with what still hangs from it before a plain ground, like a wire or a blurred rim: an outline misses these, and
  // they would stay in the sky. Only what ends close by, so no line that goes on and nothing that stands beside it.
  [[nodiscard]] Hole withLooseEnds(Hole hole, const std::uint8_t* rgba, photo_edit::Size photo, std::span<const photo_edit::PatchPtr> patches);
  // The same place again, for another try.
  [[nodiscard]] Hole holeOf(const photo_edit::Patch& patch);

  // The hole filled from the photo with these patches on it. Another attempt looks elsewhere in the photo. None when the
  // hole is empty or leaves too little of the photo to fill it from.
  [[nodiscard]] photo_edit::PatchPtr fill(const std::uint8_t* rgba, photo_edit::Size photo, std::span<const photo_edit::PatchPtr> patches,
                                          const Hole& hole, int attempt);

  // Where a patch lies, as a mask of its photo.
  [[nodiscard]] photo_edit::Mask maskOf(const photo_edit::Patch& patch, photo_edit::Size photo);

} // namespace photo_fill
