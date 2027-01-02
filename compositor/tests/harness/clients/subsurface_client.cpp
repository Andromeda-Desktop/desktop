// Maps an xdg toplevel whose whole visible content is drawn by a desynchronized wl_subsurface covering the parent
// surface exactly. The parent buffer is opaque red and the child opaque blue, so a screenshot tells which surface a
// pixel came from and whether the compositor rounded the subsurface to the window corner radius. Prints "mapped" once
// both surfaces are up, then stays connected until killed. The optional "animate" mode continually damages only the
// child. TRANSLUCENT_CONTENT gives the child premultiplied half-alpha magenta over a transparent parent. OPAQUE_CONTENT
// draws both surfaces in XRGB8888, so the child hides the parent and is the one buffer a fullscreen window shows.
// OFFSET_GEOMETRY=<px> places the child above and left of the parent and puts the window geometry origin there, so the
// main surface is inset and its corners are interior to the window; the child then sits below the parent.
// STALE_GEOMETRY declares the window geometry once, at the first size, while still redrawing both buffers at every
// configured size. FIXED_SIZE pins the toplevel's minimum and maximum size to the fallback dimensions, like the size
// hints Wine gives an X11 game window. CHILD_ON_STDIN reads commands: `h` attaches a null buffer to the child, `d` also
// destroys its subsurface role while the surface lives on, and `s` maps it again, as a subsurface of the parent once
// more after `d`. `p` maps an empty green popup of the window, and after `d`, `m` makes the child a subsurface of that
// popup instead; `n` maps a new secure blue surface as a subsurface of the popup; `x` destroys the child's wl_surface;
// `c` commits the child's current buffer again, without a parent commit; `w` turns the child white in one commit; `g`
// grows the window by 200x150 with no configure asking for it. Each prints child-hidden, child-detached, child-shown,
// popup-mapped, child-moved, popup-child-mapped, child-destroyed, child-committed, child-white or grew once applied.
// RESIZE_ORDER=parent|child splits each later resize into two commits, as Firefox does: the named surface takes the new
// size at once (the parent with the window geometry) and prints "half-resized WxH", the other on the command `r`
// (prints resized). RESIZE_ORDER=stale is child first, as Firefox does it: the child's new buffer still holds the old
// picture in its top-left corner and is transparent beside it, and a second `r` draws it in full (prints redrawn).
// SECURE=child|parent makes that surface secure (dsk_surface_v1.set_secure) from its first commit.
// DSK_DENSITY gives the parent a dsk_surface_v1 (version 16) and prints each density event as "dsk-density <value>".
// DSK_FRAME=1 watches the inset card frame, DSK_FRAME=0 the plain window.
// CHILD_BELOW places the child below a transparent parent, as a video player places its video. DSK_SHAPE="x y w h r g b a"
// gives the parent one dsk_shape_v1 glass shape with that clip and tint; DSK_ROLE=<role> gives that shape a glass role and
// prints each ink event as "dsk-ink white|black". CHILD_COLOR=0xAARRGGBB fills a child below.
// Usage: subsurface-client [title [width height [animate]]]. The dimensions are a fallback: a configure adopts it.

#include "dsk-surface-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <print>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

namespace {

  struct Buffer {
    wl_buffer* resource = nullptr;
    void* pixels = MAP_FAILED;
    size_t size = 0;
  };

  // Which surface commits a new size first; the other waits for the `r` command.
  enum class ResizeOrder : uint8_t { Together, ParentFirst, ChildFirst, ChildStale };

