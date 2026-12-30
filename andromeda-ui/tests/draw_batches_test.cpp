#include "render/backend/draw_batches.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <random>
#include <utility>
#include <vector>

// Draws random boxes on a small grid twice, one by one and through DrawBatches, and compares what every cell shows: the
// draws that painted it in their order, from the last opaque fill on.
namespace {
  constexpr int kSide = 24;
  constexpr float kCell = 100.0F;

  struct Draw {
    int id = 0;
    std::optional<DrawBatches::Kind> kind; // none: drawn at once, as an unqueued draw is
    TextureId texture;
    DrawBatches::Area area;
  };

  struct Screen {
    std::array<std::vector<int>, kSide * kSide> painted;

    void paint(int id, const DrawBatches::Area& area, bool opaque) {
      const DamageRect& r = area.box;
      for (int y = static_cast<int>(std::lround(r.y0 / kCell)); y < std::lround(r.y1 / kCell); ++y) {
        for (int x = static_cast<int>(std::lround(r.x0 / kCell)); x < std::lround(r.x1 / kCell); ++x) {
          const float left = static_cast<float>(x) * kCell;
          const float top = static_cast<float>(y) * kCell;
          if (area.hole.contains({left, top, left + kCell, top + kCell})) {
            continue;
          }
          std::vector<int>& cell = painted[static_cast<std::size_t>(y * kSide + x)];
          if (opaque) {
            cell.clear();
          }
          cell.push_back(id);
        }
      }
    }
  };

  bool isFill(DrawBatches::Kind kind) { return kind == DrawBatches::Kind::Color || kind == DrawBatches::Kind::Opaque; }

  // As QuadProgram::append: 6 corners of 8 floats, x and y first. The others all hold the id.
  void appendFill(std::vector<float>& out, const DamageRect& r, int id) {
    for (const auto& [x, y] :
         {std::pair{r.x0, r.y0}, std::pair{r.x1, r.y0}, std::pair{r.x0, r.y1}, std::pair{r.x0, r.y1},
          std::pair{r.x1, r.y0}, std::pair{r.x1, r.y1}}) {
      out.insert(out.end(), {x, y});
      out.insert(out.end(), 6, static_cast<float>(id));
    }
  }

  bool samePicture(unsigned seed, int maxSide, std::size_t& calls, std::size_t& draws) {
    std::mt19937 random(seed);
    const auto pick = [&](int from, int to) { return std::uniform_int_distribution<int>(from, to)(random); };
    std::vector<Draw> scene;
    for (int id = 0; id < 400; ++id) {
      const int w = pick(1, maxSide);
      const int h = pick(1, maxSide);
      const int x = pick(0, kSide - w);
      const int y = pick(0, kSide - h);
      Draw d{
          .id = id,
          .kind = {},
          .texture = {},
          .area = {
              .box =
                  {static_cast<float>(x) * kCell, static_cast<float>(y) * kCell, static_cast<float>(x + w) * kCell,
                   static_cast<float>(y + h) * kCell},
              .hole = {}
          }
      };
      if (const int kind = pick(0, 20); kind < 20) {
        d.kind = static_cast<DrawBatches::Kind>(kind % 6);
        d.texture = kind % 6 == 0 || isFill(*d.kind) ? TextureId{} : TextureId{static_cast<std::uint32_t>(pick(1, 3))};
      }
      if (w > 2 && h > 2 && !(d.kind && isFill(*d.kind)) && pick(0, 1) == 0) { // a frame, one or more cells wide
        const float side = static_cast<float>(pick(1, (std::min(w, h) - 1) / 2)) * kCell;
        const DamageRect& b = d.area.box;
        d.area.hole = {b.x0 + side, b.y0 + side, b.x1 - side, b.y1 - side};
      }
      scene.push_back(d);
    }

    Screen direct;
    Screen batched;
    DrawBatches batches;
    const auto flush = [&](std::size_t count) {
      count = batches.cutHidden(count);
      for (const DrawBatches::Batch& batch : batches.batches().first(count)) {
        if (isFill(batch.kind)) {
          for (std::size_t v = 0; v < batch.vertices.size(); v += 48) {
            const float* q = batch.vertices.data() + v;
            batched.paint(
                static_cast<int>(q[2]), {.box = {q[0], q[1], q[40], q[41]}, .hole = {}},
                batch.kind == DrawBatches::Kind::Opaque
            );
          }
        } else {
          for (const float id : batch.vertices) {
            batched.paint(static_cast<int>(id), scene[static_cast<std::size_t>(id)].area, false);
          }
        }
        ++calls;
      }
      batches.drop(count);
    };
    for (const Draw& d : scene) {
      direct.paint(d.id, d.area, d.kind == DrawBatches::Kind::Opaque);
      ++draws;
      if (!d.kind) {
        flush(batches.countUnder(d.area.box));
        batched.paint(d.id, d.area, false);
        ++calls;
        continue;
      }
      if (batches.full()) {
        flush(batches.batches().size());
      }
      std::vector<float>& vertices = batches.add(*d.kind, d.texture, d.area);
      if (isFill(*d.kind)) {
        appendFill(vertices, d.area.box, d.id);
      } else {
        vertices.push_back(static_cast<float>(d.id));
      }
    }
    flush(batches.batches().size());
    return direct.painted == batched.painted;
  }
} // namespace

