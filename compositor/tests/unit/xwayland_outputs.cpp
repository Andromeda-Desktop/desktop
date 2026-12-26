// The X screen Xwayland is told about. X11 clients place windows and read monitor geometry in it, so outputs must not
// overlap there, and a window covering a whole output must be exactly as large as the output in X pixels.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include "xwayland/outputs.h"

extern "C" {
#include <wlr/backend/headless.h>
}

#include <vector>

namespace {

  struct OutputSpec {
    int width;
    int height;
    float scale;
    int x;
    int y;
  };

  struct Fixture {
    wl_display* display = nullptr;
    wlr_backend* backend = nullptr;
    wlr_output_layout* layout = nullptr;
    std::vector<wlr_output*> outputs;

    [[nodiscard]] bool setUp(const std::vector<OutputSpec>& specs) {
      display = wl_display_create();
      if (display == nullptr) {
        return false;
      }
      backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
      layout = wlr_output_layout_create(display);
      if (backend == nullptr || layout == nullptr) {
        return false;
      }
      for (const OutputSpec& spec : specs) {
        wlr_output* output = wlr_headless_add_output(backend, spec.width, spec.height);
        if (output == nullptr) {
          return false;
        }
        wlr_output_state state{};
        wlr_output_state_init(&state);
        wlr_output_state_set_enabled(&state, true);
        wlr_output_state_set_custom_mode(&state, spec.width, spec.height, 0);
        wlr_output_state_set_scale(&state, spec.scale);
        const bool committed = wlr_output_commit_state(output, &state);
        wlr_output_state_finish(&state);
        if (!committed || wlr_output_layout_add(layout, output, spec.x, spec.y) == nullptr) {
          return false;
        }
        outputs.push_back(output);
      }
      return true;
    }

    // Runs after the XwaylandOutputs under test, which is declared later and destroys its global first.
    ~Fixture() {
      if (layout != nullptr) {
        wlr_output_layout_destroy(layout);
      }
      if (backend != nullptr) {
        wlr_backend_destroy(backend);
      }
      if (display != nullptr) {
        wl_display_destroy(display);
      }
    }
  };

  // A 4K output at 1.25, a 1440p output above it that puts the layout origin above the 4K one, and a 1080p output to
  // its right.
  const std::vector<OutputSpec> kMixedScales = {
      {.width = 3840, .height = 2160, .scale = 1.25F, .x = 0, .y = 0},
      {.width = 2560, .height = 1440, .scale = 1.0F, .x = 1300, .y = -1440},
      {.width = 1920, .height = 1080, .scale = 1.0F, .x = 3072, .y = 0},
  };

} // namespace

ANDROMEDA_TEST(logicalScreenIsTheLayoutMovedToTheOrigin) {
  Fixture fixture;
  CHECK(fixture.setUp(kMixedScales));
  const andromeda::XwaylandOutputs outputs(fixture.display, fixture.layout, false);

  const andromeda::XwaylandRegion main = outputs.region(fixture.outputs[0], 0, 0);
  CHECK_EQ(main.x.x, 0);
  CHECK_EQ(main.x.y, 1440);
  CHECK_EQ(main.x.width, 3072);
  CHECK_EQ(main.x.height, 1728);
  CHECK_EQ(main.toX(100), 100);
  CHECK_EQ(main.toY(100), 1540);
  CHECK_EQ(main.toXWidth(640), 640);
}

ANDROMEDA_TEST(nativeScreenKeepsTheArrangementWithoutOverlap) {
  Fixture fixture;
  CHECK(fixture.setUp(kMixedScales));
  const andromeda::XwaylandOutputs outputs(fixture.display, fixture.layout, true);

  std::vector<wlr_box> boxes;
  boxes.reserve(fixture.outputs.size());
  for (wlr_output* output : fixture.outputs) {
    boxes.push_back(outputs.region(output, 0, 0).x);
  }
  // Each output at its physical size.
  CHECK_EQ(boxes[0].width, 3840);
  CHECK_EQ(boxes[0].height, 2160);
  CHECK_EQ(boxes[2].width, 1920);
  // The right neighbour still starts where the scaled output ends, and the one above still ends above it.
  CHECK_EQ(boxes[2].x, boxes[0].x + boxes[0].width);
  CHECK_EQ(boxes[2].y, boxes[0].y);
  CHECK(boxes[1].y + boxes[1].height <= boxes[0].y);
  for (size_t a = 0; a < boxes.size(); ++a) {
    for (size_t b = a + 1; b < boxes.size(); ++b) {
      wlr_box overlap{};
      CHECK(!wlr_box_intersection(&overlap, &boxes[a], &boxes[b]));
    }
  }
}

