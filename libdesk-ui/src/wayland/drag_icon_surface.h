#pragma once

#include "wayland/surface.h"

#include <cstdint>
#include <vector>
#include <string>
#include <memory>
class Node;
class Renderer;

// The image under the pointer during a drag (wl_data_device start_drag icon): a role-less surface the compositor
// moves with the pointer.
class DragIconSurface final : public WaylandSurface {
public:
  DragIconSurface(WaylandConnection& connection, std::uint32_t width, std::uint32_t height, std::int32_t bufferScale);
  ~DragIconSurface() override;

  bool initialize() override;

  // First image in front, with a file silhouette for uncached previews.
  static std::unique_ptr<Node> fileFan(Renderer&, const std::vector<std::string>& previews, float side);
private:
  std::uint32_t m_width;
  std::uint32_t m_height;
  std::int32_t m_scale;
};
