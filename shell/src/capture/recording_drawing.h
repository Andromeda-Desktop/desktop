#pragma once

#include "compositors/screencopy_capture.h"
#include "wayland/layer_surface.h"

#include <cstdint>
#include <memory>
#include <vector>

struct PointerEvent;
struct WaylandOutput;
class ConfigService;
class Image;
class Node;
class RenderContext;
class WaylandConnection;

// Drawing on the screen while it is recorded: a clear sheet over the recorded area that takes the pointer and shows a
// red pen. It is part of the picture, so it is in the video. Putting the pen away takes the lines with it.
class RecordingDrawing {
public:
  void initialize(WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext);
  // `area` in global logical coordinates, on that screen.
  void show(const WaylandOutput& output, const LogicalRect& area);
  void hide();
  bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] bool visible() const noexcept { return m_surface != nullptr; }

private:
  struct Point {
    float x = 0.0F;
    float y = 0.0F;
  };
  // A line is drawn in pieces, so a long one costs no more for each new point than a short one.
  struct Piece {
    std::vector<Point> points;
    Image* image = nullptr;
    bool changed = true;
  };

  void addPoint(Point point);
  void prepareFrame();
  void draw(Piece& piece, float scale);
  [[nodiscard]] float penWidth() const;

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  std::unique_ptr<LayerSurface> m_surface;
  std::unique_ptr<Node> m_root;
  std::vector<Piece> m_pieces;
  bool m_down = false;
};
