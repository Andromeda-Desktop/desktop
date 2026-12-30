// The parts of a photo with a light of their own: their masks, the photo's edges, and the finished pixels.
#include "tests/test_main.h"
#include "ui/files/photo_marks.h"
#include "ui/files/photo_parts.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace photo_edit;

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      std::printf("FAIL %s\n", what);
      ++failures;
    }
  }

  // Blue above `horizon`, green below it, with a little noise.
  std::vector<std::uint8_t> land(Size size, int horizon) {
    std::vector<std::uint8_t> out;
    for (int y = 0; y < size.height; ++y) {
      for (int x = 0; x < size.width; ++x) {
        const int n = ((x * 7) + (y * 13)) % 5;
        const bool sky = y < horizon;
        out.insert(out.end(), {static_cast<std::uint8_t>((sky ? 90 : 60) + n), static_cast<std::uint8_t>((sky ? 140 : 120) + n), static_cast<std::uint8_t>((sky ? 220 : 40) + n), 255});
      }
    }
    return out;
  }
  Mask above(Size size, int row) {
    Mask m{.width = size.width, .height = size.height, .cover = std::vector<std::uint8_t>(static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height))};
    std::fill(m.cover.begin(), m.cover.begin() + (static_cast<std::ptrdiff_t>(row) * size.width), 255);
    return m;
  }
  const std::uint8_t* at(const Picture& p, int x, int y) { return p.rgba.data() + (((static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width)) + static_cast<std::size_t>(x)) * 4); }
  int most(const std::uint8_t* a, const std::uint8_t* b) { return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])}); }

  void edgesAreThePhotos() {
    const Size size{.width = 1500, .height = 900};
    const int horizon = 450;
    const auto photo = land(size, horizon);
    const Size small = photo_parts::maskSize(size);
    check(small.width == 1024 && small.height == 614, "a mask is 1024 long at most");
    const photo_parts::Edges edges(photo_parts::guidePicture(photo.data(), size));
    const int edge = horizon * small.height / size.height;
    const Mask found = edges.found(above(small, edge + 5)); // five rows too low
    const auto row = [&](int y) { return found.cover[(static_cast<std::size_t>(y) * static_cast<std::size_t>(small.width)) + 500]; };
    check(photo_parts::empty(edges.found(above(small, 0))), "nothing found stays nothing");
    check(row(edge - 3) > 240 && row(edge + 3) < 40, "a coarse mask moves onto the photo's edge");

    Recipe r;
    r.parts = {{.mask = std::make_shared<const Mask>(above(small, edge)), .grade = {.brightness = -0.6F}}};
    const Picture out = render(photo.data(), size, r);
    Recipe whole;
    whole.grade = r.parts[0].grade;
    const Picture dark = render(photo.data(), size, whole);
    const Picture plain{.rgba = photo, .width = size.width, .height = size.height};
    check(most(at(out, 700, 200), at(dark, 700, 200)) <= 1, "the part gets its light");
    check(most(at(out, 700, 700), at(plain, 700, 700)) == 0, "the rest of the photo stays byte for byte");
    check(most(at(out, 700, horizon - 2), at(dark, 700, horizon - 2)) < 12 && most(at(out, 700, horizon + 1), at(plain, 700, horizon + 1)) < 12, "the light ends at the edge");
  }

  // The part stays on the same things, whatever the photo is turned, mirrored, cropped or tilted to.
  void partsTurnWithThePhoto() {
    const Size size{.width = 300, .height = 200};
    const auto photo = land(size, 80);
    Recipe r;
    r.parts = {{.mask = std::make_shared<const Mask>(above(size, 80)), .grade = {.color = -1.0F}}};
    const auto grey = [](const std::uint8_t* p) { return std::abs(p[0] - p[2]) <= 1; };
    const auto blueGone = [&](const Recipe& recipe, const char* what) {
      const Picture out = render(photo.data(), size, recipe);
      Recipe plain = recipe;
      plain.parts.clear();
      const Picture before = render(photo.data(), size, plain);
      int wrong = 0;
      for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
          const bool sky = at(before, x, y)[2] > 200;
          const bool ground = at(before, x, y)[2] < 60;
          wrong += (sky && !grey(at(out, x, y))) || (ground && grey(at(out, x, y))) ? 1 : 0;
        }
      }
      check(wrong * 200 < out.width * out.height, what);
    };
    blueGone(r, "upright");
    for (int i = 0; i < 3; ++i) {
      r = turnedClockwise(r);
      blueGone(r, "turned");
    }
    r = mirrored(r);
    blueGone(r, "turned and mirrored");
    r.degrees = 20.0F;
    r = fitted(r, size);
    blueGone(r, "turned, mirrored and tilted");

    const Mask m = *r.parts[0].mask;
    for (int turns = 0; turns < 4; ++turns) {
      for (const bool mirror : {false, true}) {
        const auto b = photo_parts::turnedBounds(photo_parts::boundsOf(m), turns, mirror);
        const auto t = photo_parts::boundsOf(photo_parts::turned(m, turns, mirror));
        check(std::abs(b.left - t.left) + std::abs(b.top - t.top) + std::abs(b.right - t.right) + std::abs(b.bottom - t.bottom) < 1e-4F, "a mask's place turns with the mask");
      }
    }
  }

  // The preview's covers are the file's: a shader that mixes by them gives what render() writes.
  void previewIsTheFile() {
    const Size size{.width = 640, .height = 400};
    const auto photo = land(size, 150);
    Recipe r{.turns = 1, .mirror = true, .grade = {.contrast = 0.3F, .warmth = 0.2F}, .parts = {}, .marks = {}};
    const Mask sky = above(size, 150);
    r.parts = {{.mask = std::make_shared<const Mask>(sky), .grade = {.brightness = 0.4F}},
               {.mask = std::make_shared<const Mask>(photo_parts::everythingBut(sky)), .grade = {.shadows = -0.5F, .color = 0.5F}}};
    const Picture file = render(photo.data(), size, r);
    const Picture shown = render(photo.data(), size, {.turns = 1, .mirror = true, .grade = {}, .parts = {}, .marks = {}});
    const photo_parts::Edges edges(photo_parts::guidePicture(photo.data(), size));
    const photo_parts::Cover first(edges.enlarge, *r.parts[0].mask);
    const photo_parts::Cover second(edges.enlarge, *r.parts[1].mask);
    const photo_parts::Cover* const covers[] = {&first, &second};
    const Picture pack = photo_parts::packed(shown, {}, photo_parts::wayBack(1, true), covers);
    const FineLight whole(r.grade);
    const FineLight one(r.parts[0].grade);
    const FineLight two(r.parts[1].grade);
    int worst = 0;
    for (int y = 0; y < file.height; y += 3) {
      for (int x = 0; x < file.width; x += 3) {
        const auto* p = at(shown, x, y);
        auto colour = whole({static_cast<float>(p[0]) / 255.0F, static_cast<float>(p[1]) / 255.0F, static_cast<float>(p[2]) / 255.0F});
        for (int i = 0; i < 2; ++i) {
          const auto with = (i == 0 ? one : two)(colour);
          const float cover = static_cast<float>(at(pack, x, y)[i]) / 255.0F;
          for (std::size_t c = 0; c < 3; ++c) {
            colour[c] = std::lerp(colour[c], with[c], cover);
          }
        }
        for (std::size_t c = 0; c < 3; ++c) {
          worst = std::max(worst, std::abs(static_cast<int>(std::lround(colour[c] * 255.0F)) - at(file, x, y)[c]));
        }
      }
    }
    check(worst <= 2, "the preview and the file agree");
  }

  void whatTheModelSays() {
    constexpr int kSide = 256;
    std::vector<std::int8_t> scores(kSide * kSide, -40);
    for (int y = 32; y < 160; ++y) {
      for (int x = 60; x < 160; ++x) {
        scores[static_cast<std::size_t>((y * kSide) + x)] = 40;
      }
    }
    scores[(200 * kSide) + 200] = 40; // a speck
    scores[(50 * kSide) + 100] = -40; // a pinhole
    // One grey: the colours say nothing.
    const auto grey = [](int width, int height) {
      return Picture{.rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, 128), .width = width, .height = height};
    };
    Picture photo = grey(1024, 600);
    const Mask m = photo_parts::fromScores(scores, kSide, photo);
    const auto cover = [&](int x, int y) { return m.cover[(static_cast<std::size_t>(y) * 1024) + static_cast<std::size_t>(x)]; };
    check(cover(400, 240) == 255 && cover(402, 118) == 255 && cover(100, 100) == 0 && cover(802, 469) == 0, "specks and pinholes are left out");
    const auto b = photo_parts::boundsOf(m);
    check(std::abs(b.left - (60.0F / 256.0F)) < 0.004F && std::abs(b.bottom - (160.0F / 256.0F)) < 0.006F, "the whole photo fills the grid");
    // Beside the thing the model wavers over a whole surface: just under the edge, with a few cells just over it.
    for (int y = 32; y < 160; ++y) {
      for (int x = 180; x < 240; ++x) {
        scores[static_cast<std::size_t>((y * kSide) + x)] = y >= 50 && y < 55 && x >= 200 && x < 205 ? 12 : -4;
      }
    }
    const Mask still = photo_parts::fromScores(scores, kSide, photo);
    check(photo_parts::share(still) == photo_parts::share(m) && still.cover[(static_cast<std::size_t>(123) * 1024) + 810] == 0,
          "what the model wavers over is not half taken");
    // It wavers just over the edge instead, and the surface has a colour of its own, as what is not the thing has.
    for (int y = 32; y < 160; ++y) {
      for (int x = 160; x < 240; ++x) {
        scores[static_cast<std::size_t>((y * kSide) + x)] = 6;
      }
    }
    for (int y = 0; y < 600; ++y) {
      for (int x = 0; x < 1024; ++x) {
        const bool thing = x >= 240 && x < 640 && y >= 75 && y < 375;
        photo.rgba[((static_cast<std::size_t>(y) * 1024) + static_cast<std::size_t>(x)) * 4] = thing ? 230 : 40;
      }
    }
    const Mask told = photo_parts::fromScores(scores, kSide, photo);
    check(std::abs(photo_parts::share(told) - photo_parts::share(m)) < 0.01, "where the model hardly knows, the colours decide");
    check(photo_parts::empty(photo_parts::fromScores({}, kSide, grey(10, 10))), "no answer is no mask");
    check(photo_parts::fromScores(scores, kSide, grey(1, 1024)).cover.size() == 1024, "a very narrow photo");
  }

  void theBrushStopsAtAnEdge() {
    const Size size{.width = 400, .height = 300};
    const auto photo = land(size, 150);
    const Picture guide = photo_parts::guidePicture(photo.data(), size);
    Mask m = above(size, 0);
    photo_parts::dab(m, guide, 200.0F, 140.0F, 30.0F);
    const auto cover = [&](int x, int y) { return m.cover[(static_cast<std::size_t>(y) * 400) + static_cast<std::size_t>(x)]; };
    check(cover(200, 140) == 255 && cover(180, 125) == 255 && cover(200, 147) == 255, "the brush takes what it is on");
    check(cover(200, 155) == 0 && cover(210, 160) == 0, "and stops at the edge");
    check(cover(200, 105) == 0 && cover(240, 140) == 0, "and at its own rim");
    photo_parts::dab(m, guide, -50.0F, -50.0F, 20.0F);
    photo_parts::dab(m, guide, 399.0F, 299.0F, 20.0F);
    check(cover(399, 299) == 255, "at the photo's corner");
    const Mask both = photo_parts::together(m, above(size, 20));
    check(photo_parts::without(both, above(size, 20)).cover[0] == 0 && both.cover[0] == 255, "adding and taking away");
    check(photo_parts::empty(photo_parts::without(m, m)), "a part without itself is empty");
  }

  // Someone hidden half in front of a part must not show as its edge in the blur.
  void aBlurTellsNoShape() {
    const Size size{.width = 400, .height = 300};
    const auto photo = land(size, 300);
    Recipe r;
    Mask half = above(size, 0);
    for (int y = 0; y < 300; ++y) {
      std::fill_n(half.cover.begin() + (static_cast<std::ptrdiff_t>(y) * 400), 200, 255);
    }
    r.parts = {{.mask = std::make_shared<const Mask>(half), .grade = {.brightness = -1.0F}}};
    r.marks = {{.kind = Mark::Kind::Blur, .points = {{}, {.x = 0.2F, .y = 0.2F}}, .text = {}}};
    const Picture out = photo_marks::finished(photo.data(), size, r);
    int step = 0;
    for (int x = 130; x < 270; ++x) {
      step = std::max(step, most(at(out, x, 150), at(out, x + 1, 150)));
    }
    check(step <= 6, "a part's edge does not show in a blur");
    check(at(out, 30, 150)[2] < 200 && at(out, 390, 150)[2] > 215, "around it the part ends where it did");
  }

  void broken() {
    const Size size{.width = 40, .height = 30};
    Recipe r;
    r.parts = {{.mask = nullptr, .grade = {}}, {.mask = std::make_shared<const Mask>(Mask{.width = 9, .height = 9, .cover = {}}), .grade = {}},
               {.mask = std::make_shared<const Mask>(above(size, 5)), .grade = {.brightness = NAN, .look = 99}}};
    const Recipe c = cleaned(r, size);
    check(c.parts.size() == 1 && c.parts[0].grade == Grade{}, "a part that cannot be is left out");
    check(worn(c).parts.empty(), "a part without a light changes nothing");
  }
} // namespace

TEST_MAIN(photo_parts) {
  edgesAreThePhotos();
  partsTurnWithThePhoto();
  previewIsTheFile();
  whatTheModelSays();
  theBrushStopsAtAnEdge();
  aBlurTellsNoShape();
  broken();
  return failures == 0 ? 0 : 1;
}
