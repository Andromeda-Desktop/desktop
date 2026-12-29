#pragma once

#include "util/listener.h"

#include <array>
#include <vector>

struct wlr_output;
struct wlr_scene_buffer;
struct wlr_scene_tree;

namespace andromeda {
  class Screens;

  // The black rounded screen corners: four buffer nodes per output, above every surface, so no glass samples them. The
  // buffers change only when an output's box, scale or the [screen_corners] setting changes.
  class ScreenCorners {
  public:
    ScreenCorners(const Screens& screens, wlr_scene_tree* parent);
    ~ScreenCorners();

    ScreenCorners(const ScreenCorners&) = delete;
    ScreenCorners& operator=(const ScreenCorners&) = delete;

    // Brings the nodes in line with the config and the output layout.
    void sync();

    // Shows or hides the corners of one output.
    void setShown(const wlr_output* output, bool shown);

  private:
    struct Placement {
      wlr_output* output = nullptr;
      int x = 0;
      int y = 0;
      int width = 0;
      int height = 0;
      int logicalSize = 0;
      int pixelSize = 0;
      bool operator==(const Placement&) const = default;
    };

    struct Entry {
      Placement placement;
      wlr_scene_tree* tree = nullptr;
      std::array<wlr_scene_buffer*, 4> corners{};
    };

    void build(Entry& entry, const Placement& placement);
    void destroy(Entry& entry);

    const Screens& m_screens;
    wlr_scene_tree* m_parent;
    Listener m_layoutChange;
    std::vector<Entry> m_entries;
  };

} // namespace andromeda