ANDROMEDA_TEST(nativeScreenMapsWindowsThroughTheirOutputScale) {
  Fixture fixture;
  CHECK(fixture.setUp(kMixedScales));
  const andromeda::XwaylandOutputs outputs(fixture.display, fixture.layout, true);

  const andromeda::XwaylandRegion main = outputs.region(fixture.outputs[0], 0, 0);
  CHECK_EQ(main.scale, 1.25);
  CHECK_EQ(main.toX(800), main.x.x + 1000);
  CHECK_EQ(main.toLayoutX(main.x.x + 1000), 800);
  CHECK_EQ(main.toXWidth(1000), 1250);
  CHECK_EQ(main.toLayoutHeight(1250), 1000);

  // An X point in the gap between outputs belongs to the nearest one; one inside an output to that output.
  CHECK_EQ(outputs.regionAtX(main.x.x + 10, main.x.y + 10).scale, 1.25);
  const andromeda::XwaylandRegion right = outputs.region(fixture.outputs[2], 0, 0);
  CHECK_EQ(outputs.regionAtX(right.x.x + 10, right.x.y + 10).scale, 1.0);
}

ANDROMEDA_TEST(wholeOutputMapsExactlyAtFractionalScale) {
  // 2560 / 1.5 rounds, so scaling the logical width back by 1.5 lands one pixel off the physical width.
  Fixture fixture;
  CHECK(fixture.setUp({{.width = 2560, .height = 1440, .scale = 1.5F, .x = 0, .y = 0}}));
  const andromeda::XwaylandOutputs outputs(fixture.display, fixture.layout, true);

  const andromeda::XwaylandRegion region = outputs.region(fixture.outputs[0], 0, 0);
  CHECK_EQ(region.toXWidth(region.layout.width), 2560);
  CHECK_EQ(region.toXHeight(region.layout.height), 1440);
  CHECK_EQ(region.toLayoutWidth(2560), region.layout.width);
  CHECK_EQ(region.toLayoutHeight(1440), region.layout.height);
}

ANDROMEDA_TEST(ordinaryWindowsKeepLayoutSizeOnANativeScreen) {
  // While only games are drawn at physical size, every other window keeps one X pixel per layout unit.
  Fixture fixture;
  CHECK(fixture.setUp(kMixedScales));
  andromeda::XwaylandOutputs outputs(fixture.display, fixture.layout, false);
  CHECK_EQ(outputs.region(fixture.outputs[0], 0, 0).x.width, 3072);

  // The first game: the X screen grows to physical size while Xwayland runs.
  outputs.setNativeResolution(true);
  CHECK(outputs.update());
  const andromeda::XwaylandRegion native = outputs.region(fixture.outputs[0], 0, 0);
  CHECK_EQ(native.x.width, 3840);
  CHECK_EQ(native.x.height, 2160);

  const andromeda::XwaylandRegion ordinary = native.atLayoutSize();
  CHECK_EQ(ordinary.scale, 1.0);
  CHECK_EQ(ordinary.toXWidth(ordinary.layout.width), 3072);
  CHECK_EQ(ordinary.toXWidth(640), 640);
  CHECK_EQ(ordinary.toX(100), native.x.x + 100);
  CHECK_EQ(ordinary.toLayoutX(ordinary.toX(1234)), 1234);
  // Its far corner still lies on the same output's part of the X screen, so the output is found from an X point.
  const int farX = ordinary.toX(3071);
  const int farY = ordinary.toY(1727);
  CHECK(outputs.regionAtX(farX, farY) == native);
}

int main() { return RUN_TESTS(); }
