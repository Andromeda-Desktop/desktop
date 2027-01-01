// Maps a top exclusive zone, a full-output background layer when the height is zero, or a 200x200 bottom-layer or
// red overlay-layer square. It stays mapped until that output closes the layer surface. `keyboard=none|on-demand|
// exclusive` picks the layer surface's keyboard interactivity, and every keyboard enter and leave the surface receives
// is logged. `release-on-escape` drops the interactivity to none when Escape is released. `popup-on-click` behaves like
// a bar opening a menu: the first left press switches the layer to on-demand and opens a grabbing xdg_popup.
// `popup-on-release` batches the release until the pointer frame and anchors its menu at the last valid position.
// LAYER_CONTROL enables stdin commands: frames LABEL COUNT, color LABEL AARRGGBB, child-color LABEL AARRGGBB,
// child-move LABEL X Y, margins LABEL TOP RIGHT BOTTOM LEFT, popup LABEL X, popup-fade LABEL SERIAL CURVE, and
// dsk-launch-from LABEL X Y W H. Each
// prints done after its frame callbacks arrive.
// LAYER_IMAGE names a raw width x height BGRA file (magick ... bgra:file) that replaces the fill of every buffer.
// LAYER_OPENING ("<role> <x> <y> <width> <height>") announces that glass before the first commit.
// LAYER_NAMESPACE sets the layer surface namespace. `token-on-click` behaves like the shell dock: each left press
// requests an xdg-activation token with that press serial and no surface, and prints `token NAME`. TOKEN_APP_ID is the
// app id that token names.

#include <wayland-client.h>

