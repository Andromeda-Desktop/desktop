// What the compositor looks for in the program file of a Chromium: its version, and the base::Feature of its finger
// scrolling, here off by default.
#include <cstdint>

struct Feature {
  const char* name;
  std::uint32_t enabled;
};

extern const char* const kStandInProduct;
extern const Feature kStandInFeature;
[[gnu::used]] const char* const kStandInProduct = "Chrome/156.0.8000.0";
[[gnu::used]] const Feature kStandInFeature = {"WaylandUnscaledTouchpadScrolling", 0};