  struct State {
    ResizeOrder resizeOrder = ResizeOrder::Together;
    bool halfOwed = false;
    bool redrawOwed = false;
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_subcompositor* subcompositor = nullptr;
    wl_shm* shm = nullptr;
    xdg_wm_base* wmBase = nullptr;
    dsk_surface_manager_v1* dskManager = nullptr;
    wl_surface* surface = nullptr;
    xdg_surface* xdgSurface = nullptr;
    xdg_toplevel* toplevel = nullptr;
    wl_surface* child = nullptr;
    wl_subsurface* subsurface = nullptr;
    wl_callback* childFrame = nullptr;
    Buffer parentBuffer;
    Buffer childBuffer;
    int width = 640;
    int height = 480;
    int presentedWidth = 0;
    int presentedHeight = 0;
    // Logical margin by which the child, and with it the window geometry origin, sits above and left of the parent.
    int offset = 0;
    bool mapped = false;
    bool animateChild = false;
    bool initialFullscreen = false;
    bool fixedSize = false;
    bool fullscreenBeforeMap = false;
    bool transparentContent = false;
    bool translucentContent = false;
    bool opaqueContent = false;
    bool childBelow = false;
    // Declare the window geometry once and never again, the way Electron acks a configure and redraws at the new size
    // while leaving set_window_geometry at the size it had before.
    bool staleGeometry = false;
    bool geometryDeclared = false;
    int geometryWidth = 0;
    int geometryHeight = 0;
    bool reportedFirstConfigure = false;
    bool childHidden = false;
    wl_surface* popup = nullptr;
    Buffer popupBuffer;
    bool popupConfigured = false;
  };

  void requestChildFrame(State& state);

  void childFrameDone(void* data, wl_callback* callback, uint32_t /*time*/) {
    auto& state = *static_cast<State*>(data);
    wl_callback_destroy(callback);
    state.childFrame = nullptr;
    if (!state.animateChild || state.child == nullptr || state.childHidden) {
      return;
    }
    requestChildFrame(state);
    wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
    wl_surface_commit(state.child);
  }

  constexpr wl_callback_listener kChildFrameListener = {
      .done = childFrameDone,
  };

  void requestChildFrame(State& state) {
    if (state.childFrame != nullptr) {
      return;
    }
    state.childFrame = wl_surface_frame(state.child);
    wl_callback_add_listener(state.childFrame, &kChildFrameListener, &state);
  }

  void destroyBuffer(Buffer& buffer) {
    if (buffer.resource != nullptr) {
      wl_buffer_destroy(buffer.resource);
      buffer.resource = nullptr;
    }
    if (buffer.pixels != MAP_FAILED) {
      munmap(buffer.pixels, buffer.size);
      buffer.pixels = MAP_FAILED;
    }
    buffer.size = 0;
  }

  Buffer createBuffer(State& state, int width, int height, uint32_t color) {
    Buffer buffer;
    const int stride = width * 4;
    buffer.size = static_cast<size_t>(stride) * static_cast<size_t>(height);
    const int fd = memfd_create("andromeda-subsurface-client", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(buffer.size)) < 0) {
      if (fd >= 0) {
        close(fd);
      }
      return buffer;
    }