#define namespace namespace_
#include "dsk-surface-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include "commit-timing-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace {

  constexpr int kPopupSize = 80;

  const dsk_shape_v1_listener kPopupShapeListener = {
      .started = [](void* /*data*/, dsk_shape_v1* /*shape*/, uint32_t serial, uint32_t /*time*/) {
        std::println("popup-shape-started {}", serial);
        std::fflush(stdout);
      },
      .done = [](void* /*data*/, dsk_shape_v1* /*shape*/, uint32_t serial, uint32_t reason) {
        std::println("popup-shape-done {} {}", serial, reason);
        std::fflush(stdout);
      },
  };

  const dsk_surface_v1_listener kDskSurfaceListener = {
      .started = [](void* /*data*/, dsk_surface_v1* /*surface*/, uint32_t serial,
                    uint32_t /*time*/) {
        std::println("dsk-started {}", serial);
        std::fflush(stdout);
      },
      .done = [](void* /*data*/, dsk_surface_v1* /*surface*/, uint32_t serial,
                 uint32_t reason) {
        std::println("dsk-done {} {}", serial, reason);
        std::fflush(stdout);
      },
      .clip_mapped = [](void* /*data*/, dsk_surface_v1* /*surface*/, wl_fixed_t x, wl_fixed_t y, wl_fixed_t w,
                        wl_fixed_t h) {
        std::println("dsk-clip-mapped {} {} {} {}", wl_fixed_to_int(x), wl_fixed_to_int(y), wl_fixed_to_int(w),
                     wl_fixed_to_int(h));
        std::fflush(stdout);
      },
      .backdrop = [](void* /*data*/, dsk_surface_v1* /*surface*/, uint32_t tone) {
        std::println("dsk-backdrop {}", tone);
        std::fflush(stdout);
      },
      .density = [](void* /*data*/, dsk_surface_v1* /*surface*/, wl_fixed_t density) {
        std::println("dsk-density {:.2f}", wl_fixed_to_double(density));
        std::fflush(stdout);
      },
      .presence = [](void* /*data*/, dsk_surface_v1* /*surface*/, uint32_t presence) {
        std::println("dsk-presence {}", presence);
        std::fflush(stdout);
      },
      .backdrop_luminance = [](void* /*data*/, dsk_surface_v1* /*surface*/, wl_fixed_t luminance) {
        std::println("dsk-luminance {:.2f}", wl_fixed_to_double(luminance));
        std::fflush(stdout);
      },
      .shape_luminance = [](void*, dsk_surface_v1*, dsk_shape_v1*, wl_fixed_t, wl_fixed_t, wl_fixed_t) {},
      .frame_radius = [](void*, dsk_surface_v1*, uint32_t) {},
      .document_receiver = [](void*, dsk_surface_v1*, const char*) {},
      .document_offer = [](void*, dsk_surface_v1*, uint32_t) {},
      .document_observer = [](void*, dsk_surface_v1*, uint32_t) {},
      .document_placement = [](void*, dsk_surface_v1*, uint32_t) {},
      .ink = [](void* data, dsk_surface_v1*, dsk_shape_v1* shape, uint32_t ink, uint32_t animate) {
        // `data`: another name for the surface.
        const char* surface = data != nullptr ? static_cast<const char*>(data) : "surface";
        std::println("dsk-ink {} {} {}", shape != nullptr ? "shape" : surface,
                     ink == DSK_SURFACE_V1_GLASS_INK_BLACK ? "black" : "white", animate);
        std::fflush(stdout);
      },
      .moving = [](void*, dsk_surface_v1*, uint32_t) {},
      .glass_mask_ink = [](void*, dsk_surface_v1*, uint32_t, uint32_t) {},
      .backdrop_range = [](void* /*data*/, dsk_surface_v1* /*surface*/, wl_fixed_t darkest, wl_fixed_t brightest) {
        std::println("dsk-range {:.2f} {:.2f}", wl_fixed_to_double(darkest), wl_fixed_to_double(brightest));
        std::fflush(stdout);
      },
  };
  const dsk_surface_manager_v1_listener kDskManagerListener = {
      .interface_scale = [](void* /*data*/, dsk_surface_manager_v1* /*manager*/, uint32_t scale) {
        std::println("dsk-interface-scale {}", scale);
        std::fflush(stdout);
      },
  };
  const dsk_tracker_v1_listener kDskTrackerListener = {
      .interacting = [](void* /*data*/, dsk_tracker_v1* /*tracker*/, uint32_t /*time*/) {
        std::println("trk-interacting");
        std::fflush(stdout);
      },
      .inertia = [](void* /*data*/, dsk_tracker_v1* /*tracker*/, uint32_t /*time*/, wl_fixed_t target) {
        std::println("trk-inertia {}", wl_fixed_to_double(target));
        std::fflush(stdout);
      },
      .idle = [](void* /*data*/, dsk_tracker_v1* /*tracker*/, wl_fixed_t position) {
        std::println("trk-idle {}", wl_fixed_to_double(position));
        std::fflush(stdout);
      },
      .position = [](void* /*data*/, dsk_tracker_v1* /*tracker*/, uint32_t /*time*/, wl_fixed_t /*position*/) {},
  };
  struct Output {
    wl_output* resource = nullptr;
    std::string name;
  };

  struct Buffer {
    wl_buffer* resource = nullptr;
    void* pixels = MAP_FAILED;
    size_t size = 0;
    int width = 0;
    int height = 0;
  };

  struct State {
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    wl_subcompositor* subcompositor = nullptr;
    zwlr_layer_shell_v1* layerShell = nullptr;
    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    wl_pointer* pointer = nullptr;
    xdg_wm_base* wmBase = nullptr;
    xdg_activation_v1* activation = nullptr;
    bool tokenOnClick = false;
    ext_background_effect_manager_v1* blurManager = nullptr;
    ext_background_effect_surface_v1* blurEffect = nullptr;
    dsk_surface_manager_v1* dskManager = nullptr;
    dsk_surface_v1* dskSurface = nullptr;
    dsk_tracker_v1* dskTracker = nullptr;
    wp_commit_timing_manager_v1* timingManager = nullptr;
    wp_commit_timer_v1* commitTimer = nullptr;
    dsk_shape_v1* dskShape = nullptr;
    wl_surface* popupSurface = nullptr;
    xdg_surface* popupXdgSurface = nullptr;
    xdg_popup* popup = nullptr;
    Buffer popupBuffer;
    bool popupMapped = false;
    bool logPointer = false;
    bool popupOnClick = false;
    bool popupOnRelease = false;
    bool hasPointerPosition = false;
    int pointerX = 0;
    int pointerY = 0;
    uint32_t pendingReleaseSerial = 0;
    std::vector<std::unique_ptr<Output>> outputs;
    wl_surface* surface = nullptr;
    zwlr_layer_surface_v1* layerSurface = nullptr;
    wl_callback* frame = nullptr;
    Buffer buffer;
    wl_surface* childSurface = nullptr;
    wl_surface* sourceSurface = nullptr;
    zwlr_layer_surface_v1* sourceLayer = nullptr;
    Buffer sourceBuffer;
    wl_subsurface* childSubsurface = nullptr;
    Buffer childBuffer;
    std::vector<Buffer> glassBuffers;
    wl_surface* frameSurface = nullptr;
    std::string commands;
    std::string commandLabel;
    int remainingFrames = 0;
    int requestedFrames = 0;
    bool ready = false;
    bool closed = false;
    bool failed = false;
    uint32_t fillColor = 0xFF202020;
    bool logConfigures = false;
    bool releaseOnEscape = false;
    uint32_t keyboardInteractivity = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
  };

  void
  outputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
  void outputMode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
  void outputDone(void*, wl_output*) {}
  void outputScale(void*, wl_output*, int32_t) {}
  void outputName(void* data, wl_output*, const char* name) {
    static_cast<Output*>(data)->name = name != nullptr ? name : "";
  }
  void outputDescription(void*, wl_output*, const char*) {}

  constexpr wl_output_listener kOutputListener = {
      .geometry = outputGeometry,
      .mode = outputMode,
      .done = outputDone,
      .scale = outputScale,
      .name = outputName,
      .description = outputDescription,
  };

  Buffer createBuffer(State& state, int width, int height) {
    Buffer buffer{.width = width, .height = height};
    const int stride = width * 4;
    buffer.size = static_cast<size_t>(stride * height);
    const int fd = memfd_create("andromeda-layer-client", MFD_CLOEXEC);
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
    std::fill_n(static_cast<uint32_t*>(buffer.pixels), buffer.size / sizeof(uint32_t), state.fillColor);
    if (const char* path = std::getenv("LAYER_IMAGE"); path != nullptr) {
      if (FILE* file = std::fopen(path, "rb")) {
        if (std::fread(buffer.pixels, 1, buffer.size, file) != buffer.size) {
          std::println(stderr, "layer-client: LAYER_IMAGE '{}' is not a {}x{} bgra file", path, width, height);
        }
        std::fclose(file);
      }
    }
    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int>(buffer.size));
    buffer.resource = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buffer;
  }

  void destroyBuffer(Buffer& buffer) {
    if (buffer.resource != nullptr) {
      wl_buffer_destroy(buffer.resource);
    }
    if (buffer.pixels != MAP_FAILED) {
      munmap(buffer.pixels, buffer.size);
    }
    buffer = {};
  }

  void requestFrame(State& state);
  // `grabSerial`: grab the seat with it, as a bar's menu does; without it the popup takes no grab and no keyboard.
  void openPopup(State& state, std::optional<uint32_t> grabSerial, int anchorX = 0, int anchorY = 0);

  void frameDone(void* data, wl_callback* callback, uint32_t) {
    auto& state = *static_cast<State*>(data);
    wl_callback_destroy(callback);
    state.frame = nullptr;
    if (!state.ready) {
      state.ready = true;
      std::println("ready");
      std::fflush(stdout);
    }
    if (state.remainingFrames > 0) {
      if (--state.remainingFrames > 0) {
        requestFrame(state);
      } else {
        std::println("done {} callbacks {}", state.commandLabel, state.requestedFrames);
        std::fflush(stdout);
      }
    }
  }

  constexpr wl_callback_listener kFrameListener = {.done = frameDone};

  void requestFrame(State& state) {
    state.frame = wl_surface_frame(state.frameSurface);
    wl_callback_add_listener(state.frame, &kFrameListener, &state);
    wl_surface_commit(state.frameSurface);
  }

  extern const zwlr_layer_surface_v1_listener kSourceLayerListener;

  // The compositor holds the next commit for that long, as it holds one that waits for a fence.
  void holdNextCommit(State& state, uint32_t seconds) {
    if (state.commitTimer == nullptr) {
      state.commitTimer = wp_commit_timing_manager_v1_get_timer(state.timingManager, state.surface);
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t target = static_cast<uint64_t>(now.tv_sec) + seconds;
    wp_commit_timer_v1_set_timestamp(
        state.commitTimer, static_cast<uint32_t>(target >> 32U), static_cast<uint32_t>(target & 0xFFFFFFFFU),
        static_cast<uint32_t>(now.tv_nsec)
    );
  }

  void handleCommand(State& state, const std::string& line) {
    std::istringstream command(line);
    std::string action;
    command >> action >> state.commandLabel;
    if (state.commandLabel.empty() || state.frame != nullptr) {
      state.failed = state.closed = true;
      std::println(stderr, "layer-client: invalid or overlapping command '{}'", line);
      return;
    }
    state.frameSurface = state.surface;
    state.requestedFrames = 1;
    if (action == "frames") {
      command >> state.requestedFrames;
      if (state.requestedFrames <= 0) {
        command.setstate(std::ios::failbit);
      }
    } else if (action == "color" || action == "child-color") {
      uint32_t color = 0;
      command >> std::hex >> color;
      if (command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      const bool child = action == "child-color";
      if (child && state.childSurface == nullptr) {
        if (state.subcompositor == nullptr) {
          state.failed = state.closed = true;
          return;
        }
        state.childSurface = wl_compositor_create_surface(state.compositor);
        state.childSubsurface = wl_subcompositor_get_subsurface(state.subcompositor, state.childSurface, state.surface);
        wl_subsurface_set_desync(state.childSubsurface);
        wl_surface_commit(state.surface);
      }
      const uint32_t parentColor = state.fillColor;
      state.fillColor = color;
      Buffer replacement = createBuffer(state, child ? 200 : state.buffer.width, child ? 200 : state.buffer.height);
      if (child) {
        state.fillColor = parentColor;
      }
      if (replacement.resource == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      state.frameSurface = child ? state.childSurface : state.surface;
      wl_surface_attach(state.frameSurface, replacement.resource, 0, 0);
      wl_surface_damage_buffer(state.frameSurface, 0, 0, replacement.width, replacement.height);
      Buffer& previous = child ? state.childBuffer : state.buffer;
      destroyBuffer(previous);
      previous = replacement;
    } else if (action == "blur-region" || action == "blur-none") {
      // blur-region <label> <x> <y> <width> <height> [more rects]: ext-background-effect-v1 blur region of the layer
      // surface, the union of the rects.
      if (state.blurManager == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      if (state.blurEffect == nullptr) {
        state.blurEffect = ext_background_effect_manager_v1_get_background_effect(state.blurManager, state.surface);
      }
      if (action == "blur-none") {
        ext_background_effect_surface_v1_set_blur_region(state.blurEffect, nullptr);
      } else {
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        command >> std::dec >> x >> y >> width >> height;
        if (command.fail()) {
          state.failed = state.closed = true;
          return;
        }
        wl_region* region = wl_compositor_create_region(state.compositor);
        wl_region_add(region, x, y, width, height);
        while (command >> x >> y >> width >> height) {
          wl_region_add(region, x, y, width, height);
        }
        command.clear();
        ext_background_effect_surface_v1_set_blur_region(state.blurEffect, region);
        wl_region_destroy(region);
      }
    } else if (action == "dsk-animate" || action == "dsk-set") {
      // dsk-animate <label> <serial> <property> <curve> <a> <b> <c> <d>; dsk-set <label> <property> <a> <b> <c> <d>.
      // Prints "dsk-started <serial>" and "dsk-done <serial> <reason>" as the compositor sends them.
      if (state.dskManager == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      uint32_t serial = 0;
      uint32_t property = 0;
      uint32_t curve = 0;
      double a = 0.0;
      double b = 0.0;
      double c = 0.0;
      double d = 0.0;
      if (action == "dsk-animate") {
        command >> serial;
      }
      command >> property;
      if (action == "dsk-animate") {
        command >> curve;
      }
      command >> a >> b >> c >> d;
      if (command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (action == "dsk-animate") {
        dsk_surface_v1_animate(
            state.dskSurface, serial, property, curve, wl_fixed_from_double(a), wl_fixed_from_double(b),
            wl_fixed_from_double(c), wl_fixed_from_double(d)
        );
      } else {
        dsk_surface_v1_set(
            state.dskSurface, property, wl_fixed_from_double(a), wl_fixed_from_double(b), wl_fixed_from_double(c),
            wl_fixed_from_double(d)
        );
      }
    } else if (action == "dsk-shape" || action == "dsk-shape-loop") {
      // dsk-shape <label> <property> <a> <b> <c> <d>: sets a property of one dsk_shape_v1 (made on first use).
      // dsk-shape-loop <label> <serial> <property> <wave> <period_ms> <seed> <a> <b> <c> <d>: loops it.
      if (state.dskManager == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      if (state.dskShape == nullptr) {
        state.dskShape = dsk_surface_v1_get_shape(state.dskSurface);
      }
      uint32_t serial = 0;
      uint32_t property = 0;
      uint32_t wave = 0;
      uint32_t period = 0;
      uint32_t seed = 0;
      double a = 0.0;
      double b = 0.0;
      double c = 0.0;
      double d = 0.0;
      if (action == "dsk-shape-loop") {
        command >> serial >> property >> wave >> period >> seed;
      } else {
        command >> property;
      }
      command >> a >> b >> c >> d;
      if (command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (action == "dsk-shape-loop") {
        dsk_shape_v1_loop(
            state.dskShape, serial, property, wave, period, seed, wl_fixed_from_double(a), wl_fixed_from_double(b),
            wl_fixed_from_double(c), wl_fixed_from_double(d)
        );
      } else {
        dsk_shape_v1_set(
            state.dskShape, property, wl_fixed_from_double(a), wl_fixed_from_double(b), wl_fixed_from_double(c),
            wl_fixed_from_double(d)
        );
      }
    } else if (action == "dsk-new-shape") {
      // dsk-new-shape <label>: later dsk-shape commands go to a new dsk_shape_v1; the old one keeps its properties.
      state.dskShape = nullptr;
    } else if (action == "source") {
      // source <label> <x> <y>: a second, 100x50 bottom-layer surface at output x,y; prints source-mapped.
      int x = 0;
      int y = 0;
      command >> x >> y;
      if (command.fail() || state.sourceSurface != nullptr) {
        state.failed = state.closed = true;
        return;
      }
      state.sourceSurface = wl_compositor_create_surface(state.compositor);
      state.sourceLayer = zwlr_layer_shell_v1_get_layer_surface(
          state.layerShell, state.sourceSurface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "source"
      );
      zwlr_layer_surface_v1_add_listener(state.sourceLayer, &kSourceLayerListener, &state);
      zwlr_layer_surface_v1_set_size(state.sourceLayer, 100, 50);
      zwlr_layer_surface_v1_set_anchor(
          state.sourceLayer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
      );
      zwlr_layer_surface_v1_set_exclusive_zone(state.sourceLayer, -1);
      zwlr_layer_surface_v1_set_margin(state.sourceLayer, y, 0, 0, x);
      wl_surface_commit(state.sourceSurface);
    } else if (action == "dsk-clip-from") {
      // dsk-clip-from <label> <x> <y> <w> <h>: clip to a rect of the source surface.
      double x = 0.0;
      double y = 0.0;
      double w = 0.0;
      double h = 0.0;
      command >> x >> y >> w >> h;
      if (state.dskManager == nullptr || state.sourceSurface == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      dsk_surface_v1_set_clip_from(
          state.dskSurface, state.sourceSurface, wl_fixed_from_double(x), wl_fixed_from_double(y),
          wl_fixed_from_double(w), wl_fixed_from_double(h)
      );
    } else if (action == "dsk-launch-from") {
      // dsk-launch-from <label> <x> <y> <w> <h>: the next app launch token starts from this surface-local rect (v11).
      int x = 0;
      int y = 0;
      int w = 0;
      int h = 0;
      command >> x >> y >> w >> h;
      if (state.dskManager == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      dsk_surface_v1_launch_from(state.dskSurface, x, y, w, h);
    } else if (action == "dsk-goes-on") {
      // dsk-goes-on <label> <role> <x> <y> <width> <height>: a second top-layer surface announces that glass, going on
      // from the first one's (v33); its ink prints as "dsk-ink goes-on". It never draws and lives until the client ends.
      uint32_t role = 0;
      int x = 0;
      int y = 0;
      int w = 0;
      int h = 0;
      command >> role >> x >> y >> w >> h;
      if (state.dskSurface == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      static char name[] = "goes-on";
      static constexpr zwlr_layer_surface_v1_listener kListener = {
          .configure = [](void*, zwlr_layer_surface_v1*, uint32_t, uint32_t, uint32_t) {},
          .closed = [](void*, zwlr_layer_surface_v1*) {},
      };
      wl_surface* surface = wl_compositor_create_surface(state.compositor);
      zwlr_layer_surface_v1* layer = zwlr_layer_shell_v1_get_layer_surface(
          state.layerShell, surface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP, name
      );
      zwlr_layer_surface_v1_add_listener(layer, &kListener, nullptr);
      zwlr_layer_surface_v1_set_size(layer, static_cast<uint32_t>(x + w), static_cast<uint32_t>(y + h));
      dsk_surface_v1* dsk = dsk_surface_manager_v1_get_surface(state.dskManager, surface);
      dsk_surface_v1_add_listener(dsk, &kDskSurfaceListener, name);
      dsk_surface_v1_announce_glass(dsk, role, x, y, w, h, state.dskSurface);
      wl_surface_commit(surface);
    } else if (action == "dsk-elevation") {
      // dsk-elevation <label> <level>: 0 none, 1 e1, 2 e2.
      uint32_t level = 0;
      command >> level;
      if (state.dskManager == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      dsk_surface_v1_set_elevation(state.dskSurface, level);
    } else if (action == "dsk-secure") {
      // dsk-secure <label> <0|1>: needs LAYER_DSK_VERSION=14.
      uint32_t secure = 0;
      command >> secure;
      if (state.dskManager == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      dsk_surface_v1_set_secure(state.dskSurface, secure);
    } else if (action == "dsk-visible") {
      // dsk-visible <label> <x> <y> <w> <h>: needs LAYER_DSK_VERSION=8.
      int32_t x = 0;
      int32_t y = 0;
      int32_t width = 0;
      int32_t height = 0;
      command >> x >> y >> width >> height;
      if (state.dskManager == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      wl_region* region = wl_compositor_create_region(state.compositor);
      wl_region_add(region, x, y, width, height);
      dsk_surface_v1_set_visible_region(state.dskSurface, region);
      wl_region_destroy(region);
    } else if (action == "dsk-exclude") {
      // dsk-exclude <label> <0|1> [hold-seconds]: needs LAYER_DSK_VERSION=36.
      uint32_t excluded = 0;
      command >> excluded;
      if (!command.eof()) {
        uint32_t seconds = 0;
        command >> seconds;
        holdNextCommit(state, seconds);
      }
      if (state.dskManager == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      dsk_surface_v1_set_capture_excluded(state.dskSurface, excluded);
    } else if (action == "dsk-glass-mask" || action == "dsk-glass-front" || action == "dsk-glass-opacity"
               || action == "dsk-glass-frost") {
      // dsk-glass-mask <label> <x> <y> <w> <h>: glass in the shape of that box inset by 4 px; a zero size removes it.
      // dsk-glass-front <label> <alpha>: a front over the left half of the mask's box; -1 removes it.
      // dsk-glass-opacity <label> <percent>: needs LAYER_DSK_VERSION=37.
      // dsk-glass-frost <label> <percent>: needs LAYER_DSK_VERSION=39, the others 35.
      if (state.dskManager == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      const uint32_t neededVersion = action == "dsk-glass-frost" ? DSK_SURFACE_V1_SET_GLASS_MASK_FROST_SINCE_VERSION
          : action == "dsk-glass-opacity"                        ? DSK_SURFACE_V1_SET_GLASS_MASK_OPACITY_SINCE_VERSION
                                                                 : DSK_SURFACE_V1_SET_GLASS_MASK_FRONT_SINCE_VERSION;
      if (dsk_surface_v1_get_version(state.dskSurface) < neededVersion) {
        state.failed = state.closed = true;
        return;
      }
      if (action == "dsk-glass-opacity") {
        int percent = 100;
        command >> percent;
        dsk_surface_v1_set_glass_mask_opacity(state.dskSurface, wl_fixed_from_double(percent / 100.0));
      } else if (action == "dsk-glass-frost") {
        int percent = 0;
        command >> percent;
        dsk_surface_v1_set_glass_mask_frost(state.dskSurface, wl_fixed_from_double(percent / 100.0));
      } else if (action == "dsk-glass-front") {
        int alpha = 0;
        command >> alpha;
        wl_buffer* front = nullptr;
        if (alpha >= 0) {
          Buffer buffer = createBuffer(state, 100, 1);
          if (buffer.resource == nullptr) {
            state.failed = state.closed = true;
            return;
          }
          auto* pixels = static_cast<uint32_t*>(buffer.pixels);
          for (int x = 0; x < 100; ++x) {
            pixels[x] = x < 50 ? static_cast<uint32_t>(alpha) << 24 : 0U;
          }
          front = buffer.resource;
          state.glassBuffers.push_back(buffer);
        }
        dsk_surface_v1_set_glass_mask_front(state.dskSurface, front);
      } else {
        int x = 0, y = 0, width = 0, height = 0;
        command >> x >> y >> width >> height;
        wl_buffer* mask = nullptr;
        if (width > 0 && height > 0) {
          Buffer buffer = createBuffer(state, width, height);
          if (buffer.resource == nullptr) {
            state.failed = state.closed = true;
            return;
          }
          // A rectangle as a distance map: alpha and red hold 0.5 - distance / (2 * spread), no normal.
          constexpr float kSpread = 4.0F;
          auto* pixels = static_cast<uint32_t*>(buffer.pixels);
          for (int row = 0; row < height; ++row) {
            for (int column = 0; column < width; ++column) {
              const float px = static_cast<float>(column) + 0.5F;
              const float py = static_cast<float>(row) + 0.5F;
              const float inside = std::min(
                  {px - kSpread, static_cast<float>(width) - kSpread - px, py - kSpread,
                   static_cast<float>(height) - kSpread - py}
              );
              const auto value = static_cast<uint32_t>(
                  std::clamp(0.5F + inside / (2.0F * kSpread), 0.0F, 1.0F) * 65535.0F
              );
              pixels[row * width + column] = (value >> 8) << 24 | (value & 0xFFU) << 16 | 0x8080U;
            }
          }
          mask = buffer.resource;
          state.glassBuffers.push_back(buffer);
          dsk_surface_v1_set_glass_mask_shape(
              state.dskSurface, wl_fixed_from_double(kSpread), wl_fixed_from_int(height)
          );
        }
        dsk_surface_v1_set_glass_mask(state.dskSurface, mask, x, y, width, height);
      }
    } else if (action == "dsk-probe") {
      // dsk-probe <label> <0|1>: needs LAYER_DSK_VERSION=21; prints dsk-luminance lines.
      uint32_t enabled = 0;
      command >> enabled;
      if (state.dskManager == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      dsk_surface_v1_set_backdrop_probe(state.dskSurface, enabled);
    } else if (action == "dsk-probe-rect") {
      // dsk-probe-rect <label> <x> <y> <w> <h>: needs LAYER_DSK_VERSION=25.
      int x = 0, y = 0, width = 0, height = 0;
      command >> x >> y >> width >> height;
      if (state.dskManager == nullptr || command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      if (dsk_surface_v1_get_version(state.dskSurface) < DSK_SURFACE_V1_SET_BACKDROP_PROBE_RECT_SINCE_VERSION) {
        state.failed = state.closed = true;
        return;
      }
      dsk_surface_v1_set_backdrop_probe_rect(state.dskSurface, x, y, width, height);
    } else if (action == "dsk-track") {
      // dsk-track <label> <fingers> <min> <max> <snap>...: a vertical tracker bound to translate.y over min..max.
      if (state.dskManager == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      if (state.dskSurface == nullptr) {
        state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
        dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
      }
      uint32_t fingers = 0;
      double min = 0.0;
      double max = 0.0;
      command >> fingers >> min >> max;
      if (command.fail()) {
        state.failed = state.closed = true;
        return;
      }
      dsk_tracker_v1* tracker = dsk_surface_manager_v1_get_tracker(state.dskManager, state.surface);
      state.dskTracker = tracker;
      dsk_tracker_v1_add_listener(tracker, &kDskTrackerListener, nullptr);
      dsk_tracker_v1_set_source(tracker, DSK_TRACKER_V1_AXIS_VERTICAL, fingers, nullptr);
      dsk_tracker_v1_set_range(tracker, wl_fixed_from_double(min), wl_fixed_from_double(max));
      for (double snap = 0.0; command >> snap;) {
        dsk_tracker_v1_add_snap(tracker, wl_fixed_from_double(snap));
      }
      command.clear();
      dsk_tracker_v1_bind(
          tracker, state.dskSurface, 0, 1, wl_fixed_from_double(min), wl_fixed_from_double(max),
          wl_fixed_from_double(min), wl_fixed_from_double(max)
      );
      wl_surface_commit(state.surface);
    } else if (action == "dsk-rebind") {
      // dsk-rebind <min> <max>: binds translate.x as well and commits, as a client that binds on interacting does.
      double min = 0.0;
      double max = 0.0;
      command >> min >> max;
      if (command.fail() || state.dskTracker == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      dsk_tracker_v1_bind(
          state.dskTracker, state.dskSurface, 0, 0, wl_fixed_from_double(min), wl_fixed_from_double(max), 0, 0
      );
      wl_surface_commit(state.surface);
    } else if (action == "dsk-move") {
      // dsk-move <label> <position> <curve>: the tracker moves there on that dsk_surface_v1.curve.
      double position = 0.0;
      uint32_t curve = 0;
      command >> position >> curve;
      if (command.fail() || state.dskTracker == nullptr) {
        state.failed = state.closed = true;
        return;
      }
      dsk_tracker_v1_move_to(state.dskTracker, wl_fixed_from_double(position), curve);
      wl_surface_commit(state.surface);
    } else if (action == "child-move") {
      int x = 0;
      int y = 0;
      command >> x >> y;
      if (state.childSubsurface == nullptr) {
        command.setstate(std::ios::failbit);
      } else {
        wl_subsurface_set_position(state.childSubsurface, x, y);
      }
    } else if (action == "popup") {
      // popup <label> <x>: an ungrabbed 80x80 xdg_popup in the fill colour, just below the surface's top edge at x.
      int x = 0;
      command >> x;
      if (state.wmBase == nullptr || state.popup != nullptr) {
        command.setstate(std::ios::failbit);
      } else {
        openPopup(state, std::nullopt, x, 0);
      }
    } else if (action == "popup-fade") {
      // popup-fade <label> <serial> <curve>: the mapped popup's glass shape fades in from opacity 0 (needs
      // LAYER_DSK_VERSION=27); prints "popup-shape-started <serial>" and "popup-shape-done <serial> <reason>".
      uint32_t serial = 0;
      uint32_t curve = 0;
      command >> serial >> curve;
      if (state.dskManager == nullptr || !state.popupMapped || command.fail()) {
        command.setstate(std::ios::failbit);
      } else {
        dsk_surface_v1* surface = dsk_surface_manager_v1_get_surface(state.dskManager, state.popupSurface);
        dsk_shape_v1* shape = dsk_surface_v1_get_shape(surface);
        dsk_shape_v1_add_listener(shape, &kPopupShapeListener, nullptr);
        const wl_fixed_t size = wl_fixed_from_int(kPopupSize);
        dsk_shape_v1_set(shape, DSK_SURFACE_V1_PROPERTY_CLIP, 0, 0, size, size);
        dsk_shape_v1_set(shape, DSK_SURFACE_V1_PROPERTY_OPACITY, 0, 0, 0, 0);
        dsk_shape_v1_animate(shape, serial, DSK_SURFACE_V1_PROPERTY_OPACITY, curve, wl_fixed_from_int(1), 0, 0, 0);
        wl_surface_commit(state.popupSurface);
      }
    } else if (action == "margins") {
      int top = 0;
      int right = 0;
      int bottom = 0;
      int left = 0;
      command >> top >> right >> bottom >> left;
      zwlr_layer_surface_v1_set_margin(state.layerSurface, top, right, bottom, left);
    } else {
      command.setstate(std::ios::failbit);
    }
    if (command.fail()) {
      state.failed = state.closed = true;
      std::println(stderr, "layer-client: invalid command '{}'", line);
      return;
    }
    state.remainingFrames = state.requestedFrames;
    requestFrame(state);
  }

  void readCommands(State& state) {
    char buffer[1024];
    const ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (count <= 0) {
      if (count == 0 || (errno != EINTR && errno != EAGAIN)) {
        state.closed = true;
      }
      return;
    }
    state.commands.append(buffer, static_cast<size_t>(count));
    size_t newline = 0;
    while ((newline = state.commands.find('\n')) != std::string::npos) {
      const std::string command = state.commands.substr(0, newline);
      state.commands.erase(0, newline + 1);
      handleCommand(state, command);
      if (state.closed) {
        return;
      }
    }
  }

  void
  layerConfigure(void* data, zwlr_layer_surface_v1* layerSurface, uint32_t serial, uint32_t width, uint32_t height) {
    auto& state = *static_cast<State*>(data);
    zwlr_layer_surface_v1_ack_configure(layerSurface, serial);
    const int configuredWidth = std::max(1, static_cast<int>(width));
    const int configuredHeight = std::max(1, static_cast<int>(height));
    if (state.logConfigures) {
      std::println("configured-size={}x{}", configuredWidth, configuredHeight);
    }
    if (state.buffer.resource == nullptr
        || state.buffer.width != configuredWidth
        || state.buffer.height != configuredHeight) {
      destroyBuffer(state.buffer);
      state.buffer = createBuffer(state, configuredWidth, configuredHeight);
    }
    if (state.buffer.resource == nullptr) {
      state.failed = true;
      state.closed = true;
      return;
    }
    wl_surface_attach(state.surface, state.buffer.resource, 0, 0);
    wl_surface_damage_buffer(state.surface, 0, 0, configuredWidth, configuredHeight);
    if (!state.ready && state.frame == nullptr) {
      state.frame = wl_surface_frame(state.surface);
      wl_callback_add_listener(state.frame, &kFrameListener, &state);
    }
    wl_surface_commit(state.surface);
  }

  void layerClosed(void* data, zwlr_layer_surface_v1*) { static_cast<State*>(data)->closed = true; }

  constexpr zwlr_layer_surface_v1_listener kLayerSurfaceListener = {
      .configure = layerConfigure,
      .closed = layerClosed,
  };

  void sourceConfigure(void* data, zwlr_layer_surface_v1* layer, uint32_t serial, uint32_t, uint32_t) {
    auto& state = *static_cast<State*>(data);
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    if (state.sourceBuffer.resource == nullptr) {
      state.sourceBuffer = createBuffer(state, 100, 50);
      wl_surface_attach(state.sourceSurface, state.sourceBuffer.resource, 0, 0);
      wl_surface_damage_buffer(state.sourceSurface, 0, 0, 100, 50);
      std::println("source-mapped");
      std::fflush(stdout);
    }
    wl_surface_commit(state.sourceSurface);
  }

  const zwlr_layer_surface_v1_listener kSourceLayerListener = {
      .configure = sourceConfigure,
      .closed = layerClosed,
  };

  void keyboardKeymap(void*, wl_keyboard*, uint32_t, int32_t fd, uint32_t) { close(fd); }
  void keyboardEnter(void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) { std::println("keyboard-enter"); }
  void keyboardLeave(void*, wl_keyboard*, uint32_t, wl_surface*) { std::println("keyboard-leave"); }
  void keyboardKey(void* data, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t keyState) {
    std::println("keyboard-key code={} state={}", key, keyState);
    auto& state = *static_cast<State*>(data);
    if (state.releaseOnEscape && key == 1 && keyState == WL_KEYBOARD_KEY_STATE_RELEASED) {
      zwlr_layer_surface_v1_set_keyboard_interactivity(
          state.layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
      );
      wl_surface_commit(state.surface);
    }
  }
  void keyboardModifiers(void*, wl_keyboard*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
  void keyboardRepeatInfo(void*, wl_keyboard*, int32_t, int32_t) {}

  void popupSurfaceConfigure(void* data, xdg_surface* xdgSurface, uint32_t serial) {
    auto& state = *static_cast<State*>(data);
    xdg_surface_ack_configure(xdgSurface, serial);
    if (state.popupMapped) {
      return;
    }
    state.popupMapped = true;
    wl_surface_attach(state.popupSurface, state.popupBuffer.resource, 0, 0);
    wl_surface_damage_buffer(state.popupSurface, 0, 0, kPopupSize, kPopupSize);
    wl_surface_commit(state.popupSurface);
    std::println("popup-mapped");
  }

  constexpr xdg_surface_listener kPopupXdgSurfaceListener = {.configure = popupSurfaceConfigure};

  void popupConfigure(void*, xdg_popup*, int32_t x, int32_t y, int32_t width, int32_t height) {
    std::println("popup-configure x={} y={} width={} height={}", x, y, width, height);
  }
  void popupDone(void*, xdg_popup*) { std::println("popup-done"); }
  void popupRepositioned(void*, xdg_popup*, uint32_t) {}

  constexpr xdg_popup_listener kPopupListener = {
      .configure = popupConfigure,
      .popup_done = popupDone,
      .repositioned = popupRepositioned,
  };

  // Mirrors a bar opening a menu: the layer surface only asks for the keyboard right before its popup grabs it.
  void openPopup(State& state, std::optional<uint32_t> grabSerial, int anchorX, int anchorY) {
    if (grabSerial) {
      zwlr_layer_surface_v1_set_keyboard_interactivity(
          state.layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
      );
      wl_surface_commit(state.surface);
    }
    if (state.popupBuffer.resource == nullptr) {
      state.popupBuffer = createBuffer(state, kPopupSize, kPopupSize);
    }

    state.popupSurface = wl_compositor_create_surface(state.compositor);
    state.popupXdgSurface = xdg_wm_base_get_xdg_surface(state.wmBase, state.popupSurface);
    xdg_surface_add_listener(state.popupXdgSurface, &kPopupXdgSurfaceListener, &state);
    xdg_positioner* positioner = xdg_wm_base_create_positioner(state.wmBase);
    xdg_positioner_set_size(positioner, kPopupSize, kPopupSize);
    xdg_positioner_set_anchor_rect(positioner, anchorX, anchorY, 1, 1);
    xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_BOTTOM_LEFT);
    xdg_positioner_set_gravity(positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    state.popup = xdg_surface_get_popup(state.popupXdgSurface, nullptr, positioner);
    xdg_positioner_destroy(positioner);
    xdg_popup_add_listener(state.popup, &kPopupListener, &state);
    zwlr_layer_surface_v1_get_popup(state.layerSurface, state.popup);
    if (grabSerial) {
      xdg_popup_grab(state.popup, state.seat, *grabSerial);
    }
    wl_surface_commit(state.popupSurface);
    std::println("popup-requested");
  }

  void pointerEnter(void* data, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) {
    auto& state = *static_cast<State*>(data);
    state.hasPointerPosition = true;
    state.pointerX = wl_fixed_to_int(x);
    state.pointerY = wl_fixed_to_int(y);
  }
  void pointerLeave(void* data, wl_pointer*, uint32_t, wl_surface*) {
    static_cast<State*>(data)->hasPointerPosition = false;
    std::println("pointer-leave");
    std::fflush(stdout);
  }
  void pointerMotion(void* data, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    auto& state = *static_cast<State*>(data);
    state.hasPointerPosition = true;
    state.pointerX = wl_fixed_to_int(x);
    state.pointerY = wl_fixed_to_int(y);
  }
  void pointerButton(void* data, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t buttonState) {
    constexpr uint32_t kLeftButton = 0x110;
    auto& state = *static_cast<State*>(data);
    if (state.logPointer && button == kLeftButton && buttonState == WL_POINTER_BUTTON_STATE_PRESSED) {
      std::println("pointer-press {} {}", state.pointerX, state.pointerY);
      std::fflush(stdout);
    }
    if (state.tokenOnClick && button == kLeftButton && buttonState == WL_POINTER_BUTTON_STATE_PRESSED) {
      static constexpr xdg_activation_token_v1_listener kTokenListener = {
          .done = [](void*, xdg_activation_token_v1* token, const char* name) {
            std::println("token {}", name);
            std::fflush(stdout);
            xdg_activation_token_v1_destroy(token);
          },
      };
      xdg_activation_token_v1* token = xdg_activation_v1_get_activation_token(state.activation);
      xdg_activation_token_v1_add_listener(token, &kTokenListener, nullptr);
      xdg_activation_token_v1_set_serial(token, serial, state.seat);
      if (const char* target = std::getenv("TOKEN_APP_ID"); target != nullptr) {
        xdg_activation_token_v1_set_app_id(token, target);
      }
      xdg_activation_token_v1_commit(token);
    }
    if (state.popupOnClick
        && button == kLeftButton
        && buttonState == WL_POINTER_BUTTON_STATE_PRESSED
        && state.popup == nullptr) {
      openPopup(state, serial);
    }
    if (state.popupOnRelease
        && button == kLeftButton
        && buttonState == WL_POINTER_BUTTON_STATE_RELEASED
        && state.popup == nullptr) {
      state.pendingReleaseSerial = serial;
    }
  }
  void pointerAxis(void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {}
  void pointerFrame(void* data, wl_pointer*) {
    auto& state = *static_cast<State*>(data);
    if (state.pendingReleaseSerial == 0) {
      return;
    }
    const int x = state.hasPointerPosition ? state.pointerX : 0;
    const int y = state.hasPointerPosition ? state.pointerY : 0;
    std::println("pointer-release-frame valid={} x={} y={}", state.hasPointerPosition, x, y);
    openPopup(state, state.pendingReleaseSerial, x, y);
    state.pendingReleaseSerial = 0;
  }
  void pointerAxisSource(void*, wl_pointer*, uint32_t) {}
  void pointerAxisStop(void*, wl_pointer*, uint32_t, uint32_t) {}
  void pointerAxisDiscrete(void*, wl_pointer*, uint32_t, int32_t) {}
  void pointerAxisValue120(void*, wl_pointer*, uint32_t, int32_t) {}
  void pointerAxisRelativeDirection(void*, wl_pointer*, uint32_t, uint32_t) {}
#ifdef WL_POINTER_WARP_SINCE_VERSION
  void pointerWarp(void*, wl_pointer*, wl_fixed_t, wl_fixed_t) {}
#endif

  constexpr wl_pointer_listener kPointerListener = {
      .enter = pointerEnter,
      .leave = pointerLeave,
      .motion = pointerMotion,
      .button = pointerButton,
      .axis = pointerAxis,
      .frame = pointerFrame,
      .axis_source = pointerAxisSource,
      .axis_stop = pointerAxisStop,
      .axis_discrete = pointerAxisDiscrete,
      .axis_value120 = pointerAxisValue120,
      .axis_relative_direction = pointerAxisRelativeDirection,
#ifdef WL_POINTER_WARP_SINCE_VERSION
      .warp = pointerWarp,
#endif
  };

  void wmBasePing(void*, xdg_wm_base* wmBase, uint32_t serial) { xdg_wm_base_pong(wmBase, serial); }

  constexpr xdg_wm_base_listener kWmBaseListener = {.ping = wmBasePing};

  constexpr wl_keyboard_listener kKeyboardListener = {
      .keymap = keyboardKeymap,
      .enter = keyboardEnter,
      .leave = keyboardLeave,
      .key = keyboardKey,
      .modifiers = keyboardModifiers,
      .repeat_info = keyboardRepeatInfo,
  };

  // The harness creates and destroys virtual keyboards while the client runs, so the capability comes and goes.
  void seatCapabilities(void* data, wl_seat* seat, uint32_t capabilities) {
    auto& state = *static_cast<State*>(data);
    const bool hasKeyboard = (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    if (hasKeyboard && state.keyboard == nullptr) {
      state.keyboard = wl_seat_get_keyboard(seat);
      wl_keyboard_add_listener(state.keyboard, &kKeyboardListener, &state);
    } else if (!hasKeyboard && state.keyboard != nullptr) {
      wl_keyboard_release(state.keyboard);
      state.keyboard = nullptr;
    }
    if ((state.popupOnClick || state.popupOnRelease || state.logPointer || state.tokenOnClick)
        && (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0
        && state.pointer == nullptr) {
      state.pointer = wl_seat_get_pointer(seat);
      wl_pointer_add_listener(state.pointer, &kPointerListener, &state);
    }
  }

  void seatName(void*, wl_seat*, const char*) {}

  constexpr wl_seat_listener kSeatListener = {
      .capabilities = seatCapabilities,
      .name = seatName,
  };

  void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto& state = *static_cast<State*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
      state.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
      state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, wl_subcompositor_interface.name) == 0) {
      state.subcompositor =
          static_cast<wl_subcompositor*>(wl_registry_bind(registry, name, &wl_subcompositor_interface, 1));
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
      state.seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 5U)));
      wl_seat_add_listener(state.seat, &kSeatListener, &state);
    } else if (std::strcmp(interface, xdg_activation_v1_interface.name) == 0) {
      state.activation = static_cast<xdg_activation_v1*>(wl_registry_bind(registry, name, &xdg_activation_v1_interface, 1));
    } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
      state.layerShell = static_cast<zwlr_layer_shell_v1*>(
          wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, std::min(version, 4U))
      );
    } else if (std::strcmp(interface, dsk_surface_manager_v1_interface.name) == 0) {
      // LAYER_DSK_VERSION lowers the bound version to test the since= gates.
      const char* requested = std::getenv("LAYER_DSK_VERSION");
      const auto bound = std::min(version, requested != nullptr ? static_cast<uint32_t>(std::atoi(requested)) : 4U);
      state.dskManager = static_cast<dsk_surface_manager_v1*>(
          wl_registry_bind(registry, name, &dsk_surface_manager_v1_interface, bound)
      );
      dsk_surface_manager_v1_add_listener(state.dskManager, &kDskManagerListener, nullptr);
    } else if (std::strcmp(interface, wp_commit_timing_manager_v1_interface.name) == 0) {
      state.timingManager = static_cast<wp_commit_timing_manager_v1*>(
          wl_registry_bind(registry, name, &wp_commit_timing_manager_v1_interface, 1)
      );
    } else if (std::strcmp(interface, ext_background_effect_manager_v1_interface.name) == 0) {
      state.blurManager = static_cast<ext_background_effect_manager_v1*>(
          wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1)
      );
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
      state.wmBase =
          static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, std::min(version, 6U)));
      xdg_wm_base_add_listener(state.wmBase, &kWmBaseListener, &state);
    } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
      auto output = std::make_unique<Output>();
      output->resource =
          static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 4U)));
      wl_output_add_listener(output->resource, &kOutputListener, output.get());
      state.outputs.push_back(std::move(output));
    }
  }

  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

  constexpr wl_registry_listener kRegistryListener = {
      .global = registryGlobal,
      .global_remove = registryGlobalRemove,
  };
} // namespace

int main(int argc, char** argv) {
  // Checks tail this log while the client keeps running, so a full stdio buffer would hide events until exit.
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc < 3) {
    std::println(
        "usage: layer-client <output> <exclusive-height-or-zero-background> [bottom-layer|overlay-layer] "
        "[log-configures] "
        "[keyboard=none|on-demand|exclusive] [release-on-escape] [popup-on-click|popup-on-release]"
    );
    return EXIT_FAILURE;
  }
  const std::string outputName = argv[1];
  const int exclusiveHeight = std::atoi(argv[2]);
  if (exclusiveHeight < 0) {
    std::println(stderr, "layer-client: exclusive height must not be negative");
    return EXIT_FAILURE;
  }

  State state;
  // A 200x200 bottom-layer square in the top-left corner, which the overview mirrors into every workspace preview.
  bool bottom = false;
  bool overlay = false;
  for (int index = 3; index < argc; ++index) {
    const std::string option = argv[index];
    if (option == "bottom-layer") {
      bottom = true;
    } else if (option == "overlay-layer") {
      overlay = true;
    } else if (option == "keyboard=none") {
      state.keyboardInteractivity = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
    } else if (option == "keyboard=on-demand") {
      state.keyboardInteractivity = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
    } else if (option == "keyboard=exclusive") {
      state.keyboardInteractivity = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
    } else if (option == "release-on-escape") {
      state.releaseOnEscape = true;
    } else if (option == "log-configures") {
      state.logConfigures = true;
    } else if (option == "log-pointer") {
      state.logPointer = true;
    } else if (option == "popup-on-click") {
      state.popupOnClick = true;
    } else if (option == "popup-on-release") {
      state.popupOnRelease = true;
    } else if (option == "token-on-click") {
      state.tokenOnClick = true;
    } else {
      std::println(stderr, "layer-client: unknown option '{}'", option);
      return EXIT_FAILURE;
    }
  }

  const bool background = !bottom && !overlay && exclusiveHeight == 0;
  if (background) {
    state.fillColor = 0xFF5577AA;
  } else if (bottom) {
    state.fillColor = 0xFF00FF00;
  } else if (overlay) {
    state.fillColor = 0xFFFF0000;
  }
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println(stderr, "layer-client: cannot connect to WAYLAND_DISPLAY");
    return EXIT_FAILURE;
  }
  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, &state);
  wl_display_roundtrip(state.display);
  wl_display_roundtrip(state.display);

  const auto selected =
      std::ranges::find_if(state.outputs, [&outputName](const auto& output) { return output->name == outputName; });
  if (state.compositor == nullptr
      || state.shm == nullptr
      || state.layerShell == nullptr
      || ((state.popupOnClick || state.popupOnRelease) && (state.wmBase == nullptr || state.seat == nullptr))
      || (state.tokenOnClick && (state.activation == nullptr || state.seat == nullptr))
      || selected == state.outputs.end()) {
    std::println(stderr, "layer-client: missing protocol or output '{}'", outputName);
    return EXIT_FAILURE;
  }
  if (state.popupOnClick || state.popupOnRelease) {
    const uint32_t fillColor = state.fillColor;
    if (state.popupOnRelease) {
      state.fillColor = 0xFFFFAA00;
    }
    state.popupBuffer = createBuffer(state, kPopupSize, kPopupSize);
    state.fillColor = fillColor;
    if (state.popupBuffer.resource == nullptr) {
      std::println(stderr, "layer-client: failed to allocate the popup buffer");
      return EXIT_FAILURE;
    }
  }

  uint32_t layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
  if (background) {
    layer = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
  } else if (bottom) {
    layer = ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
  } else if (overlay) {
    layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
  }
  state.surface = wl_compositor_create_surface(state.compositor);
  const char* layerNamespace = std::getenv("LAYER_NAMESPACE");
  state.layerSurface = zwlr_layer_shell_v1_get_layer_surface(
      state.layerShell, state.surface, (*selected)->resource, layer,
      layerNamespace != nullptr ? layerNamespace : "andromeda-output-restore-regression"
  );
  zwlr_layer_surface_v1_add_listener(state.layerSurface, &kLayerSurfaceListener, &state);
  if (state.keyboardInteractivity != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
    zwlr_layer_surface_v1_set_keyboard_interactivity(state.layerSurface, state.keyboardInteractivity);
  }
  uint32_t anchors = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
  if (bottom || overlay) {
    zwlr_layer_surface_v1_set_size(state.layerSurface, 200, 200);
    if (overlay) {
      zwlr_layer_surface_v1_set_exclusive_zone(state.layerSurface, -1);
    }
  } else {
    zwlr_layer_surface_v1_set_size(state.layerSurface, 0, background ? 0U : static_cast<uint32_t>(exclusiveHeight));
    anchors |= ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    if (background) {
      anchors |= ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
      zwlr_layer_surface_v1_set_exclusive_zone(state.layerSurface, -1);
    } else {
      // LAYER_EXCLUSIVE overrides the reserved zone (-1: a full-width strip that reserves nothing).
      const char* exclusive = std::getenv("LAYER_EXCLUSIVE");
      zwlr_layer_surface_v1_set_exclusive_zone(
          state.layerSurface, exclusive != nullptr ? std::atoi(exclusive) : exclusiveHeight
      );
    }
  }
  zwlr_layer_surface_v1_set_anchor(state.layerSurface, anchors);
  if (const char* opening = std::getenv("LAYER_OPENING"); opening != nullptr) {
    std::istringstream announced(opening);
    uint32_t role = 0;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    announced >> role >> x >> y >> width >> height;
    if (announced.fail() || state.dskManager == nullptr) {
      std::println(stderr, "layer-client: LAYER_OPENING needs a role, a box and dsk_surface_manager_v1");
      return EXIT_FAILURE;
    }
    state.dskSurface = dsk_surface_manager_v1_get_surface(state.dskManager, state.surface);
    dsk_surface_v1_add_listener(state.dskSurface, &kDskSurfaceListener, nullptr);
    dsk_surface_v1_announce_glass(state.dskSurface, role, x, y, width, height, nullptr);
  }
  wl_surface_commit(state.surface);

  const bool control = std::getenv("LAYER_CONTROL") != nullptr;
  while (!state.closed && wl_display_dispatch_pending(state.display) >= 0) {
    if (wl_display_flush(state.display) < 0 && errno != EAGAIN) {
      state.failed = true;
      break;
    }
    pollfd sources[] = {
        {.fd = wl_display_get_fd(state.display), .events = POLLIN, .revents = 0},
        {.fd = control ? STDIN_FILENO : -1, .events = POLLIN, .revents = 0},
    };
    if (poll(sources, 2, -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      state.failed = true;
      break;
    }
    if ((sources[0].revents & (POLLERR | POLLHUP)) != 0
        || ((sources[0].revents & POLLIN) != 0 && wl_display_dispatch(state.display) < 0)) {
      break;
    }
    if ((sources[1].revents & (POLLIN | POLLHUP)) != 0) {
      readCommands(state);
    }
  }

  if (state.frame != nullptr) {
    wl_callback_destroy(state.frame);
  }
  if (state.popup != nullptr) {
    xdg_popup_destroy(state.popup);
    xdg_surface_destroy(state.popupXdgSurface);
    wl_surface_destroy(state.popupSurface);
  }
  destroyBuffer(state.popupBuffer);
  if (state.childSubsurface != nullptr) {
    wl_subsurface_destroy(state.childSubsurface);
    wl_surface_destroy(state.childSurface);
  }
  destroyBuffer(state.childBuffer);
  if (state.pointer != nullptr) {
    wl_pointer_release(state.pointer);
  }
  if (state.wmBase != nullptr) {
    xdg_wm_base_destroy(state.wmBase);
  }
  zwlr_layer_surface_v1_destroy(state.layerSurface);
  wl_surface_destroy(state.surface);
  destroyBuffer(state.buffer);
  if (state.keyboard != nullptr) {
    wl_keyboard_release(state.keyboard);
  }
  if (state.seat != nullptr) {
    wl_seat_release(state.seat);
  }
  for (const auto& output : state.outputs) {
    wl_output_release(output->resource);
  }
  if (!state.closed) {
    // The compositor closes the socket after a protocol error: read the error event the loop left unread.
    wl_display_dispatch(state.display);
  }
  if (wl_display_get_error(state.display) == EPROTO) {
    std::println("protocol-error");
    std::fflush(stdout);
  }
  zwlr_layer_shell_v1_destroy(state.layerShell);
  wl_shm_destroy(state.shm);
  if (state.subcompositor != nullptr) {
    wl_subcompositor_destroy(state.subcompositor);
  }
  wl_compositor_destroy(state.compositor);
  wl_registry_destroy(registry);
  wl_display_disconnect(state.display);
  return state.failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
