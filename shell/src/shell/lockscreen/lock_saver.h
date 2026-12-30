#pragma once

#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/shared_texture_cache.h"
#include "render/core/wallpaper_types.h"
#include "shell/auth/clock_view.h"
#include "wallpaper/live_picture.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>

class Node;
class RenderBackend;
class Renderer;
class Surface;
class WallpaperNode;

// The screensaver of the lock screen: a look of the lock surface itself, so nothing about the lock depends on it. What
// the lock shows fades away and leaves its wallpaper, with the lock screen's own clock and what stands in front of it,
// or a picture of the saver's own, with a clock of the saver's in the same place.
// Everything faded is not drawn at all.
class LockSaver {
public:
  // `background` holds the wallpaper, `content` what fades; the clock goes above both, into `root`.
  LockSaver(Surface& surface, Node& root, Node& background, Node& content, AnimationManager& animations);
  ~LockSaver();
  LockSaver(const LockSaver&) = delete;
  LockSaver& operator=(const LockSaver&) = delete;

  // Runs when shown() moved.
  void setOnMove(std::function<void()> callback) { m_onMove = std::move(callback); }
  // The saver's own picture; empty: the lock screen's wallpaper stays.
  void setPicture(const std::string& path) { m_path = path; }
  // `lockHas`: the lock screen has a clock that can stay.
  void setClock(bool shown, bool lockHas) {
    m_clockShown = shown;
    m_lockHasClock = lockHas;
  }
  void setPace(const LivePace& pace);

  // Comes in once its picture is ready; without one that loads it keeps the lock screen's.
  void show(SharedTextureCache* textures, RenderBackend* backend, const TextureCoverage& coverage);
  void hide(bool instant = false);
  [[nodiscard]] bool wanted() const noexcept { return m_wanted; }
  // 0 to 1.
  [[nodiscard]] float shown() const noexcept { return m_shown; }
  // The lock screen's clock goes: the saver draws its own, or none.
  [[nodiscard]] bool takesClock() const noexcept { return m_takesClock; }
  // Its own picture hides the lock screen's.
  [[nodiscard]] bool coversWallpaper() const noexcept { return m_shown >= 1.0F && m_picture != nullptr; }

  void layout(
      Renderer& renderer, float width, float height, WallpaperFillMode fillMode, const Color& fill,
      const ClockState& clock, const ClockPlacement& place
  );
  void tick() {
    if (m_live != nullptr) {
      m_live->tick();
    }
  }
  void onGpuReset();

private:
  void start();
  void apply(float shown);
  void dropPicture();

  Surface& m_surface;
  Node& m_background;
  Node& m_content;
  AnimationManager& m_animations;
  Node* m_clockLayer = nullptr;
  ClockView m_clock;
  bool m_clockShown = true;
  bool m_lockHasClock = false;
  bool m_takesClock = true;
  std::string m_path;
  LivePace m_pace;
  SharedTextureCache::Lease m_lease;
  Node* m_layer = nullptr; // m_picture and what plays over it
  WallpaperNode* m_picture = nullptr;
  std::unique_ptr<LivePicture> m_live;
  bool m_wanted = false;
  float m_shown = 0.0F;
  AnimationManager::Id m_fade = 0;
  std::chrono::steady_clock::time_point m_since;
  std::function<void()> m_onMove;
};
