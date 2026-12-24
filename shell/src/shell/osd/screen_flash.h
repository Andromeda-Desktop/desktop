#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "wayland/layer_surface.h"

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

class Box;
class RenderContext;
class WaylandConnection;

// Photosensitivity: at most two flashes start within any second, and none while one still shows.
class FlashLimit {
public:
  [[nodiscard]] bool admit(std::chrono::steady_clock::time_point now);

private:
  std::optional<std::chrono::steady_clock::time_point> m_last;
  std::optional<std::chrono::steady_clock::time_point> m_beforeLast;
};

// Flash the screen on alerts: one soft fade over every output, click-through, gone when it ends. It is the same with
// motion reduced or animations off, since nothing moves.
class ScreenFlash {
public:
  ScreenFlash() = default;
  ScreenFlash(const ScreenFlash&) = delete;
  ScreenFlash& operator=(const ScreenFlash&) = delete;

  void initialize(WaylandConnection& wayland, RenderContext* renderContext);
  void onOutputChange() { destroy(); }
  void flash();

private:
  struct Instance {
    std::unique_ptr<LayerSurface> surface;
    AnimationManager animations;
    std::unique_ptr<Node> sceneRoot;
    Box* tint = nullptr;
    bool started = false;
  };

  void prepareFrame(Instance& inst);
  void destroy();

  WaylandConnection* m_wayland = nullptr;
  RenderContext* m_renderContext = nullptr;
  FlashLimit m_limit;
  std::vector<std::unique_ptr<Instance>> m_instances;
  // Removes the surfaces; also those of an output that draws no frames, whose fade would never end.
  Timer m_end;
};
