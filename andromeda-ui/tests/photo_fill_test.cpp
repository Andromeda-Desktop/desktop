// What is taken out of a photo is gone, and its place looks like the photo around it.
#include "tests/test_main.h"
#include "ui/files/photo_fill.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

using photo_edit::Mask;
using photo_edit::PatchPtr;
using photo_edit::Picture;
using photo_edit::Size;

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      std::cerr << "FAIL: " << what << '\n';
      ++failures;
    }
  }

  std::size_t at(int width, int x, int y) { return ((static_cast<std::size_t>(y) * static_cast<std::size_t>(width)) + static_cast<std::size_t>(x)) * 4; }

  // Light across, dark stripes every 16 pixels, and a red thing in the middle.
  Picture striped(Size size, bool thing) {
    Picture out{.rgba = std::vector<std::uint8_t>(at(size.width, 0, size.height)), .width = size.width, .height = size.height};
    for (int y = 0; y < size.height; ++y) {
      for (int x = 0; x < size.width; ++x) {
        std::uint8_t* p = out.rgba.data() + at(size.width, x, y);
        const int light = 90 + (x * 80 / size.width) - ((y / 8) % 2 == 0 ? 50 : 0);
        p[0] = p[1] = p[2] = static_cast<std::uint8_t>(light);
        p[3] = 255;
        if (thing && std::hypot(static_cast<double>(x - (size.width / 2)), static_cast<double>(y - (size.height / 2))) < size.height / 8.0) {
          p[0] = 230;
          p[1] = p[2] = 20;
        }
      }
    }
    return out;
  }
  Mask middle(Size size, double radius) {
    Mask out{.width = size.width, .height = size.height, .cover = std::vector<std::uint8_t>(at(size.width, 0, size.height) / 4)};
    for (int y = 0; y < size.height; ++y) {
      for (int x = 0; x < size.width; ++x) {
        out.cover[at(size.width, x, y) / 4] = std::hypot(static_cast<double>(x - (size.width / 2)), static_cast<double>(y - (size.height / 2))) < radius ? 255 : 0;
      }
    }
    return out;
  }
  double unlike(const Picture& a, const Picture& b, const Mask& where) {
    double sum = 0.0;
    double n = 0.0;
    for (int y = 0; y < a.height; ++y) {
      for (int x = 0; x < a.width; ++x) {
        if (where.cover[(static_cast<std::size_t>(y * where.height / a.height) * static_cast<std::size_t>(where.width)) + static_cast<std::size_t>(x * where.width / a.width)] != 0) {
          sum += std::abs(static_cast<double>(a.rgba[at(a.width, x, y)]) - static_cast<double>(b.rgba[at(b.width, x, y)]));
          n += 1.0;
        }
      }
    }
    return sum / n;
  }

  void theHoleHoldsTheMask() {
    const Size photo{.width = 3000, .height = 2000};
    const Size small{.width = 1024, .height = 682};
    const auto hole = photo_fill::holeOf(middle(small, 40.0), photo);
    check(hole.x > 1340 && hole.x < 1383 && hole.width > 234 && hole.width < 320, "a hole is a little larger than what goes");
    check(hole.x + hole.width <= photo.width && hole.in.size() == static_cast<std::size_t>(hole.width) * static_cast<std::size_t>(hole.height), "and lies on the photo");
    check(photo_fill::holeOf(middle(small, 0.0), photo).in.empty(), "nothing marked is no hole");
    Mask rim = middle(small, 0.0);
    std::ranges::fill_n(rim.cover.begin(), 1024 * 3, std::uint8_t{255});
    const auto edge = photo_fill::holeOf(rim, photo);
    check(edge.x == 0 && edge.y == 0 && edge.width == photo.width && edge.in.front() == 1, "up to the photo's edge");
  }

  // Before a plain sky with grain: a dark disc of 60 in the middle, with whatever `more` says is dark too.
  template <typename More> Picture sky(Size size, More more) {
    Picture out{.rgba = std::vector<std::uint8_t>(at(size.width, 0, size.height)), .width = size.width, .height = size.height};
    for (int y = 0; y < size.height; ++y) {
      for (int x = 0; x < size.width; ++x) {
        std::uint8_t* p = out.rgba.data() + at(size.width, x, y);
        const double dark = std::hypot(static_cast<double>(x - (size.width / 2)), static_cast<double>(y - (size.height / 2))) < 60.0 ? 1.0 : more(x - (size.width / 2), y - (size.height / 2));
        const int grain = ((x * 7) + (y * 13)) % 3;
        p[0] = static_cast<std::uint8_t>(std::lround(std::lerp(20.0, 30.0, dark)) + grain);
        p[1] = static_cast<std::uint8_t>(std::lround(std::lerp(110.0, 30.0, dark)) + grain);
        p[2] = static_cast<std::uint8_t>(std::lround(std::lerp(180.0, 30.0, dark)) + grain);
        p[3] = 255;
      }
    }
    return out;
  }
  bool in(const photo_fill::Hole& hole, int x, int y) {
    return x >= hole.x && y >= hole.y && x < hole.x + hole.width && y < hole.y + hole.height &&
        hole.in[(static_cast<std::size_t>(y - hole.y) * static_cast<std::size_t>(hole.width)) + static_cast<std::size_t>(x - hole.x)] != 0;
  }

  void whatHangsFromItGoesToo() {
    constexpr Size kSize{.width = 1000, .height = 700};
    const auto outline = [&](double radius) { return photo_fill::holeOf(middle(kSize, radius), kSize); };
    const auto with = [&](const Picture& photo, const photo_fill::Hole& hole) { return photo_fill::withLooseEnds(hole, photo.rgba.data(), kSize, {}); };
    const auto count = [](const photo_fill::Hole& hole) { return std::ranges::count(hole.in, std::uint8_t{1}); };
    const auto hole = outline(60.0);

    const auto wire = with(sky(kSize, [](int x, int y) { return x >= 55 && x < 84 && std::abs(y - (x / 3)) <= 1 ? 1.0 : 0.0; }), hole);
    check(in(wire, 500 + 80, 350 + 26) && in(wire, 500 + 70, 350 + 23) && !in(wire, 500 + 80, 350 - 26) && in(wire, 500, 350), "a wire that ends close by");
    check(count(with(sky(kSize, [](int, int) { return 0.0; }), hole)) == count(hole), "nothing hangs from it, nothing more goes");
    check(count(with(sky(kSize, [](int x, int y) { return x > 0 && std::abs(y) <= 1 ? 1.0 : 0.0; }), hole)) == count(hole), "a line that goes on stays");
    check(count(with(sky(kSize, [](int x, int y) { return x > 62 && x < 100 && y > -20 ? 1.0 : 0.0; }), hole)) == count(hole), "what stands beside it stays");

    // Out of focus: the outline is where it is half gone.
    const auto fades = [](int x, int y) { return std::clamp((90.0 - std::hypot(static_cast<double>(x), static_cast<double>(y))) / 30.0, 0.0, 1.0); };
    const auto rim = with(sky(kSize, fades), outline(75.0));
    check(in(rim, 500 + 84, 350) && in(rim, 500 - 84, 350) && !in(rim, 500 + 100, 350), "the rim of a blurred thing");

    // At the photo's edge, and in one that is smaller than what is looked at.
    constexpr Size kTiny{.width = 40, .height = 30};
    Mask all = middle(kTiny, 9.0);
    std::ranges::fill_n(all.cover.begin(), 40, std::uint8_t{255});
    const Picture tiny = striped(kTiny, true);
    const auto small = photo_fill::withLooseEnds(photo_fill::holeOf(all, kTiny), tiny.rgba.data(), kTiny, {});
    check(small.x >= 0 && small.y == 0 && small.x + small.width <= 40 && small.y + small.height <= 30, "stays on the photo");
    check(photo_fill::withLooseEnds({}, tiny.rgba.data(), kTiny, {}).in.empty(), "no hole");
  }

  void theThingIsGone(Size size, const char* what) {
    const Picture photo = striped(size, true);
    const Picture without = striped(size, false);
    const Mask mask = middle({.width = 256, .height = 256 * size.height / size.width}, (256.0 * size.height / size.width / 8.0) + 1.0);
    const auto hole = photo_fill::holeOf(mask, size);
    const PatchPtr patch = photo_fill::fill(photo.rgba.data(), size, {}, hole, 0);
    check(patch != nullptr, what);
    if (patch == nullptr) {
      return;
    }
    Picture out = photo;
    photo_edit::mend(out.rgba.data(), size, 0, 0, std::vector{patch});
    check(unlike(out, without, mask) < 9.0 && unlike(photo, without, mask) > 40.0, what);
    std::size_t red = 0;
    for (std::size_t i = 0; i < out.rgba.size(); i += 4) {
      red += out.rgba[i] > out.rgba[i + 1] + 40 ? 1 : 0;
    }
    check(red == 0, "nothing of its colour is left");
    // Around the hole not a pixel changes.
    std::size_t touched = 0;
    for (int y = 0; y < size.height; ++y) {
      for (int x = 0; x < size.width; ++x) {
        const bool in = x >= hole.x && y >= hole.y && x < hole.x + hole.width && y < hole.y + hole.height && hole.in[at(hole.width, x - hole.x, y - hole.y) / 4] != 0;
        touched += !in && !std::equal(photo.rgba.begin() + static_cast<std::ptrdiff_t>(at(size.width, x, y)),
                                      photo.rgba.begin() + static_cast<std::ptrdiff_t>(at(size.width, x, y) + 4), out.rgba.begin() + static_cast<std::ptrdiff_t>(at(size.width, x, y)))
            ? 1
            : 0;
      }
    }
    check(touched == 0, "the rest of the photo stays as it was");
    const auto same = photo_fill::holeOf(*patch);
    check(same.in == hole.in && same.x == hole.x && same.y == hole.y, "a patch knows its hole");
    const PatchPtr again = photo_fill::fill(photo.rgba.data(), size, {}, same, 1);
    check(again != nullptr && again->attempt == 1 && again->picture.rgba.size() == patch->picture.rgba.size(), "there is another try");
  }

  void thePreviewFollows() {
    const Size size{.width = 1500, .height = 1000};
    const Picture photo = striped(size, true);
    const PatchPtr patch = photo_fill::fill(photo.rgba.data(), size, {}, photo_fill::holeOf(middle({.width = 1024, .height = 682}, 90.0), size), 0);
    Picture whole = photo;
    photo_edit::mend(whole.rgba.data(), size, 0, 0, std::vector{patch});
    const Picture small = photo_edit::preview(photo.rgba.data(), size, 700);
    check(photo_edit::mended(small, photo.rgba.data(), size, std::vector{patch}) == photo_edit::preview(whole.rgba.data(), size, 700),
          "the mended preview is the preview of the mended photo");
    // Rendered with a crop and a turn, only the wanted part is mended first; the pixels are the same.
    for (const auto& r : {photo_edit::Recipe{.turns = 1, .cx = 0.05F, .cy = -0.04F, .cw = 0.31F, .ch = 0.27F, .grade = {}, .parts = {}, .marks = {}},
                          photo_edit::Recipe{.turns = 2, .mirror = true, .cw = 0.5F, .ch = 0.5F, .grade = {.brightness = 0.3F}, .parts = {}, .marks = {}},
                          photo_edit::Recipe{.degrees = 4.0F, .cw = 0.5F, .ch = 0.5F, .grade = {}, .parts = {}, .marks = {}}}) {
      photo_edit::Recipe with = r;
      with.patches = {patch};
      check(photo_edit::render(photo.rgba.data(), size, with) == photo_edit::render(whole.rgba.data(), size, r), "a crop of the mended photo");
    }
    const Mask where = photo_fill::maskOf(*patch, size);
    check(where.width == 1024 && where.cover[(341 * 1024) + 512] == 255 && where.cover[0] == 0, "a patch says where it lies");
  }

  void theHardCases() {
    const Size size{.width = 200, .height = 140};
    const Picture photo = striped(size, false);
    Mask all = middle(size, 1000.0);
    check(photo_fill::fill(photo.rgba.data(), size, {}, photo_fill::holeOf(all, size), 0) == nullptr, "all of it leaves nothing to fill it from");
    check(photo_fill::fill(photo.rgba.data(), size, {}, {}, 0) == nullptr, "nothing is nothing");
    // One pixel, a corner, a whole side, and a photo smaller than a piece.
    for (const double radius : {1.0, 6.0}) {
      Mask corner = middle(size, 0.0);
      for (int y = 0; y < static_cast<int>(radius); ++y) {
        std::fill_n(corner.cover.begin() + (static_cast<std::ptrdiff_t>(y) * size.width), static_cast<int>(radius), std::uint8_t{255});
      }
      const PatchPtr patch = photo_fill::fill(photo.rgba.data(), size, {}, photo_fill::holeOf(corner, size), 0);
      check(patch != nullptr && patch->x == 0 && patch->y == 0, "a corner");
    }
    Mask side = middle(size, 0.0);
    std::ranges::fill_n(side.cover.begin(), static_cast<std::ptrdiff_t>(size.width) * 20, std::uint8_t{255});
    check(photo_fill::fill(photo.rgba.data(), size, {}, photo_fill::holeOf(side, size), 0) != nullptr, "a whole side");
    const Size tiny{.width = 6, .height = 6};
    check(photo_fill::fill(striped(tiny, false).rgba.data(), tiny, {}, photo_fill::holeOf(middle(tiny, 1.0), tiny), 0) == nullptr, "a photo smaller than a piece");
    // A patch under the next one counts as the photo.
    auto white = std::make_shared<photo_edit::Patch>(photo_edit::Patch{.x = 0, .y = 0, .picture = {.rgba = std::vector<std::uint8_t>(photo.rgba.size(), 255), .width = 200, .height = 140}});
    const PatchPtr on = photo_fill::fill(photo.rgba.data(), size, std::vector<PatchPtr>{white}, photo_fill::holeOf(middle(size, 12.0), size), 0);
    check(on != nullptr && on->picture.rgba[at(on->picture.width, on->picture.width / 2, on->picture.height / 2)] == 255, "what went before is not seen again");
  }
} // namespace

TEST_MAIN(photo_fill) {
  theHoleHoldsTheMask();
  whatHangsFromItGoesToo();
  theThingIsGone({.width = 480, .height = 320}, "a small photo");
  theThingIsGone({.width = 4000, .height = 2600}, "a large photo, worked on at half its size");
  thePreviewFollows();
  theHardCases();
  if (failures == 0) {
    std::cout << "photo_fill: ok\n";
  }
  return failures == 0 ? 0 : 1;
}
