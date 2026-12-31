#pragma once

#include "core/timer_manager.h"
#include "render/core/wallpaper_types.h"
#include "wallpaper/live_pace.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class LiveArtNode;
class LiveSceneNode;
class Node;
class Surface;

namespace live {
  class Art;
  struct Box;
  struct Scene;
}

// Plays an animated SVG, or a live wallpaper of our own, over the still of it that a surface shows already. The file is
// read on the worker once the surface has its size; until then, and for a file where nothing moves or that cannot be
// read, the still stays.
//
// It draws a frame of an SVG only once something moved by about half a pixel, and none of either while the surface is
// covered, off or locked: the owner calls tick() from the surface's frame tick (FrameTicks::OnRequest), which stops there.
class LivePicture {
public:
  // `parent` holds the still and nothing above it; the picture fades in over it.
  LivePicture(Surface& surface, Node& parent);
  ~LivePicture();
  LivePicture(const LivePicture&) = delete;
  LivePicture& operator=(const LivePicture&) = delete;

  // The file whose still is shown; empty while a change of the wallpaper runs.
  void show(const std::string& path, WallpaperFillMode fillMode);
  void setPace(const LivePace& pace);
  // True when it drew a new frame.
  bool tick();
  // What stands in front of a clock in the frame drawn last (live::Art::front). False while nothing plays or nothing
  // in it stands in front.
  [[nodiscard]] bool front(const live::Box& box, std::vector<std::uint8_t>& out) const;

  // Something draws over all of it: no frame until it does no more.
  void setCovered(bool covered);
  // The scene went with the old context.
  void onGpuReset();

  [[nodiscard]] bool shown() const noexcept;

  // The files it may play, by name.
  [[nodiscard]] static bool takes(const std::string& path);

private:
  void read();
  void readArt();
  void start(std::shared_ptr<const live::Scene> scene);
  void start(std::shared_ptr<live::Art> art);
  void begin();
  void setSeconds();
  void drop();
  void next();
  void after(double seconds);

  Surface& m_surface;
  Node& m_parent;
  // Owned by m_parent; one of them at most.
  LiveSceneNode* m_scene = nullptr;
  LiveArtNode* m_art = nullptr;
  std::string m_path;
  WallpaperFillMode m_fillMode = WallpaperFillMode::Crop;
  LivePace m_pace;
  int m_width = 0; // px the scene was read for, or is being read for
  int m_height = 0;
  std::shared_ptr<int> m_reading; // alive token of the read under way
  bool m_covered = false;
  bool m_still = false;           // read: nothing to play in it
  double m_seconds = 0.0;
  double m_shownFor = 0.0; // s, while it fades in
  std::optional<std::chrono::steady_clock::time_point> m_lastTick;
  std::chrono::steady_clock::time_point m_due; // when the frame after the last may come
  Timer m_next;
};
