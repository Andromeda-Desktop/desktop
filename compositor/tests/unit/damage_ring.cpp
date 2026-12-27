// A frame with more changed rectangles than the renderer takes one by one merges neighbours: small changes along the
// top and the bottom of an output must cover every changed pixel without repainting what lies between them.
#include "check.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on

#include <cstdint>

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/types/wlr_damage_ring.h>
}

namespace {

  constexpr wlr_buffer_impl kTestBufferImpl = {
      .destroy = [](wlr_buffer* buffer) { wlr_buffer_finish(buffer); },
      .get_dmabuf = nullptr,
      .get_shm = nullptr,
      .begin_data_ptr_access = nullptr,
      .end_data_ptr_access = nullptr,
  };

  constexpr int kWidth = 1920;
  constexpr int kHeight = 1080;

  std::int64_t area(const pixman_region32_t& region) {
    int count = 0;
    const pixman_box32_t* rects = pixman_region32_rectangles(&region, &count);
    std::int64_t sum = 0;
    for (int i = 0; i < count; ++i) {
      sum += static_cast<std::int64_t>(rects[i].x2 - rects[i].x1) * (rects[i].y2 - rects[i].y1);
    }
    return sum;
  }

} // namespace

ANDROMEDA_TEST(manySmallChangesAtTwoEdgesLeaveTheMiddleAlone) {
  wlr_buffer buffer{};
  wlr_buffer_init(&buffer, &kTestBufferImpl, kWidth, kHeight);
  wlr_damage_ring ring;
  wlr_damage_ring_init(&ring);
  pixman_region32_t repaint;
  pixman_region32_init(&repaint);
  wlr_damage_ring_rotate_buffer(&ring, &buffer, &repaint);

  pixman_region32_t changed;
  pixman_region32_init(&changed);
  for (int i = 0; i < 40; ++i) {
    pixman_region32_union_rect(&changed, &changed, 10 + i * 45, i % 5, 20, 40);
    pixman_region32_union_rect(&changed, &changed, 10 + i * 45, 1030 + i % 5, 20, 40);
  }
  wlr_damage_ring_add(&ring, &changed);
  wlr_damage_ring_rotate_buffer(&ring, &buffer, &repaint);

  pixman_region32_t missed;
  pixman_region32_init(&missed);
  pixman_region32_subtract(&missed, &changed, &repaint);
  CHECK(!pixman_region32_not_empty(&missed));
  CHECK(area(repaint) <= 2 * kWidth * 45);

  pixman_region32_fini(&missed);
  pixman_region32_fini(&changed);
  pixman_region32_fini(&repaint);
  wlr_damage_ring_finish(&ring);
  wlr_buffer_drop(&buffer);
}

int main() { return RUN_TESTS(); }
