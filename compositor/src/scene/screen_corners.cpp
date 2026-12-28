#include "scene/screen_corners.h"

#include "output/output.h"
#include "output/output_settings.h"
#include "scene/text_buffer.h"
#include "server/server.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

  // The corner curve is a superellipse |x|^4 + |y|^4 = r^4, the shape of andromeda-ui's ScreenCornerNode.
  constexpr double kExponent = 4.0;

  struct CornerSlot {
    wl_output_transform transform;
    // Offsets the tile by one tile size from the output's left and top edge: 0 keeps the edge, 1 puts it on the far edge.
    int farX;
    int farY;
  };

  // Top left, top right, bottom right, bottom left. The mask is drawn for the top left; the others flip it.
  constexpr std::array<CornerSlot, 4> kSlots{{
      {WL_OUTPUT_TRANSFORM_NORMAL, 0, 0},
      {WL_OUTPUT_TRANSFORM_FLIPPED, 1, 0},
      {WL_OUTPUT_TRANSFORM_180, 1, 1},
      {WL_OUTPUT_TRANSFORM_FLIPPED_180, 0, 1},
  }};

  // Opaque black outside the curve and clear inside it, for the top left corner of a square of `pixels`. Partial pixels
  // carry the coverage of the outside region: the implicit function is divided by its gradient, so the edge ramps over
  // one device pixel at every point of the curve.
  void paintMask(cairo_surface_t* surface, int pixels) {
    cairo_surface_flush(surface);
    auto* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    const double radius = pixels;
    for (int py = 0; py < pixels; ++py) {
      auto* row = reinterpret_cast<std::uint32_t*>(data + static_cast<std::ptrdiff_t>(py) * stride);
      const double ny = (radius - (py + 0.5)) / radius;
      for (int px = 0; px < pixels; ++px) {
        const double nx = (radius - (px + 0.5)) / radius;
        const double shape = std::pow(nx, kExponent) + std::pow(ny, kExponent) - 1.0;
        const double gradientX = kExponent * std::pow(nx, kExponent - 1.0) / radius;
        const double gradientY = kExponent * std::pow(ny, kExponent - 1.0) / radius;
        const double width = std::max(std::hypot(gradientX, gradientY), 1e-6);
        const double coverage = std::clamp(0.5 + shape / width, 0.0, 1.0);
        row[px] = static_cast<std::uint32_t>(std::lround(coverage * 255.0)) << 24;
      }
    }
    cairo_surface_mark_dirty(surface);
  }

} // namespace

namespace andromeda {

  ScreenCorners::ScreenCorners(Server& server, wlr_scene_tree* parent) : m_server(server), m_parent(parent) {
    m_layoutChange.connect(&m_server.outputLayout()->events.change, [this](void*) { sync(); });
    sync();
  }

  ScreenCorners::~ScreenCorners() {
    for (Entry& entry : m_entries) {
      destroy(entry);
    }
  }

  void ScreenCorners::destroy(Entry& entry) {
    if (entry.tree != nullptr) {
      wlr_scene_node_destroy(&entry.tree->node);
      entry.tree = nullptr;
      entry.corners = {};
    }
  }

  void ScreenCorners::sync() {
    const ScreenCornersSettings& setting = screenCornersSettings();
    std::vector<Placement> wanted;
    if (setting.enabled) {
      for (const auto& output : m_server.outputs()) {
        wlr_output* wlr = output->wlr();
        if (wlr == nullptr || wlr_output_layout_get(m_server.outputLayout(), wlr) == nullptr) {
          continue;
        }
        wlr_box box{};
        wlr_output_layout_get_box(m_server.outputLayout(), wlr, &box);
        // A corner never reaches past the middle of its output.
        const int logical = std::min({setting.size, box.width / 2, box.height / 2});
        if (logical < 1) {
          continue;
        }
        wanted.push_back({
            .output = wlr,
            .x = box.x,
            .y = box.y,
            .width = box.width,
            .height = box.height,
            .logicalSize = logical,
            .pixelSize = std::max(1, static_cast<int>(std::ceil(logical * static_cast<double>(std::max(1.0F, wlr->scale))))),
        });
      }
    }

    std::vector<Entry> kept;
    kept.reserve(wanted.size());
    for (const Placement& placement : wanted) {
      const auto found = std::ranges::find(m_entries, placement.output, [](const Entry& e) { return e.placement.output; });
      Entry entry;
      if (found != m_entries.end()) {
        entry = *found;
        found->tree = nullptr;
      }
      if (entry.tree == nullptr || entry.placement != placement) {
        build(entry, placement);
      }
      kept.push_back(entry);
    }
    for (Entry& stale : m_entries) {
      destroy(stale);
    }
    m_entries = std::move(kept);
  }

  void ScreenCorners::setShown(const wlr_output* output, bool shown) {
    const auto entry = std::ranges::find(m_entries, output, [](const Entry& e) { return e.placement.output; });
    if (entry != m_entries.end()) {
      wlr_scene_node_set_enabled(&entry->tree->node, shown);
    }
  }

  void ScreenCorners::build(Entry& entry, const Placement& placement) {
    const bool sameBuffers = entry.tree != nullptr
        && entry.placement.logicalSize == placement.logicalSize
        && entry.placement.pixelSize == placement.pixelSize;
    if (!sameBuffers) {
      destroy(entry);
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, placement.pixelSize, placement.pixelSize);
      paintMask(surface, placement.pixelSize);
      wlr_buffer* buffer = imageBuffer(surface);
      cairo_surface_destroy(surface);
      entry.tree = wlr_scene_tree_create(m_parent);
      for (size_t i = 0; i < kSlots.size(); ++i) {
        wlr_scene_buffer* node = wlr_scene_buffer_create(entry.tree, buffer);
        wlr_scene_buffer_set_dest_size(node, placement.logicalSize, placement.logicalSize);
        wlr_scene_buffer_set_transform(node, kSlots[i].transform);
        node->point_accepts_input = [](wlr_scene_buffer*, double*, double*) -> bool { return false; };
        entry.corners[i] = node;
      }
      wlr_buffer_drop(buffer);
    }
    wlr_scene_node_set_position(&entry.tree->node, placement.x, placement.y);
    for (size_t i = 0; i < kSlots.size(); ++i) {
      wlr_scene_node_set_position(
          &entry.corners[i]->node, kSlots[i].farX * (placement.width - placement.logicalSize),
          kSlots[i].farY * (placement.height - placement.logicalSize)
      );
    }
    entry.placement = placement;
  }

} // namespace andromeda
