#pragma once

#include "shell/auth/clock_depth.h"

#include <array>
#include <memory>
#include <span>

class Image;
class Renderer;

// What of the wallpaper stands in front of a widget's pictures (DesktopWidget::pictures), cut out as they are drawn: a
// picture that moves needs no new cut.
class PictureDepth {
public:
  explicit PictureDepth(std::unique_ptr<ClockDepth> depth);
  ~PictureDepth();
  PictureDepth(const PictureDepth&) = delete;
  PictureDepth& operator=(const PictureDepth&) = delete;

  // Before each frame, after the layout. No wallpaper: nothing stands in front.
  void sync(Renderer& renderer, const ClockBackdrop& backdrop, std::span<Image* const> pictures);
  // The wallpaper is drawn blurred: the pictures are whole until it is sharp again.
  void setWhole(bool whole, std::span<Image* const> pictures);
  // Nobody sees them: frees the texture until the next sync().
  void drop(std::span<Image* const> pictures);
  void forget() { m_depth->forget(); }
  [[nodiscard]] ClockDepth::Answer answer() const { return m_depth->answer(); }

private:
  void cut(std::span<Image* const> pictures) const;

  std::unique_ptr<ClockDepth> m_depth;
  std::shared_ptr<const TextureHandle> m_front;
  // The screen on the surface: x, y, width, height.
  std::array<float, 4> m_screen{};
  bool m_whole = false;
};
