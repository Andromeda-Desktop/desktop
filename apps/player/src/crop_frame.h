#pragma once

#include "cut_view.h"
#include "render/scene/node.h"
#include "ui/files/photo_edit.h"

#include <array>
#include <functional>
#include <string>

class Box;
class Flex;
class InputArea;
class Label;

// The shape a crop keeps while it is dragged, as width to height.
struct CropShape {
  int across = 0; // both 0: any shape; both below 0: the video's own
  int down = 0;
  bool operator==(const CropShape&) const = default;
  static constexpr CropShape free() { return {}; }
  static constexpr CropShape original() { return {-1, -1}; }
  [[nodiscard]] CropShape turned() const { return {down, across}; }
  // 0 for any; `width` and `height` of the turned video.
  [[nodiscard]] float ratio(int width, int height) const;
  [[nodiscard]] std::string name() const;
};

// The part of the video that stays, as a frame over its picture: the one of the photo editor, by its look and its hands.
// What is left out is dark. The node lies over the picture and a little around it.
class CropFrame final : public Node {
public:
  struct Host {
    std::function<void()> begin; // the frame was taken hold of
    std::function<void(const video_cut::View&)> change;
    std::function<void()> end;
  };
  CropFrame(float scale, Host host);

  // How far the node reaches past the picture: a side can be caught from outside.
  [[nodiscard]] static float reach(float scale);
  // `width` and `height` of the video as it is seen without a turn of ours. True when anything changed.
  bool show(int width, int height, const video_cut::View& view, const CropShape& shape);
  // With the keyboard, by a hundredth of the longer side: the frame, or its lower right corner.
  void nudge(float dx, float dy, bool size);
  [[nodiscard]] bool dragging() const noexcept { return m_dragging; }
  [[nodiscard]] InputArea* area() const noexcept { return m_area; }

  // The largest part of a shape around the middle of the present one.
  [[nodiscard]] static video_cut::View shaped(int width, int height, const video_cut::View& view, const CropShape& shape);
  // A quarter more, or three: the same part of the video stays.
  [[nodiscard]] static video_cut::View turned(const video_cut::View& view, bool left);

protected:
  void doLayout(Renderer& renderer) override;

private:
  [[nodiscard]] photo_edit::Grip gripAt(float x, float y, bool& on) const;
  [[nodiscard]] float perPixel() const;
  void drag(const video_cut::View& from, photo_edit::Grip grip, float dx, float dy);

  float m_scale;
  Host m_host;
  photo_edit::Size m_video; // without a turn of ours
  video_cut::View m_view;
  CropShape m_shape;
  bool m_dragging = false;
  video_cut::View m_from;
  photo_edit::Grip m_grip;
  float m_pressX = 0.0F;
  float m_pressY = 0.0F;

  InputArea* m_area = nullptr;
  std::array<Box*, 4> m_outside{};
  std::array<Box*, 4> m_grid{};
  std::array<Box*, 24> m_marks{}; // the dark edge of each, then the white ones
  Box* m_frame = nullptr;
  Box* m_ring = nullptr;
  Flex* m_chip = nullptr; // the size in pixels, while it changes
  Label* m_chipText = nullptr;
};