TEST_MAIN(draw_batches) {
  int failures = 0;
  for (const int maxSide : {2, 6, kSide}) {
    std::size_t calls = 0;
    std::size_t draws = 0;
    for (unsigned seed = 0; seed < 200; ++seed) {
      if (!samePicture(seed, maxSide, calls, draws)) {
        std::fprintf(stderr, "seed %u, boxes up to %d: a cell shows something else\n", seed, maxSide);
        ++failures;
      }
    }
    if (calls > draws) {
      std::fprintf(stderr, "boxes up to %d: %zu calls for %zu draws\n", maxSide, calls, draws);
      ++failures;
    }
    std::printf("boxes up to %d: %zu draws in %zu calls\n", maxSide, draws, calls);
  }

  // A file grid: a picture and a name per cell, never on each other, take one call each.
  DrawBatches grid;
  for (int cell = 0; cell < 200; ++cell) {
    const auto x = static_cast<float>(cell % 20 * 100);
    const auto y = static_cast<float>(cell / 20 * 100);
    (void)grid.add(DrawBatches::Kind::Straight, TextureId{1}, {.box = {x, y, x + 60, y + 60}, .hole = {}});
    (void)grid.add(DrawBatches::Kind::Coverage, TextureId{2}, {.box = {x, y + 62, x + 90, y + 90}, .hole = {}});
  }
  if (grid.batches().size() != 2) {
    std::fprintf(stderr, "a file grid takes %zu calls, not 2\n", grid.batches().size());
    ++failures;
  }

  // A window backdrop under two opaque panes that leave a gap: every pixel is painted once.
  DrawBatches window;
  const DamageRect whole{0, 0, 1000, 600};
  appendFill(window.add(DrawBatches::Kind::Opaque, {}, {.box = whole, .hole = {}}), whole, 1);
  for (const DamageRect& pane : {DamageRect{0, 0, 300, 600}, DamageRect{310, 0, 1000, 600}}) {
    appendFill(window.add(DrawBatches::Kind::Opaque, {}, {.box = pane, .hole = {}}), pane, 2);
  }
  float painted = 0.0F;
  for (const DrawBatches::Batch& batch : window.batches().first(window.cutHidden(window.batches().size()))) {
    for (const DrawBatches::Area& area : batch.areas) {
      painted += area.box.area();
    }
  }
  if (painted != whole.area()) {
    std::fprintf(stderr, "a window of %.0f pixels paints %.0f\n", whole.area(), painted);
    ++failures;
  }
  return failures == 0 ? 0 : 1;
}
