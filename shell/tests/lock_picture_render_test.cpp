#include "render/animation/animation_manager.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_search.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// The Picture layout with the real clock font: where the time goes in made-up pictures, that no minute gets hidden
// there, and what stands on the screen at rest and while the user unlocks.
namespace {

  constexpr AuthClockOptions kClock{.style = "flex", .color = "white", .material = "glass"};

  SpotScene scene(
      float sw, float sh, const std::function<int(float, float)>& luma, const std::function<bool(float, float)>& front
  ) {
    SpotScene out{.columns = static_cast<int>(sw / sh * kSpotRows), .rows = kSpotRows};
    for (int y = 0; y < out.rows; ++y) {
      for (int x = 0; x < out.columns; ++x) {
        const float u = (static_cast<float>(x) + 0.5F) / static_cast<float>(out.columns);
        const float v = (static_cast<float>(y) + 0.5F) / static_cast<float>(out.rows);
        out.luma.push_back(static_cast<std::uint8_t>(std::clamp(luma(u, v), 0, 255)));
        out.front.push_back(front(u, v) ? 255 : 0);
      }
    }
    return out;
  }

  ClockState clockState(const char* time) {
    AuthColumn::State state;
    fillAuthClock(state, kClock, 0, 0);
    state.clockLines = {time};
    state.date = "Wednesday, 30 December";
    return state;
  }

  // The most that `front` covers of a digit of the drawn clock, over all ten digits.
  float mostHidden(
      Renderer& renderer, AuthColumn& column, const AuthColumn::State& state, const AuthPlacement& place,
      const SpotScene& on, float sw, float sh
  ) {
    float most = 0.0F;
    for (char digit = '0'; digit <= '9'; ++digit) {
      AuthColumn::State shown = state;
      shown.clockLines = {std::string{digit, digit, ':', digit, digit}};
      column.setState(shown);
      column.layout(renderer, place, sw, 1.0F);
      const GlassCoverage face = column.clockGlassMask(renderer);
      float ink = 0.0F;
      float hidden = 0.0F;
      for (int y = 0; y < face.pixelHeight; ++y) {
        for (int x = 0; x < face.pixelWidth; ++x) {
          const auto at = static_cast<std::size_t>(y) * static_cast<std::size_t>(face.pixelWidth) + static_cast<std::size_t>(x);
          const float screenX = static_cast<float>(face.x) + static_cast<float>(x);
          const float screenY = static_cast<float>(face.y) + static_cast<float>(y);
          const int cx = std::clamp(static_cast<int>(screenX / sw * static_cast<float>(on.columns)), 0, on.columns - 1);
          const int cy = std::clamp(static_cast<int>(screenY / sh * static_cast<float>(on.rows)), 0, on.rows - 1);
          const float a = static_cast<float>(face.alpha[at]) / 255.0F;
          ink += a;
          hidden += on.front[static_cast<std::size_t>(cy) * static_cast<std::size_t>(on.columns) + static_cast<std::size_t>(cx)]
                  != 0
              ? a
              : 0.0F;
        }
      }
      most = std::max(most, hidden / std::max(1.0F, ink));
    }
    column.setState(state);
    column.layout(renderer, place, sw, 1.0F);
    return most;
  }

} // namespace

