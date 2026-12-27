#include "capture/still_layout.h"

#include <algorithm>
#include <cmath>

namespace capture {

  namespace {

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    using Plans = std::expected<std::vector<PlannedPicture>, std::string>;

    int floorOf(double value) { return static_cast<int>(std::floor(value)); }
    int ceilOf(double value) { return static_cast<int>(std::ceil(value)); }

    picture::Box wholeSource(const picture::Source& source) {
      return {.x = 0, .y = 0, .width = source.uprightWidth(), .height = source.uprightHeight()};
    }

    // A logical point is at `k` times itself plus the offset in the picture.
    std::optional<picture::Layer>
    pointerLayer(const Scene& scene, double k, double offsetX, double offsetY, int width, int height) {
      if (!scene.pointer || scene.screens.empty()) {
        return std::nullopt;
      }
      const Scene::Pointer& pointer = *scene.pointer;
      // The screen that the pointer is on: its position is rounded, so the nearest one.
      const auto distance = [&](const Scene::Screen& screen) {
        const LogicalRect& area = screen.logical;
        return std::max({area.x - pointer.x, 0, pointer.x - (area.x + area.width - 1)})
            + std::max({area.y - pointer.y, 0, pointer.y - (area.y + area.height - 1)});
      };
      const double ratio = k / std::ranges::min_element(scene.screens, {}, distance)->scale;
      const picture::Source& sprite = scene.sources[pointer.source];
      const picture::Box target{
          .x = static_cast<int>(std::lround(pointer.x * k + offsetX - pointer.hotspotX * ratio)),
          .y = static_cast<int>(std::lround(pointer.y * k + offsetY - pointer.hotspotY * ratio)),
          .width = static_cast<int>(std::lround(sprite.uprightWidth() * ratio)),
          .height = static_cast<int>(std::lround(sprite.uprightHeight() * ratio)),
      };
      if (target.x >= width || target.y >= height || target.x + target.width <= 0 || target.y + target.height <= 0) {
        return std::nullopt;
      }
      return picture::Layer{.source = pointer.source, .part = wholeSource(sprite), .target = target};
    }

    PlannedPicture wholeScreen(const Scene& scene, const Scene::Screen& screen) {
      const picture::Box whole = wholeSource(scene.sources[screen.source]);
      return {
          .output = {},
          .layout =
              {
                  .width = whole.width,
                  .height = whole.height,
                  .layers = {{.source = screen.source, .part = whole, .target = whole}},
              },
          .pointer = pointerLayer(
              scene, screen.scale, -screen.logical.x * screen.scale, -screen.logical.y * screen.scale, whole.width,
              whole.height
          ),
          .scale = screen.scale,
      };
    }

    double highestScale(const std::vector<const Scene::Screen*>& screens) {
      double scale = 0.0;
      for (const Scene::Screen* screen : screens) {
        scale = std::max(scale, screen->scale);
      }
      return scale;
    }

    Plans allScreens(const Scene& scene) {
      if (scene.screens.size() == 1) {
        return std::vector{wholeScreen(scene, scene.screens.front())};
      }
      std::vector<const Scene::Screen*> screens;
      int left = scene.screens.front().logical.x;
      int top = scene.screens.front().logical.y;
      for (const Scene::Screen& screen : scene.screens) {
        screens.push_back(&screen);
        left = std::min(left, screen.logical.x);
        top = std::min(top, screen.logical.y);
      }
      const double scale = highestScale(screens);
      picture::Layout layout;
      for (const Scene::Screen& screen : scene.screens) {
        const int x = screen.logical.x - left;
        const int y = screen.logical.y - top;
        picture::Box target{.x = floorOf(x * scale), .y = floorOf(y * scale), .width = 0, .height = 0};
        target.width = ceilOf((x + screen.logical.width) * scale) - target.x;
        target.height = ceilOf((y + screen.logical.height) * scale) - target.y;
        layout.width = std::max(layout.width, target.x + target.width);
        layout.height = std::max(layout.height, target.y + target.height);
        layout.layers.push_back(
            {.source = screen.source, .part = wholeSource(scene.sources[screen.source]), .target = target}
        );
      }
      auto pointer = pointerLayer(scene, scale, -left * scale, -top * scale, layout.width, layout.height);
      return std::vector{
          PlannedPicture{.output = {}, .layout = std::move(layout), .pointer = pointer, .scale = scale}
      };
    }

    // The buffer pixels of the screen under the logical rectangle, which lies on it.
    picture::Box pixelsUnder(const Scene& scene, const Scene::Screen& screen, const LogicalRect& area) {
      const picture::Source& source = scene.sources[screen.source];
      const int x = area.x - screen.logical.x;
      const int y = area.y - screen.logical.y;
      const int left = std::clamp(floorOf(x * screen.scale), 0, source.uprightWidth());
      const int top = std::clamp(floorOf(y * screen.scale), 0, source.uprightHeight());
      const int right = std::clamp(ceilOf((x + area.width) * screen.scale), left, source.uprightWidth());
      const int bottom = std::clamp(ceilOf((y + area.height) * screen.scale), top, source.uprightHeight());
      return {.x = left, .y = top, .width = right - left, .height = bottom - top};
    }

