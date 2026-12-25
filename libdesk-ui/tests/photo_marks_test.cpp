// What is drawn on a photo and hidden in it, as the saved file gets it.
#include "ui/files/photo_marks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using photo_edit::Mark;
using photo_edit::Picture;
using photo_edit::Recipe;
using photo_edit::Size;
using Kind = Mark::Kind;

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      ++failures;
      std::fprintf(stderr, "photo_marks: %s\n", what);
    }
  }

  constexpr Size kSize{.width = 400, .height = 300};
  // Fine stripes, like small print.
  std::vector<std::uint8_t> print(int phase) {
    std::vector<std::uint8_t> out;
    for (int y = 0; y < kSize.height; ++y) {
      for (int x = 0; x < kSize.width; ++x) {
        const std::uint8_t v = ((x + phase) / 4) % 2 == 0 ? 40 : 200;
        out.insert(out.end(), {v, v, v, 255});
      }
    }
    return out;
  }
  int at(const Picture& p, int x, int y, int channel = 0) {
    return p.rgba[((static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width)) + static_cast<std::size_t>(x)) * 4 + static_cast<std::size_t>(channel)];
  }
  // The most that neighbours differ in a part of the picture.
  int detail(const Picture& p, int left, int top, int right, int bottom) {
    int most = 0;
    for (int y = top; y < bottom; ++y) {
      for (int x = left; x + 1 < right; ++x) {
        most = std::max(most, std::abs(at(p, x, y) - at(p, x + 1, y)));
      }
    }
    return most;
  }

  void hiddenPartsAreGone() {
    const auto photo = print(0);
    Recipe r;
    // The middle, 200 x 120 pixels.
    r.marks = {{.kind = Kind::Blur, .points = {{}, {.x = 0.25F, .y = 0.15F}}, .text = {}}};
    const Picture blurred = photo_marks::finished(photo.data(), kSize, r);
    check(detail(blurred, 104, 94, 296, 206) <= 6, "a blur leaves none of the print");
    check(detail(blurred, 0, 0, 90, 300) == 160, "the rest of the photo stays sharp");
    r.marks[0].kind = Kind::Solid;
    const Picture solid = photo_marks::finished(photo.data(), kSize, r);
    check(detail(solid, 104, 94, 296, 206) == 0, "a solid part is one colour");
    const auto moved = print(4);
    const Picture other = photo_marks::finished(moved.data(), kSize, r);
    bool same = true;
    for (int y = 94; y < 206; ++y) {
      for (int x = 104; x < 296; ++x) {
        same &= at(solid, x, y) == at(other, x, y);
      }
    }
    check(same, "nothing under a solid part shows in the file");

    // A mark drawn over a blur stays sharp, whichever came first.
    r.marks = {{.kind = Kind::Arrow, .ink = 0xFF0000, .size = 0.03F, .points = {{.x = -0.2F, .y = 0.0F}, {.x = 0.2F, .y = 0.0F}}, .text = {}},
               {.kind = Kind::Blur, .points = {{}, {.x = 0.25F, .y = 0.15F}}, .text = {}}};
    const Picture both = photo_marks::finished(photo.data(), kSize, r);
    check(at(both, 180, 150) == 255 && at(both, 180, 150, 1) == 0, "an arrow lies over the blur");
  }

  void marksKeepTheirPlace() {
    const std::vector<std::uint8_t> grey(static_cast<std::size_t>(kSize.width) * static_cast<std::size_t>(kSize.height) * 4UL, 255);
    Recipe r;
    r.marks = {{.kind = Kind::Pen, .ink = 0x000000, .size = 0.02F, .points = {{.x = 0.2F, .y = -0.1F}, {.x = 0.3F, .y = -0.1F}}, .text = {}}};
    // 100 to the right of the middle, 40 above it.
    check(at(photo_marks::finished(grey.data(), kSize, r), 300, 110) == 0, "a line is where it was drawn");
    r.cx = 0.25F;
    r.cw = 0.5F;
    const Picture half = photo_marks::finished(grey.data(), kSize, r);
    check(half.width == 200 && at(half, 100, 110) == 0, "a crop takes the line with it");
    r = photo_edit::turnedClockwise(r);
    const Picture turned = photo_marks::finished(grey.data(), kSize, r);
    check(turned.width == 300 && turned.height == 200 && at(turned, 190, 100) == 0, "so does a turn");
    r = {};
    r.marks = {{.kind = Kind::Marker, .ink = 0xFF0000, .size = 0.02F, .points = {{.x = 0.0F, .y = 0.0F}, {.x = 0.1F, .y = 0.0F}}, .text = {}}};
    const Picture marked = photo_marks::finished(grey.data(), kSize, r);
    check(at(marked, 220, 150, 1) > 20 && at(marked, 220, 150, 1) < 235, "a marker lets the photo through");
    check(photo_marks::markAt(r.marks, {.x = 0.05F, .y = 0.01F}, 0.02F, false) == 0 && photo_marks::markAt(r.marks, {.x = 0.05F, .y = 0.2F}, 0.02F, false) == -1,
          "a line is found near it and nowhere else");
  }
} // namespace

int main() {
  hiddenPartsAreGone();
  marksKeepTheirPlace();
  if (failures == 0) {
    std::puts("photo_marks: ok");
  }
  return failures == 0 ? 0 : 1;
}