    buffer.pixels = mmap(nullptr, buffer.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (buffer.pixels == MAP_FAILED) {
      close(fd);
      return buffer;
    }
    std::fill_n(static_cast<uint32_t*>(buffer.pixels), buffer.size / sizeof(uint32_t), color);

    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int>(buffer.size));
    const uint32_t format = state.opaqueContent ? WL_SHM_FORMAT_XRGB8888 : WL_SHM_FORMAT_ARGB8888;
    buffer.resource = wl_shm_pool_create_buffer(pool, 0, width, height, stride, format);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buffer;
  }

  // The child always carries a buffer of the current window size: the compositor's rounding is measured against the
  // window box, so a stale child size would move the corner the check samples. Re-attach only on an actual size
  // change; the previous buffers are released after the commit that replaces them.
  bool presentSize(State& state) {
    if (state.width == state.presentedWidth && state.height == state.presentedHeight) {
      // Nothing to redraw, but the acked configure still needs a commit to be applied.
      wl_surface_commit(state.surface);
      return true;
    }

    const uint32_t parentColor =
        state.transparentContent || state.translucentContent || state.childBelow ? 0x00000000 : 0xFFFF0000;
    const char* color = std::getenv("CHILD_COLOR");
    const uint32_t childColor = color != nullptr ? static_cast<uint32_t>(std::strtoul(color, nullptr, 0))
        : state.transparentContent                       ? 0x00000000
        : state.translucentContent                       ? 0x80800080
                                                         : 0xFF0000FF;
    // The child always covers the whole window box. In offset mode the parent gives up the margin the child occupies
    // above and left of it, so the two together still cover the box exactly once.
    const int parentWidth = std::max(1, state.width - state.offset);
    const int parentHeight = std::max(1, state.height - state.offset);
    Buffer parent = createBuffer(state, parentWidth, parentHeight, parentColor);
    Buffer child = createBuffer(state, state.width, state.height, childColor);
    if (parent.resource == nullptr || child.resource == nullptr) {
      destroyBuffer(parent);
      destroyBuffer(child);
      return false;
    }

    const bool split = state.mapped && state.resizeOrder != ResizeOrder::Together;
    if (split && state.resizeOrder == ResizeOrder::ChildStale) {
      auto* pixels = static_cast<uint32_t*>(child.pixels);
      for (int y = 0; y < state.height; ++y) {
        const int drawn = y < state.presentedHeight ? std::min(state.presentedWidth, state.width) : 0;
        std::fill(pixels + y * state.width + drawn, pixels + (y + 1) * state.width, 0x00000000);
      }
    }
    const bool childNow = !split || state.resizeOrder != ResizeOrder::ParentFirst;
    const bool parentNow = !split || state.resizeOrder == ResizeOrder::ParentFirst;
    if (!state.childHidden && childNow) {
      wl_surface_attach(state.child, child.resource, 0, 0);
      wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
      if (state.animateChild) {
        requestChildFrame(state);
      }
      wl_surface_commit(state.child);
    }
    state.halfOwed = split;
    if (split) {
      std::println("half-resized {}x{}", state.width, state.height);
      std::fflush(stdout);
    }

    if (state.resizeOrder != ResizeOrder::Together) {
      if (parentNow) {
        xdg_surface_set_window_geometry(state.xdgSurface, 0, 0, state.width, state.height);
      }
    } else if (state.staleGeometry) {
      if (!state.geometryDeclared) {
        state.geometryWidth = state.width;
        state.geometryHeight = state.height;
        xdg_surface_set_window_geometry(state.xdgSurface, 0, 0, state.geometryWidth, state.geometryHeight);
        state.geometryDeclared = true;
      }
      std::println("drew {}x{} geometry {}x{}", state.width, state.height, state.geometryWidth, state.geometryHeight);
      std::fflush(stdout);
    } else if (state.offset > 0) {
      // The window box starts at the child's top-left, which is outside the parent surface.
      xdg_surface_set_window_geometry(state.xdgSurface, -state.offset, -state.offset, state.width, state.height);
    }
    if (parentNow) {
      wl_surface_attach(state.surface, parent.resource, 0, 0);
      wl_surface_damage_buffer(state.surface, 0, 0, parentWidth, parentHeight);
      wl_surface_commit(state.surface);
    }

    // A half still on screen keeps its buffer until the client exits.
    if (parentNow) {
      destroyBuffer(state.parentBuffer);
    }
    if (childNow) {
      destroyBuffer(state.childBuffer);
    }
    state.parentBuffer = parent;
    state.childBuffer = child;
    state.presentedWidth = state.width;
    state.presentedHeight = state.height;
    return true;
  }

  // The half of a split resize that presentSize left out.
  void finishResize(State& state) {
    if (state.resizeOrder == ResizeOrder::ParentFirst) {
      wl_surface_attach(state.child, state.childBuffer.resource, 0, 0);
      wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
      wl_surface_commit(state.child);
    } else {
      xdg_surface_set_window_geometry(state.xdgSurface, 0, 0, state.width, state.height);
      wl_surface_attach(state.surface, state.parentBuffer.resource, 0, 0);
      wl_surface_damage_buffer(state.surface, 0, 0, state.width, state.height);
      wl_surface_commit(state.surface);
    }
    state.halfOwed = false;
    state.redrawOwed = state.resizeOrder == ResizeOrder::ChildStale;
  }

  // The child of a ChildStale resize, drawn in full.
  bool redrawChild(State& state) {
    const char* color = std::getenv("CHILD_COLOR");
    const uint32_t fill = color != nullptr ? static_cast<uint32_t>(std::strtoul(color, nullptr, 0)) : 0xFF0000FF;
    Buffer child = createBuffer(state, state.width, state.height, fill);
    if (child.resource == nullptr) {
      return false;
    }
    wl_surface_attach(state.child, child.resource, 0, 0);
    wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
    wl_surface_commit(state.child);
    destroyBuffer(state.childBuffer);
    state.childBuffer = child;
    state.redrawOwed = false;
    return true;
  }

  void xdgSurfaceConfigure(void* data, xdg_surface* xdgSurface, uint32_t serial) {
    auto& state = *static_cast<State*>(data);
    xdg_surface_ack_configure(xdgSurface, serial);
    if (state.fullscreenBeforeMap && !state.mapped) {
      // Some game bridges request fullscreen after acknowledging the initial windowed configure, then attach their
      // first buffer before the compositor's fullscreen configure arrives. Keep the request and map commit ordered in
      // the same client batch so the harness exercises that pending-state window.
      xdg_toplevel_set_fullscreen(state.toplevel, nullptr);
      state.fullscreenBeforeMap = false;
    }
    if (!presentSize(state)) {
      std::println(stderr, "subsurface-client: failed to allocate shared-memory buffers");
      return;
    }
    if (!state.mapped) {
      state.mapped = true;
      std::println("mapped");
      std::fflush(stdout);
    }
  }

  constexpr xdg_surface_listener kXdgSurfaceListener = {
      .configure = xdgSurfaceConfigure,
  };

  void popupSurfaceConfigure(void* data, xdg_surface* xdgSurface, uint32_t serial) {
    xdg_surface_ack_configure(xdgSurface, serial);
    static_cast<State*>(data)->popupConfigured = true;
  }

  constexpr xdg_surface_listener kPopupSurfaceListener = {
      .configure = popupSurfaceConfigure,
  };

  void popupConfigure(void*, xdg_popup*, int32_t, int32_t, int32_t, int32_t) {}
  void popupDone(void*, xdg_popup*) {}

  constexpr xdg_popup_listener kPopupListener = {
      .configure = popupConfigure,
      .popup_done = popupDone,
      .repositioned = nullptr,
  };

  // Maps an empty green popup of the window, a parent outside the window's own surface tree.
  void mapPopup(State& state) {
    const int width = std::max(1, state.width / 2);
    const int height = std::max(1, state.height / 2);
    state.popup = wl_compositor_create_surface(state.compositor);
    xdg_surface* popupXdg = xdg_wm_base_get_xdg_surface(state.wmBase, state.popup);
    xdg_surface_add_listener(popupXdg, &kPopupSurfaceListener, &state);
    xdg_positioner* positioner = xdg_wm_base_create_positioner(state.wmBase);
    xdg_positioner_set_size(positioner, width, height);
    xdg_positioner_set_anchor_rect(positioner, 0, 0, state.width, state.height);
    xdg_popup* popup = xdg_surface_get_popup(popupXdg, state.xdgSurface, positioner);
    xdg_popup_add_listener(popup, &kPopupListener, &state);
    xdg_positioner_destroy(positioner);
    wl_surface_commit(state.popup);
    while (!state.popupConfigured && wl_display_roundtrip(state.display) >= 0) {
    }
    state.popupBuffer = createBuffer(state, width, height, 0xFF00FF00);
    wl_surface_attach(state.popup, state.popupBuffer.resource, 0, 0);
    wl_surface_damage_buffer(state.popup, 0, 0, width, height);
    wl_surface_commit(state.popup);
  }

  void moveChildToPopup(State& state) {
    state.subsurface = wl_subcompositor_get_subsurface(state.subcompositor, state.child, state.popup);
    wl_subsurface_set_desync(state.subsurface);
    wl_surface_attach(state.child, state.childBuffer.resource, 0, 0);
    wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
    wl_surface_commit(state.child);
    wl_surface_commit(state.popup);
  }

  void toplevelConfigure(void* data, xdg_toplevel*, int32_t width, int32_t height, wl_array* states) {
    auto& state = *static_cast<State*>(data);
    bool fullscreen = false;
    auto* value = static_cast<uint32_t*>(states->data);
    auto* end = value + states->size / sizeof(*value);
    for (; value != end; ++value) {
      if (*value == XDG_TOPLEVEL_STATE_FULLSCREEN) {
        fullscreen = true;
      }
    }
    if (!state.reportedFirstConfigure) {
      std::println("first-configure {} {} {}", width, height, fullscreen ? "fullscreen" : "windowed");
      std::fflush(stdout);
      state.reportedFirstConfigure = true;
    }
    if (width > 0) {
      state.width = width;
    }
    if (height > 0) {
      state.height = height;
    }
  }

  void toplevelClose(void*, xdg_toplevel*) {}

  constexpr xdg_toplevel_listener kToplevelListener = {
      .configure = toplevelConfigure,
      .close = toplevelClose,
      .configure_bounds = nullptr,
      .wm_capabilities = nullptr,
  };

  void wmBasePing(void*, xdg_wm_base* wmBase, uint32_t serial) { xdg_wm_base_pong(wmBase, serial); }

  constexpr xdg_wm_base_listener kWmBaseListener = {
      .ping = wmBasePing,
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto& state = *static_cast<State*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      state.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (std::strcmp(interface, wl_subcompositor_interface.name) == 0) {
      state.subcompositor =
          static_cast<wl_subcompositor*>(wl_registry_bind(registry, name, &wl_subcompositor_interface, 1));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
      state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
      state.wmBase =
          static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, std::min(version, 1U)));
      xdg_wm_base_add_listener(state.wmBase, &kWmBaseListener, &state);
    } else if (std::strcmp(interface, dsk_surface_manager_v1_interface.name) == 0 && version >= 14) {
      const uint32_t bound = std::getenv("EXCLUDE") != nullptr ? std::min(version, 36U)
          : std::getenv("DSK_ROLE") != nullptr ? std::min(version, 32U)
          : std::getenv("DSK_FRAME") != nullptr ? std::min(version, 29U)
          : std::getenv("DSK_DENSITY") != nullptr ? std::min(version, 16U) : 14U;
      state.dskManager = static_cast<dsk_surface_manager_v1*>(
          wl_registry_bind(registry, name, &dsk_surface_manager_v1_interface, bound)
      );
    }
  }

  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

  const dsk_surface_v1_listener kDskSurfaceListener = {
      .started = [](void*, dsk_surface_v1*, uint32_t, uint32_t) {},
      .done = [](void*, dsk_surface_v1*, uint32_t, uint32_t) {},
      .clip_mapped = [](void*, dsk_surface_v1*, wl_fixed_t, wl_fixed_t, wl_fixed_t, wl_fixed_t) {},
      .backdrop = [](void*, dsk_surface_v1*, uint32_t) {},
      .density = [](void*, dsk_surface_v1*, wl_fixed_t density) {
        std::println("dsk-density {:.2f}", wl_fixed_to_double(density));
        std::fflush(stdout);
      },
      .presence = [](void*, dsk_surface_v1*, uint32_t) {},
      .backdrop_luminance = [](void*, dsk_surface_v1*, wl_fixed_t) {},
      .shape_luminance = [](void*, dsk_surface_v1*, dsk_shape_v1*, wl_fixed_t, wl_fixed_t, wl_fixed_t) {},
      .frame_radius = [](void*, dsk_surface_v1*, uint32_t radius) {
        std::println("frame-radius {}", radius);
        std::fflush(stdout);
      },
      .document_receiver = [](void*, dsk_surface_v1*, const char*) {},
      .document_offer = [](void*, dsk_surface_v1*, uint32_t) {},
      .document_observer = [](void*, dsk_surface_v1*, uint32_t) {},
      .document_placement = [](void*, dsk_surface_v1*, uint32_t) {},
      .ink = [](void*, dsk_surface_v1*, dsk_shape_v1*, uint32_t ink, uint32_t) {
        std::println("dsk-ink {}", ink == DSK_SURFACE_V1_GLASS_INK_BLACK ? "black" : "white");
        std::fflush(stdout);
      },
      .moving = [](void*, dsk_surface_v1*, uint32_t) {},
      .glass_mask_ink = [](void*, dsk_surface_v1*, uint32_t, uint32_t) {},
      .backdrop_range = [](void*, dsk_surface_v1*, wl_fixed_t, wl_fixed_t) {},
  };

  constexpr wl_registry_listener kRegistryListener = {
      .global = registryGlobal,
      .global_remove = registryGlobalRemove,
  };

} // namespace

