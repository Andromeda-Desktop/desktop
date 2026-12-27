#pragma once

#include "view/size_hints.h"

#include <cstdint>
#include <pixman.h>
#include <vector>
#include <wayland-server-protocol.h>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_surface;

namespace andromeda {

  // What a client's commits can change in the frame around its content: size, clip, corners, border, shadow and blur.
  // A commit that leaves all of it alone brings new pixels only.
  class CommitLook {
  public:
    // The parts that wlr_surface does not hold. Regions may be null; they are copied.
    struct Role {
      wlr_box geometry{};
      SizeHints hints{};
      uint32_t configureSerial = 0;
      bool mapped = false;
      bool fullscreen = false;
      bool maximized = false;
      bool dskSurface = false;
      bool shapeGlass = false;
      double alpha = 1.0;
      const pixman_region32_t* blur = nullptr;
      const pixman_region32_t* shape = nullptr;
    };

    CommitLook();
    ~CommitLook();
    CommitLook(const CommitLook&) = delete;
    CommitLook& operator=(const CommitLook&) = delete;

    // Takes the look of the surface's current state; true when it differs from the last one taken, or none was.
    [[nodiscard]] bool take(wlr_surface* surface, const Role& role);
    // The next take() returns true: a surface joined the tree, showed or hid.
    void forget() { m_surface = nullptr; }

  private:
    struct Child {
      const wlr_surface* surface = nullptr;
      int x = 0;
      int y = 0;
      bool operator==(const Child&) const = default;
    };
    struct Size {
      int width = 0;
      int height = 0;
      int bufferWidth = 0;
      int bufferHeight = 0;
      int scale = 1;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
      wlr_fbox source{};
    };
    struct Region {
      pixman_region32_t boxes{};
      bool set = false;
    };

    static void addChildren(wlr_surface* surface, std::vector<Child>& out);
    // Copies `next`; true when it differs.
    static bool replace(Region& held, const pixman_region32_t* next);

    const wlr_surface* m_surface = nullptr; // only ever compared
    Size m_size;
    Role m_role; // its region pointers stay null
    Region m_opaque;
    Region m_blur;
    Region m_shape;
    std::vector<Child> m_children;
    std::vector<Child> m_nextChildren; // keeps its storage between commits
  };

} // namespace andromeda