TEST_MAIN(lock_picture_render) {
  GlSharedContext shared;
  shared.initializeSurfaceless();
  RenderContext context;
  context.initialize(shared);

  struct Case {
    const char* name;
    float sw;
    float sh;
    ClockSpot::Kind kind;
    std::function<int(float, float)> luma;
    std::function<bool(float, float)> front;
  };
  const auto sky = [](float /*u*/, float v) { return static_cast<int>(200.0F - v * 60.0F); };
  const auto busy = [](float u, float v) {
    return (static_cast<int>(u * 60.0F) + static_cast<int>(v * 40.0F)) % 2 == 0 ? 40 : 210;
  };
  const auto over = [](auto shape) {
    return [shape](float u, float v) { return shape(u, v) ? 40 : static_cast<int>(200.0F - v * 60.0F); };
  };
  const auto hill = [](float u, float v) { return v > 0.46F + 1.6F * (u - 0.5F) * (u - 0.5F); };
  const auto tall = [](float u, float v) { return v > 0.40F + 0.4F * (u - 0.5F) * (u - 0.5F); };
  const auto nothing = [](float /*u*/, float /*v*/) { return false; };
  const std::vector<Case> cases{
      // A hill whose top reaches into the open sky.
      {"hill", 1920, 1080, ClockSpot::Kind::Behind, over(hill), hill},
      // The front starts in the middle of a table: no letter ends there.
      {"table", 1920, 1080, ClockSpot::Kind::Open, sky, [](float /*u*/, float v) { return v > 0.46F; }},
      {"nothing in front", 1920, 1080, ClockSpot::Kind::Open, sky, nothing},
      {"portrait hill", 1080, 1920, ClockSpot::Kind::Behind, over(tall), tall},
      {"wide", 3440, 1440, ClockSpot::Kind::Open, sky, nothing},
      // Something stands everywhere: the time goes over it.
      {"full", 1920, 1080, ClockSpot::Kind::Over, busy, [](float /*u*/, float /*v*/) { return true; }},
  };
  for (const Case& one : cases) {
    RenderTarget target;
    target.createOffscreen(context);
    target.setContentScale(1.0F);
    const auto w = static_cast<std::uint32_t>(one.sw);
    const auto h = static_cast<std::uint32_t>(one.sh);
    target.setLogicalSize(w, h);
    target.resize(w, h);
    Renderer& renderer = target.renderer();
    const SpotScene on = scene(one.sw, one.sh, one.luma, one.front);
    ClockState look = clockState("10:09");
    const ClockSearch search = clockSearch(renderer, look, kClock, {.sw = one.sw, .sh = one.sh});
    const auto from = std::chrono::steady_clock::now();
    const ClockSpot spot = search.run(on, {});
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from);
    std::printf(
        "%s: kind %d, %d px at %d, %d, cut %zu, date %d, %d, %lld ms\n", one.name, static_cast<int>(spot.kind),
        static_cast<int>(spot.size), static_cast<int>(spot.x), static_cast<int>(spot.y), spot.cut,
        static_cast<int>(spot.dateX), static_cast<int>(spot.dateY), static_cast<long long>(took.count())
    );
    TEST_CHECK(spot.kind == one.kind);
    if (one.kind == ClockSpot::Kind::Behind) {
      // Where the digits do not read behind the front, the next best place gets its turn; with none left, the time
      // stands clear of the front.
      int asked = 0;
      const ClockSpot next = search.run(on, [&](std::span<const GlassCoverage> every) {
        TEST_CHECK(every.size() == 10 && !every.front().alpha.empty());
        return ++asked > 1;
      });
      TEST_CHECK(
          std::tie(next.kind, next.cut, next.size, next.x, next.y)
          != std::tie(spot.kind, spot.cut, spot.size, spot.x, spot.y)
      );
      TEST_CHECK(search.run(on, [](std::span<const GlassCoverage>) { return false; }).kind != ClockSpot::Kind::Behind);
    }

    // Where the user put it: there, in the look and the size they gave it, whatever hides it and however near an edge.
    const auto put = [&](ClockAt at, float size) {
      const ClockSearch fixed = clockSearch(renderer, look, kClock, {.sw = one.sw, .sh = one.sh, .size = size, .at = at});
      TEST_CHECK(fixed.looks.size() == 1);
      return fixed.run(on, [](std::span<const GlassCoverage>) { return false; });
    };
    const ClockSpot put1 = put({.x = 400, .y = 450}, 160.0F);
    TEST_CHECK(put1.cut == 0 && std::abs(put1.x - one.sw * 0.4F) <= 1.0F && put1.size == 160.0F);
    TEST_CHECK(put1.y < one.sh * 0.45F && put1.y + put1.size > one.sh * 0.45F);
    const ClockSpot corner = put({.x = 0, .y = 1000}, 900.0F);
    TEST_CHECK(corner.x == 0.0F && corner.y < one.sh && corner.y + corner.size > one.sh && corner.size == 900.0F);
    const bool covered = one.kind == ClockSpot::Kind::Over;
    TEST_CHECK(!covered || put1.kind == ClockSpot::Kind::Behind);

    Node root;
    root.setSize(one.sw, one.sh);
    AnimationManager animations;
    AuthColumn column;
    column.build(root, animations);
    AuthColumn::State state;
    static_cast<ClockState&>(state) = look;
    state.clockWeight = search.looks[spot.cut].weight;
    state.clockVariations = search.looks[spot.cut].variations;
    state.user = "Asha";
    state.placeholder = "Password";
    const AuthPlacementInput input{
        .layout = AuthLayout::Picture, .sw = one.sw, .sh = one.sh, .scale = 1, .media = true, .spot = spot
    };
    const AuthPlacement place = placeAuth(input);
    column.setState(state);
    column.setUnlocking(false, true);
    column.layout(renderer, place, one.sw, 1.0F);

    // The digits keep to their band and to the screen, whatever the time, and stay readable.
    const GlassCoverage mask = column.clockGlassMask(renderer);
    TEST_CHECK(!mask.alpha.empty());
    const AuthClockBand band = pictureClockBand(one.sh, 1.0F, false);
    constexpr float kEdge = kGlassShapeMargin + 12.0F;
    TEST_CHECK(static_cast<float>(mask.y) + kEdge >= band.top);
    TEST_CHECK(static_cast<float>(mask.y + mask.height) - kEdge <= band.bottom);
    TEST_CHECK(mask.x >= 0 && static_cast<float>(mask.x + mask.width) <= one.sw);
    const float hidden = mostHidden(renderer, column, state, place, on, one.sw, one.sh);
    if (spot.kind == ClockSpot::Kind::Behind) {
      TEST_CHECK(hidden > 0.02F && hidden < 0.30F);
    } else if (spot.kind == ClockSpot::Kind::Open) {
      TEST_CHECK(hidden < 0.05F);
    }
    // At rest the field is away and the media card has its place; unlocking, the other way round. The clock stays.
    TEST_CHECK(!column.capsuleHit(place.capsule.x + 100.0F, place.capsule.y + 10.0F));
    TEST_CHECK(column.restLayer().visible() && !place.media.empty());
    column.setUnlocking(true, true);
    TEST_CHECK(column.capsuleHit(place.capsule.x + 100.0F, place.capsule.y + 10.0F));
    TEST_CHECK(!column.restLayer().visible());
    TEST_CHECK(column.clockGlassOpacity() == 1.0F && column.clockGlassMask(renderer) == mask);
    // A clock put where the field comes makes room for it, and is back at rest.
    AuthPlacementInput low = input;
    low.spot = put({.x = 500, .y = 815}, 160.0F);
    column.layout(renderer, placeAuth(low), one.sw, 1.0F);
    TEST_CHECK(column.clockGlassOpacity() == 0.0F);
    column.setUnlocking(false, true);
    TEST_CHECK(column.clockGlassOpacity() == 1.0F);
    column.setUnlocking(true, true);
    column.layout(renderer, place, one.sw, 1.0F);
    // A ringing call's card over the digits: no glass, which the compositor would draw over the card.
    column.setCardOver({static_cast<float>(mask.x), static_cast<float>(mask.y), 200.0F, 200.0F});
    TEST_CHECK(column.clockGlassMask(renderer).alpha.empty());
    if (const char* dir = std::getenv("LOCK_PICTURE_SHOTS"); dir != nullptr) {
      std::vector<std::uint8_t> pixels(std::size_t{w} * h * 4);
      (void)context.renderScene(target, &root);
      TEST_CHECK(context.readPixels(target, pixels));
      std::ofstream(std::string(dir) + "/" + one.name + ".rgba", std::ios::binary)
          .write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    }
    target.destroy();
  }
  return 0;
}
