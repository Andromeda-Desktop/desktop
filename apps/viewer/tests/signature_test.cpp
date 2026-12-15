#include "annotations.h"

#include <cstdlib>
#include <filesystem>

int main() {
  using namespace viewer::annot;
  char dir[] = "/tmp/andromeda-signature-XXXXXX";
  if (!mkdtemp(dir) || setenv("XDG_DATA_HOME", dir, 1) != 0) {
    return 1;
  }
  const std::vector<Stroke> strokes{{{8, 24}, {24, 8}, {40, 24}}};
  const auto preview = drawSignature(strokes, 48, 32);
  const auto png = saveSignature(strokes, 48, 32) ? loadSignature() : std::nullopt;
  std::filesystem::remove_all(dir);
  if (!png || png->width != 48 || png->height != 32 || preview.pixels != png->pixels) {
    return 1;
  }
  // Neither midpoint is an input event: dots alone leave both transparent.
  return preview.pixels[(16 * 48 + 16) * 4 + 3] && preview.pixels[(16 * 48 + 32) * 4 + 3] ? 0 : 1;
}