    Plans area(const Scene& scene, const LogicalRect& region) {
      struct Piece {
        const Scene::Screen* screen;
        LogicalRect area;
      };
      std::vector<Piece> pieces;
      std::vector<const Scene::Screen*> screens;
      for (const Scene::Screen& screen : scene.screens) {
        const LogicalRect& on = screen.logical;
        const int left = std::max(region.x, on.x);
        const int top = std::max(region.y, on.y);
        const int right = std::min(region.x + region.width, on.x + on.width);
        const int bottom = std::min(region.y + region.height, on.y + on.height);
        if (right > left && bottom > top) {
          pieces.push_back({&screen, {.x = left, .y = top, .width = right - left, .height = bottom - top}});
          screens.push_back(&screen);
        }
      }
      if (pieces.empty()) {
        return std::unexpected("the selected area is not on a screen");
      }

      // On one screen the picture is exactly that screen's pixels.
      if (pieces.size() == 1) {
        const Scene::Screen& screen = *pieces.front().screen;
        const picture::Box part = pixelsUnder(scene, screen, pieces.front().area);
        const picture::Box target{.x = 0, .y = 0, .width = part.width, .height = part.height};
        auto pointer = pointerLayer(
            scene, screen.scale, -screen.logical.x * screen.scale - part.x, -screen.logical.y * screen.scale - part.y,
            part.width, part.height
        );
        return std::vector{PlannedPicture{
            .output = {},
            .layout =
                {
                    .width = part.width,
                    .height = part.height,
                    .layers = {{.source = screen.source, .part = part, .target = target}},
                },
            .pointer = pointer,
            .scale = screen.scale,
        }};
      }

      const double scale = highestScale(screens);
      picture::Layout layout{
          .width = ceilOf(region.width * scale), .height = ceilOf(region.height * scale), .layers = {}
      };
      for (const Piece& piece : pieces) {
        const int x = piece.area.x - region.x;
        const int y = piece.area.y - region.y;
        picture::Box target{.x = floorOf(x * scale), .y = floorOf(y * scale), .width = 0, .height = 0};
        target.width = ceilOf((x + piece.area.width) * scale) - target.x;
        target.height = ceilOf((y + piece.area.height) * scale) - target.y;
        layout.layers.push_back(
            {.source = piece.screen->source, .part = pixelsUnder(scene, *piece.screen, piece.area), .target = target}
        );
      }
      auto pointer = pointerLayer(scene, scale, -region.x * scale, -region.y * scale, layout.width, layout.height);
      return std::vector{
          PlannedPicture{.output = {}, .layout = std::move(layout), .pointer = pointer, .scale = scale}
      };
    }

  } // namespace

  Plans planPictures(const Scene& scene, const capture_session::Target& target) {
    if (scene.screens.empty()) {
      return std::unexpected("there is no screen to capture");
    }
    return std::visit(
        Overload{
            [&](const capture_session::AreaTarget& picked) -> Plans { return area(scene, picked.rect); },
            [&](const capture_session::WindowTarget& picked) -> Plans {
              const auto window = std::ranges::find(scene.windows, picked.identifier, &Scene::Window::identifier);
              if (window == scene.windows.end()) {
                return std::unexpected("the window is not on screen");
              }
              const picture::Box whole = wholeSource(scene.sources[window->source]);
              // The compositor draws a window at the highest scale of the screens that it lies on.
              std::vector<const Scene::Screen*> under;
              for (const Scene::Screen& screen : scene.screens) {
                const LogicalRect& on = screen.logical;
                const LogicalRect& box = window->box;
                if (box.x < on.x + on.width && on.x < box.x + box.width && box.y < on.y + on.height
                    && on.y < box.y + box.height) {
                  under.push_back(&screen);
                }
              }
              if (under.empty()) {
                return std::unexpected("the window is not on screen");
              }
              return std::vector{PlannedPicture{
                  .output = {},
                  .layout =
                      {
                          .width = whole.width,
                          .height = whole.height,
                          .layers = {{.source = window->source, .part = whole, .target = whole}},
                      },
                  .pointer = std::nullopt,
                  .scale = highestScale(under),
              }};
            },
            [&](const capture_session::ScreenTarget& picked) -> Plans {
              const auto screen = std::ranges::find(scene.screens, picked.output, &Scene::Screen::name);
              if (screen == scene.screens.end()) {
                return std::unexpected("the screen is not there any more");
              }
              return std::vector{wholeScreen(scene, *screen)};
            },
            [&](const capture_session::AllScreensTarget&) -> Plans { return allScreens(scene); },
            [](const capture_session::PageTarget&) -> Plans {
              return std::unexpected("a whole page is taken by scrolling, not from a still");
            },
            [&](const capture_session::EachScreenTarget&) -> Plans {
              std::vector<PlannedPicture> pictures;
              for (const Scene::Screen& screen : scene.screens) {
                pictures.push_back(wholeScreen(scene, screen));
                pictures.back().output = screen.name;
              }
              return pictures;
            },
        },
        target
    );
  }

} // namespace capture
