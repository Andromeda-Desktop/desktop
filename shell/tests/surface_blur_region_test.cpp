#include "tests/test_check.h"
#include "tests/test_main.h"
#include "wayland/surface.h"

TEST_MAIN(surface_blur_region) {
  TEST_CHECK(!Surface::regionIntersectsBounds({InputRect{8, -39, 3056, 35}}, 3072, 49));

  TEST_CHECK(Surface::regionIntersectsBounds({InputRect{8, -34, 3056, 35}}, 3072, 49));

  return 0;
}