int main(int argc, char** argv) {
  State state;
  state.initialFullscreen = std::getenv("INITIAL_FULLSCREEN") != nullptr;
  state.fixedSize = std::getenv("FIXED_SIZE") != nullptr;
  state.fullscreenBeforeMap = std::getenv("FULLSCREEN_BEFORE_MAP") != nullptr;
  state.transparentContent = std::getenv("TRANSPARENT_CONTENT") != nullptr;
  state.translucentContent = std::getenv("TRANSLUCENT_CONTENT") != nullptr;
  state.opaqueContent = std::getenv("OPAQUE_CONTENT") != nullptr;
  state.childBelow = std::getenv("CHILD_BELOW") != nullptr;
  state.staleGeometry = std::getenv("STALE_GEOMETRY") != nullptr;
  if (const char* order = std::getenv("RESIZE_ORDER")) {
    state.resizeOrder = std::strcmp(order, "parent") == 0 ? ResizeOrder::ParentFirst
        : std::strcmp(order, "stale") == 0                ? ResizeOrder::ChildStale
                                                          : ResizeOrder::ChildFirst;
  }
  if (const char* offset = std::getenv("OFFSET_GEOMETRY")) {
    state.offset = std::max(0, std::atoi(offset));
  }
  if (argc > 2) {
    state.width = std::max(1, std::atoi(argv[2]));
  }
  if (argc > 3) {
    state.height = std::max(1, std::atoi(argv[3]));
  }
  state.animateChild = argc > 4 && std::strcmp(argv[4], "animate") == 0;
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println(stderr, "subsurface-client: cannot connect to WAYLAND_DISPLAY");
    return EXIT_FAILURE;
  }

  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, &state);
  wl_display_roundtrip(state.display);
  wl_display_roundtrip(state.display);

  if (state.compositor == nullptr
      || state.subcompositor == nullptr
      || state.shm == nullptr
      || state.wmBase == nullptr) {
    std::println(stderr, "subsurface-client: compositor is missing a required Wayland global");
    return EXIT_FAILURE;
  }

  const char* title = argc > 1 ? argv[1] : "subsurface-client";
  state.surface = wl_compositor_create_surface(state.compositor);
  state.xdgSurface = xdg_wm_base_get_xdg_surface(state.wmBase, state.surface);
  xdg_surface_add_listener(state.xdgSurface, &kXdgSurfaceListener, &state);
  state.toplevel = xdg_surface_get_toplevel(state.xdgSurface);
  xdg_toplevel_add_listener(state.toplevel, &kToplevelListener, &state);
  xdg_toplevel_set_title(state.toplevel, title);
  xdg_toplevel_set_app_id(state.toplevel, title);

  // Desynchronized, like Firefox: the child commits its own content without waiting for a parent commit.
  state.child = wl_compositor_create_surface(state.compositor);
  state.subsurface = wl_subcompositor_get_subsurface(state.subcompositor, state.child, state.surface);
  wl_subsurface_set_position(state.subsurface, -state.offset, -state.offset);
  if (state.offset > 0 || state.childBelow) {
    // The parent has to stay visible: it is the surface whose own corners must not round in offset mode.
    wl_subsurface_place_below(state.subsurface, state.surface);
  }
  wl_subsurface_set_desync(state.subsurface);
  if (const char* secure = std::getenv("SECURE")) {
    if (state.dskManager == nullptr) {
      std::println(stderr, "subsurface-client: SECURE needs dsk_surface_manager_v1 version 14");
      return EXIT_FAILURE;
    }
    wl_surface* target = std::strcmp(secure, "child") == 0 ? state.child : state.surface;
    dsk_surface_v1_set_secure(dsk_surface_manager_v1_get_surface(state.dskManager, target), 1);
  }
  // EXCLUDE=1 leaves the window out of captures (dsk_surface_v1.set_capture_excluded, the session shell's to ask).
  if (std::getenv("EXCLUDE") != nullptr) {
    if (state.dskManager == nullptr || dsk_surface_manager_v1_get_version(state.dskManager) < 35) {
      std::println(stderr, "subsurface-client: EXCLUDE needs dsk_surface_manager_v1 version 36");
      return EXIT_FAILURE;
    }
    dsk_surface_v1_set_capture_excluded(dsk_surface_manager_v1_get_surface(state.dskManager, state.surface), 1);
  }
  dsk_surface_v1* parentDsk = nullptr;
  const char* frame = std::getenv("DSK_FRAME");
  if (std::getenv("DSK_DENSITY") != nullptr || frame != nullptr) {
    if (state.dskManager == nullptr) {
      std::println(stderr, "subsurface-client: DSK_DENSITY and DSK_FRAME need dsk_surface_manager_v1");
      return EXIT_FAILURE;
    }
    parentDsk = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
    dsk_surface_v1_add_listener(parentDsk, &kDskSurfaceListener, &state);
    if (frame != nullptr) {
      if (dsk_surface_v1_get_version(parentDsk) < DSK_SURFACE_V1_WATCH_FRAME_SINCE_VERSION) {
        std::println(stderr, "subsurface-client: DSK_FRAME needs dsk_surface_manager_v1 version 29");
        return EXIT_FAILURE;
      }
      dsk_surface_v1_watch_frame(parentDsk, std::strcmp(frame, "1") == 0);
    }
  }
  if (const char* spec = std::getenv("DSK_SHAPE")) {
    double v[8] = {};
    if (state.dskManager == nullptr
        || std::sscanf(spec, "%lf %lf %lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7])
            != 8) {
      std::println(stderr, "subsurface-client: DSK_SHAPE needs dsk_surface_manager_v1 and \"x y w h r g b a\"");
      return EXIT_FAILURE;
    }
    if (parentDsk == nullptr) {
      parentDsk = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
    }
    dsk_shape_v1* shape = dsk_surface_v1_get_shape(parentDsk);
    dsk_shape_v1_set(
        shape, DSK_SURFACE_V1_PROPERTY_CLIP, wl_fixed_from_double(v[0]), wl_fixed_from_double(v[1]),
        wl_fixed_from_double(v[2]), wl_fixed_from_double(v[3])
    );
    dsk_shape_v1_set(
        shape, DSK_SURFACE_V1_PROPERTY_TINT, wl_fixed_from_double(v[4]), wl_fixed_from_double(v[5]),
        wl_fixed_from_double(v[6]), wl_fixed_from_double(v[7])
    );
    if (const char* role = std::getenv("DSK_ROLE")) {
      if (dsk_surface_v1_get_version(parentDsk) < DSK_SURFACE_V1_INK_SINCE_VERSION) {
        std::println(stderr, "subsurface-client: DSK_ROLE needs dsk_surface_manager_v1 version 32");
        return EXIT_FAILURE;
      }
      dsk_surface_v1_add_listener(parentDsk, &kDskSurfaceListener, &state);
      const wl_fixed_t value = wl_fixed_from_int(std::atoi(role));
      dsk_shape_v1_set(shape, DSK_SURFACE_V1_PROPERTY_ROLE, value, value, 0, 0);
    }
  }

  if (state.fixedSize) {
    xdg_toplevel_set_min_size(state.toplevel, state.width, state.height);
    xdg_toplevel_set_max_size(state.toplevel, state.width, state.height);
  }
  if (state.initialFullscreen) {
    // A game window that is already output-sized asks for fullscreen before its first buffer.
    xdg_toplevel_set_fullscreen(state.toplevel, nullptr);
  }
  wl_surface_commit(state.surface);

  const bool controlled = std::getenv("CHILD_ON_STDIN") != nullptr;
  while (true) {
    if (!controlled) {
      if (wl_display_dispatch(state.display) < 0) {
        break;
      }
      continue;
    }
    if (wl_display_dispatch_pending(state.display) < 0 || wl_display_flush(state.display) < 0) {
      break;
    }
    pollfd fds[] = {{wl_display_get_fd(state.display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    if (poll(fds, 2, -1) < 0) {
      break;
    }
    if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0 && wl_display_dispatch(state.display) < 0) {
      break;
    }
    if ((fds[1].revents & POLLIN) == 0) {
      if ((fds[1].revents & POLLHUP) != 0) {
        break;
      }
      continue;
    }
    char command = 0;
    if (read(STDIN_FILENO, &command, 1) != 1) {
      break;
    }
    const char* reply = nullptr;
    if (command == 'h' || command == 'd') {
      state.childHidden = true;
      wl_surface_attach(state.child, nullptr, 0, 0);
      wl_surface_commit(state.child);
      if (command == 'd') {
        // The surface outlives its subsurface role.
        wl_subsurface_destroy(state.subsurface);
        state.subsurface = nullptr;
      }
      reply = command == 'h' ? "child-hidden" : "child-detached";
    } else if (command == 's') {
      state.childHidden = false;
      const bool reattach = state.subsurface == nullptr;
      if (reattach) {
        state.subsurface = wl_subcompositor_get_subsurface(state.subcompositor, state.child, state.surface);
        wl_subsurface_set_position(state.subsurface, -state.offset, -state.offset);
        wl_subsurface_set_desync(state.subsurface);
      }
      wl_surface_attach(state.child, state.childBuffer.resource, 0, 0);
      wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
      if (state.animateChild) {
        requestChildFrame(state);
      }
      wl_surface_commit(state.child);
      if (reattach) {
        // A new subsurface joins its parent's stack on the parent's next commit.
        wl_surface_commit(state.surface);
      }
      reply = "child-shown";
    } else if (command == 'r' && state.halfOwed) {
      finishResize(state);
      reply = "resized";
    } else if (command == 'r' && state.redrawOwed) {
      if (!redrawChild(state)) {
        break;
      }
      reply = "redrawn";
    } else if (command == 'g') {
      state.width += 200;
      state.height += 150;
      if (!presentSize(state)) {
        break;
      }
      reply = "grew";
    } else if (command == 'c' && state.child != nullptr && !state.childHidden) {
      wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
      wl_surface_commit(state.child);
      reply = "child-committed";
    } else if (command == 'w' && state.child != nullptr && !state.childHidden) {
      Buffer white = createBuffer(state, state.width, state.height, 0xFFFFFFFF);
      if (white.resource == nullptr) {
        return EXIT_FAILURE;
      }
      wl_surface_attach(state.child, white.resource, 0, 0);
      wl_surface_damage_buffer(state.child, 0, 0, state.width, state.height);
      wl_surface_commit(state.child);
      destroyBuffer(state.childBuffer);
      state.childBuffer = white;
      reply = "child-white";
    } else if (command == 'x' && state.child != nullptr && state.childFrame == nullptr) {
      if (state.subsurface != nullptr) {
        wl_subsurface_destroy(state.subsurface);
        state.subsurface = nullptr;
      }
      wl_surface_destroy(state.child);
      state.child = nullptr;
      reply = "child-destroyed";
    } else if (command == 'p' && state.popup == nullptr) {
      mapPopup(state);
      reply = "popup-mapped";
    } else if (command == 'n' && state.popup != nullptr && state.dskManager != nullptr) {
      // A new secure surface, blue, maps as a subsurface of the popup.
      wl_surface* late = wl_compositor_create_surface(state.compositor);
      dsk_surface_v1_set_secure(dsk_surface_manager_v1_get_surface(state.dskManager, late), 1);
      wl_subsurface* lateSub = wl_subcompositor_get_subsurface(state.subcompositor, late, state.popup);
      wl_subsurface_set_desync(lateSub);
      wl_surface_attach(late, state.childBuffer.resource, 0, 0);
      wl_surface_damage_buffer(late, 0, 0, state.width, state.height);
      wl_surface_commit(late);
      wl_surface_commit(state.popup);
      reply = "popup-child-mapped";
    } else if (command == 'm' && state.subsurface == nullptr && state.popup != nullptr) {
      state.childHidden = false;
      moveChildToPopup(state);
      reply = "child-moved";
    } else {
      continue;
    }
    wl_display_roundtrip(state.display);
    std::println("{}", reply);
    std::fflush(stdout);
  }

  if (state.childFrame != nullptr) {
    wl_callback_destroy(state.childFrame);
  }
  if (state.subsurface != nullptr) {
    wl_subsurface_destroy(state.subsurface);
  }
  if (state.child != nullptr) {
    wl_surface_destroy(state.child);
  }
  if (state.toplevel != nullptr) {
    xdg_toplevel_destroy(state.toplevel);
  }
  if (state.xdgSurface != nullptr) {
    xdg_surface_destroy(state.xdgSurface);
  }
  if (state.surface != nullptr) {
    wl_surface_destroy(state.surface);
  }
  destroyBuffer(state.childBuffer);
  destroyBuffer(state.parentBuffer);
  destroyBuffer(state.popupBuffer);
  wl_display_disconnect(state.display);
  return EXIT_SUCCESS;
}
