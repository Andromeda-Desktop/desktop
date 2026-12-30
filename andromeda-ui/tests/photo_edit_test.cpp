// The photo edits of the Gallery: geometry, light and the finished pixels.
#include "tests/test_main.h"
#include "ui/files/photo_edit.h"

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
  bool near(float a, float b, float slack = 1e-3F) { return std::abs(a - b) <= slack; }

  // Every pixel tells where it came from: red = x, green = y.
  std::vector<std::uint8_t> chart(Size size) {
    std::vector<std::uint8_t> out;
    for (int y = 0; y < size.height; ++y) {
      for (int x = 0; x < size.width; ++x) {
        out.insert(out.end(), {static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y), 7, 255});
      }
    }
    return out;
  }
  bool isAt(const Picture& p, int x, int y, int red, int green) {
    const std::uint8_t* o = p.rgba.data() + (((static_cast<std::size_t>(y) * static_cast<std::size_t>(p.width)) + static_cast<std::size_t>(x)) * 4);
    return o[0] == red && o[1] == green && o[2] == 7 && o[3] == 255;
  }

  void turnsAndMirrors() {
    const Size size{.width = 6, .height = 4};
    const auto photo = chart(size);
    const Picture same = render(photo.data(), size, {}, 1);
    check(same.rgba == photo, "an untouched recipe gives the photo back byte for byte");

    Recipe r = turnedClockwise({});
    Picture p = render(photo.data(), size, r, 1);
    check(p.width == 4 && p.height == 6, "a quarter turn swaps the sides");
    check(isAt(p, 0, 0, 0, 3) && isAt(p, 3, 0, 0, 0) && isAt(p, 3, 5, 5, 0), "clockwise: the bottom left corner goes to the top left");

    p = render(photo.data(), size, mirrored({}), 1);
    check(isAt(p, 0, 0, 5, 0) && isAt(p, 5, 3, 0, 3), "a mirror swaps left and right");

    // On screen a mirrored picture still turns clockwise.
    p = render(photo.data(), size, turnedClockwise(mirrored({})), 1);
    check(isAt(p, 0, 0, 5, 3) && isAt(p, 3, 0, 5, 0) && isAt(p, 0, 5, 0, 3), "a mirrored photo turns clockwise too");

    r = {};
    for (int i = 0; i < 4; ++i) {
      r = turnedClockwise(r);
    }
    check(r.untouched(), "four quarter turns are none");
    check(mirrored(mirrored({})).untouched(), "two mirrors are none");
    check(turnedClockwise(mirrored({})).onlyTurned(), "turns and mirrors need no new pixels");
  }

  void turnsKeepTheCrop() {
    const Size size{.width = 60, .height = 40};
    const auto photo = chart(size);
    const Recipe crop = dragged({}, size, {.x = -1, .y = -1}, 30.0F, 10.0F, 0.0F, 4.0F);
    Picture p = render(photo.data(), size, crop, 1);
    check(p.width == 30 && p.height == 30 && isAt(p, 0, 0, 30, 10), "the top left corner pulled in");
    p = render(photo.data(), size, turnedClockwise(crop), 1);
    check(p.width == 30 && p.height == 30 && isAt(p, 29, 0, 30, 10), "a turned crop holds the same part of the photo");
    p = render(photo.data(), size, mirrored(crop), 1);
    check(isAt(p, 29, 0, 30, 10), "a mirrored crop holds the same part of the photo");
  }

  void dragsStopAtTheEdge() {
    const Size size{.width = 400, .height = 300};
    Recipe r = dragged({}, size, {.x = 1, .y = 1}, 500.0F, 500.0F, 0.0F, 32.0F);
    check(near(r.cw, 1.0F) && near(r.ch, 1.0F), "a side does not leave the photo");
    r = dragged({}, size, {.x = 1, .y = 0}, -1000.0F, 0.0F, 0.0F, 32.0F);
    check(near(r.cw * 400.0F, 32.0F, 0.1F) && near((r.cx - r.cw / 2.0F), -0.5F), "a side stops at the smallest crop and the other side stays");
    const Recipe half = dragged({}, size, {.x = 1, .y = 1}, -200.0F, -150.0F, 0.0F, 32.0F);
    r = dragged(half, size, {}, 1000.0F, 20.0F, 0.0F, 32.0F);
    check(near(r.cx + r.cw / 2.0F, 0.5F) && near(r.cw, 0.5F) && near((r.cy - half.cy) * 300.0F, 20.0F, 0.1F), "the whole crop slides along an edge");
    r = dragged(half, size, {.x = 1, .y = 1}, 40.0F, 0.0F, 1.0F, 32.0F);
    const Size kept = resultSize(size, r);
    check(kept.width == kept.height && kept.width == 240, "a kept shape grows with the longer pull");
    r = shaped({}, size, 1.0F);
    check(resultSize(size, r).width == 300 && resultSize(size, r).height == 300, "a square is as large as the photo allows");
    r = shaped({}, size, 16.0F / 9.0F);
    check(resultSize(size, r).width == 400 && resultSize(size, r).height == 225, "16:9 is as large as the photo allows");
  }

  void straightenStaysInside() {
    for (const Size size : {Size{400, 300}, Size{300, 400}, Size{1000, 100}}) {
      for (float d = -45.0F; d <= 45.0F; d += 7.5F) {
        Recipe r;
        r.degrees = d;
        r = fitted(r, size);
        check(cropFits(r, size), "a straightened crop fits");
        check(near(r.cw, r.ch), "a straightened crop keeps its shape");
        check(d == 0.0F || (r.cw < 1.0F && r.cw > 0.05F), "a straightened crop is smaller");
        for (const Grip g : {Grip{1, 1}, Grip{-1, 0}, Grip{0, -1}, Grip{0, 0}}) {
          check(cropFits(dragged(r, size, g, 77.0F, -55.0F, 0.0F, 16.0F), size), "a drag on a straightened photo fits");
          check(cropFits(dragged(r, size, g, 77.0F, -55.0F, 1.5F, 16.0F), size) || g.x + g.y != 0, "a kept shape fits too");
        }
      }
    }
    // A white photo stays white to its corners: nothing outside it is ever sampled into the crop.
    const Size size{.width = 300, .height = 200};
    const std::vector<std::uint8_t> white(300UL * 200UL * 4UL, 255);
    Recipe r;
    r.degrees = 12.0F;
    r = fitted(r, size);
    const Picture p = render(white.data(), size, r, 3);
    bool all = true;
    for (const std::uint8_t v : p.rgba) {
      all = all && v == 255;
    }
    check(all, "a straightened white photo is white");
    // Clockwise: a spot right of the middle moves down.
    std::vector<std::uint8_t> spot(300UL * 200UL * 4UL, 0);
    for (std::size_t i = 3; i < spot.size(); i += 4) {
      spot[i] = 255;
    }
    for (int y = 98; y < 102; ++y) {
      for (int x = 198; x < 202; ++x) {
        spot[((static_cast<std::size_t>(y) * 300) + static_cast<std::size_t>(x)) * 4] = 255;
      }
    }
    Recipe turned;
    turned.degrees = 20.0F;
    turned.cw = turned.ch = 0.5F;
    turned = fitted(turned, size);
    const Picture q = render(spot.data(), size, turned, 1);
    long sumY = 0;
    long count = 0;
    for (int y = 0; y < q.height; ++y) {
      for (int x = 0; x < q.width; ++x) {
        if (q.rgba[((static_cast<std::size_t>(y) * static_cast<std::size_t>(q.width)) + static_cast<std::size_t>(x)) * 4] > 128) {
          sumY += y;
          ++count;
        }
      }
    }
    check(count > 0 && near(static_cast<float>(sumY) / static_cast<float>(count), (static_cast<float>(q.height) / 2.0F) + 17.1F, 1.5F),
          "straightening by a positive angle turns the photo clockwise");
  }

  void recipesFromFiles() {
    Recipe wild;
    wild.turns = -3;
    wild.degrees = std::nanf("");
    wild.cx = 90.0F;
    wild.cw = INFINITY;
    wild.grade.brightness = 40.0F;
    wild.grade.tint = -7.0F;
    wild.grade.look = 99;
    wild.grade.strength = -3.0F;
    const Recipe r = cleaned(wild, {.width = 40, .height = 30});
    check(r.turns == 1 && r.degrees == 0.0F && r.grade.brightness == 1.0F && r.grade.tint == -1.0F && r.grade.look == 0 && r.grade.strength == 1.0F && cropFits(r, {.width = 40, .height = 30}), "a wild recipe is brought into range");
    const Size one = resultSize({.width = 1, .height = 1}, r);
    check(one.width == 1 && one.height == 1, "a result has at least one pixel");
  }

  void lightKeepsTheEnds() {
    const Light none = light({});
    for (std::size_t i = 0; i < 256; ++i) {
      check(none.table[0][i] == i && none.table[1][i] == i && none.table[2][i] == i, "no light setting changes nothing");
    }
    for (const float v : {-1.0F, -0.4F, 0.3F, 1.0F}) {
      std::vector<Grade> grades{{.brightness = v, .contrast = 0.5F, .highlights = v, .shadows = v, .warmth = v, .tint = v},
                                {.highlights = -v, .shadows = v}};
      for (const GradeValue& value : kGradeValues) {
        Grade& g = grades.emplace_back();
        g.*value.at = value.at == &Grade::contrast ? std::abs(v) : v; // a lowered contrast flattens the ends on purpose
      }
      for (const Grade& g : grades) {
        for (const auto& channel : light(g).table) {
          check(channel[0] == 0 && channel[255] == 255, "black and white stay");
          for (std::size_t i = 1; i < 256; ++i) {
            check(channel[i] >= channel[i - 1], "darker stays darker");
          }
        }
      }
    }
    for (std::size_t look = 0; look < kLooks.size(); ++look) {
      const Light l = light({.look = static_cast<int>(look)});
      for (const auto& channel : l.table) {
        for (std::size_t i = 1; i < 256; ++i) {
          check(channel[i] >= channel[i - 1], "darker stays darker in a look");
        }
      }
      check(light({.brightness = 0.2F, .look = static_cast<int>(look), .strength = 0.0F}).table == light({.brightness = 0.2F}).table, "a look of no strength is none");
    }
    check(light({.color = 0.6F, .look = 6}).color == 0.0F, "a black and white look stays black and white");
    const auto at = [](const Grade& g, std::size_t channel, std::size_t v) { return static_cast<int>(light(g).table[channel][v]); };
    check(at({.brightness = 0.5F}, 1, 100) > 100 && at({.brightness = -0.5F}, 1, 100) < 100, "brighter and darker");
    check(at({.warmth = 0.6F}, 0, 128) > 128 && at({.warmth = 0.6F}, 2, 128) < 128, "warmer is more red and less blue");
    check(at({.tint = 0.6F}, 0, 128) > 128 && at({.tint = 0.6F}, 1, 128) < 128, "tint takes green for magenta");
    check(at({.shadows = 0.5F}, 1, 50) > 65 && std::abs(at({.shadows = 0.5F}, 1, 220) - 220) <= 2, "shadows lift the dark end alone");
    check(at({.highlights = -0.5F}, 1, 205) < 190 && std::abs(at({.highlights = -0.5F}, 1, 35) - 35) <= 2, "highlights pull the bright end alone");
  }

  void colorGoesToGrey() {
    const std::vector<std::uint8_t> two{200, 100, 40, 255, 90, 90, 90, 128};
    std::vector<std::uint8_t> out(two.size());
    applyLight(two.data(), out.data(), 2, light({.color = -1.0F}));
    check(out[0] == out[1] && out[1] == out[2] && out[0] == 123 && out[3] == 255, "no colour leaves the light of the colour");
    check(out[4] == 90 && out[7] == 128, "a grey stays as it is, and so does its alpha");
    applyLight(two.data(), out.data(), 2, light({.color = 0.5F}));
    check(out[0] > 200 && out[2] < 40 && out[4] == 90, "more colour moves away from grey");
  }

  void autoHelpsDarkPhotos() {
    const Size size{.width = 64, .height = 64};
    std::vector<std::uint8_t> dark;
    std::vector<std::uint8_t> good;
    for (int i = 0; i < 64 * 64; ++i) {
      const auto d = static_cast<std::uint8_t>(i % 90);
      const auto g = static_cast<std::uint8_t>(i % 256);
      dark.insert(dark.end(), {d, d, d, 255});
      good.insert(good.end(), {g, g, g, 255});
    }
    const Recipe helped = automatic({}, dark.data(), size);
    check(helped.grade.brightness > 0.2F && helped.grade.contrast > 0.1F, "a dark, flat photo gets brighter and stronger");
    const Recipe left = automatic({}, good.data(), size);
    check(std::abs(left.grade.brightness) < 0.1F && left.grade.contrast == 0.0F, "a good photo is left almost alone");
    const std::vector<std::uint8_t> clear(64UL * 64UL * 4UL, 0);
    check(automatic({}, clear.data(), size).untouched(), "a clear picture has no light to read");
  }

  void marksTurnWithThePhoto() {
    Recipe r;
    r.marks = {{.kind = Mark::Kind::Arrow, .points = {{.x = 0.1F, .y = 0.2F}, {.x = 0.3F, .y = -0.1F}}, .text = {}},
               {.kind = Mark::Kind::Box, .degrees = 5.0F, .points = {{.x = 0.1F, .y = 0.2F}, {.x = 0.05F, .y = 0.01F}}, .text = {}}};
    const Recipe once = turnedClockwise(r);
    check(once.marks[0].points[0] == Point{.x = -0.2F, .y = 0.1F}, "an arrow turns with the photo");
    check(once.marks[1].points[1] == Point{.x = 0.01F, .y = 0.05F} && once.marks[1].degrees == 5.0F, "a box keeps lying on its part of the photo");
    check(turnedClockwise(turnedClockwise(turnedClockwise(once))).marks == r.marks, "four turns bring every mark back");
    const Recipe other = mirrored(r);
    check(other.marks[0].points[0].x == -0.1F && other.marks[1].degrees == -5.0F && other.marks[1].points[1].x == 0.05F, "a mirror swaps sides, not sizes");
    check(mirrored(other).marks == r.marks, "two mirrors change nothing");

    r.marks.push_back({.kind = Mark::Kind::Pen, .points = {{.x = std::nanf(""), .y = 0.0F}}, .text = {}});
    r.marks.push_back({.kind = Mark::Kind::Blur, .points = {{}}, .text = {}});
    check(cleaned(r, {.width = 100, .height = 80}).marks.size() == 2, "a broken mark is left out");

    // A mark that can be drawn is never dropped: the photo would show what it hides.
    std::vector<Mark> far{{.kind = Mark::Kind::Solid, .points = {{.x = 0.0F, .y = 0.0F}, {.x = 9.0F, .y = 0.1F}}, .text = {}},
                          {.kind = Mark::Kind::Text, .points = {{.x = -7.0F, .y = 0.0F}}, .text = std::string(1999, 'a') + "\u00e9 and more"},
                          {.kind = Mark::Kind::Pen, .points = std::vector<Point>(kMostPoints + 5, Point{.x = 0.1F, .y = 0.1F}), .text = {}}};
    far = cleanedMarks(std::move(far));
    check(far.size() == 3 && far[0].points[1] == Point{.x = 2.0F, .y = 0.1F} && far[1].points[0].x == -2.0F && far[2].points.size() == kMostPoints,
          "a mark that reaches too far or is too long is made to fit");
    check(far[1].text == std::string(1999, 'a'), "a text is not cut inside a letter");
  }

  void smallerPictures() {
    // Two halves, the right one clear with a colour that must not show.
    std::vector<std::uint8_t> two;
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 8; ++x) {
        two.insert(two.end(), {x < 4 ? std::uint8_t{100} : std::uint8_t{250}, 20, 30, x < 4 ? std::uint8_t{255} : std::uint8_t{0}});
      }
    }
    const Picture half = shrunk(two.data(), {.width = 8, .height = 4}, 2, 1);
    check(half.width == 2 && half.height == 1 && half.rgba == std::vector<std::uint8_t>{100, 20, 30, 255, 0, 0, 0, 0}, "each half gives its own pixel");
    const Picture one = shrunk(two.data(), {.width = 8, .height = 4}, 1, 1);
    check(one.rgba == std::vector<std::uint8_t>{100, 20, 30, 128}, "a clear half lends no colour");
    const Picture same = preview(two.data(), {.width = 8, .height = 4}, 100);
    check(same.width == 8 && same.height == 4 && same.rgba == std::vector<std::uint8_t>([&] { auto v = two; for (std::size_t i = 0; i < v.size(); i += 4) { if (v[i + 3] == 0) { v[i] = v[i + 1] = v[i + 2] = 0; } } return v; }()), "a small photo is its own preview");
    const Picture small = preview(two.data(), {.width = 8, .height = 4}, 4);
    check(small.width == 4 && small.height == 2, "the longer side sets the size");
  }

  // A raw photo: what the shown picture lost in a window's white is there for the lights to bring back.
  void rawReachesFurther() {
    const auto step = [](float v) { return static_cast<std::uint8_t>(std::lround(std::log2(1.0F + (64.0F * v)) / 8.005625F * 255.0F)); };
    const Size size{.width = 6, .height = 1};
    // Two greys, then white where the raw data has twice as much and has nothing to say, black where it has a little.
    const std::vector<std::uint8_t> shown{100, 100, 100, 255, 100, 100, 100, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0, 0, 0, 255, 0, 0, 0, 255};
    const std::uint8_t grey = step(0.13F);
    const std::uint8_t sky = step(2.0F);
    const std::uint8_t cloud = step(1.4F);
    const std::uint8_t night = step(0.004F);
    const std::vector<std::uint8_t> past{grey, grey, grey, 255, grey, grey, grey, 255, cloud, cloud, sky, 255, 0, 0, 0, 0, night, night, night, 255, 0, 0, 0, 0};
    const float top = topOf(past.data(), size);
    check(top > 1.5F && top <= 3.0F, "the lightest value is found");
    const Beyond beyond{.rgba = past.data(), .top = top};
    check(render(shown.data(), size, {}, 1, beyond).rgba == shown, "untouched, it stays as shown");
    Recipe darker;
    darker.grade.highlights = -1.0F;
    const auto with = render(shown.data(), size, darker, 1, beyond).rgba;
    const auto without = render(shown.data(), size, darker, 1).rgba;
    check(with[8] < without[8] - 10 && with[10] > with[8], "Highlights bring the sky back, with its blue");
    check(with[12] < with[10] && with[12] > with[0] && with[12] == with[14], "where the raw data says nothing, white is under what lies past it");
    check(std::abs(with[0] - without[0]) <= 2, "a middle grey is no different");
    Recipe lighter;
    lighter.grade.shadows = 1.0F;
    check(render(shown.data(), size, lighter, 1, beyond).rgba[16] > render(shown.data(), size, lighter, 1).rgba[16], "Shadows find what was black");
    Recipe turned = darker;
    turned.turns = 2;
    check(render(shown.data(), size, turned, 1, beyond).rgba[(3 * 4)] == with[8], "turned, each pixel keeps its own");
    check(recovered({}) == 0.0F && recovered({.highlights = -1.0F}) == 1.0F && recovered({.highlights = 1.0F}) == 0.0F, "only a light that darkens brings back");
    // Taken out of the photo, a place has no raw data of its own.
    Picture filling{.rgba = std::vector<std::uint8_t>(4, 255), .width = 1, .height = 1};
    Recipe patched = darker;
    patched.patches.push_back(std::make_shared<const Patch>(Patch{.x = 2, .picture = std::move(filling)}));
    check(render(shown.data(), size, patched, 1, beyond).rgba[8] == with[12], "a filled place shows its filling");
  }
} // namespace

TEST_MAIN(photo_edit) {
  turnsAndMirrors();
  turnsKeepTheCrop();
  dragsStopAtTheEdge();
  straightenStaysInside();
  recipesFromFiles();
  lightKeepsTheEnds();
  colorGoesToGrey();
  autoHelpsDarkPhotos();
  marksTurnWithThePhoto();
  smallerPictures();
  rawReachesFurther();
  if (failures == 0) {
    std::puts("photo_edit: ok");
  }
  return failures == 0 ? 0 : 1;
}
