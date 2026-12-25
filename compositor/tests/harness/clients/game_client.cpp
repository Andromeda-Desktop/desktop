// Harness helper that behaves like a fullscreen game: dmabufs a display can scan out, drawn at a rate of its own.
// Usage: game-client FPS SECONDS
// GAME_WINDOW=WxH: in a window of that size. GAME_TITLE: its title. GAME_PICTURE: a file of 1280x720 pixels (XRGB8888,
// no header) to show. GAME_STUTTER=MS: one frame that long every three seconds.
//   FPS  0 follows frame callbacks (V-Sync); otherwise that many frames per second, never waiting for the display
//        (a mailbox swapchain)
// Without /dev/udmabuf or linux-dmabuf it draws into shared memory, which no display scans out.
// Prints "mapped", then after SECONDS one line of what the display showed, from wp_presentation:
//   shown=N dropped=N age_mean=MS age_p95=MS age_max=MS
// age is the time from the start of a frame, when a game reads its input, to the vblank that shows it. The first
// second is left out. Exits 77 where wp_presentation is missing.
#include "linux-dmabuf-v1-client-protocol.h"
#include "presentation-time-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <linux/udmabuf.h>
#include <poll.h>
#include <print>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

namespace {

  constexpr uint64_t kSecond = 1'000'000'000;

  uint64_t nowNs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * kSecond + static_cast<uint64_t>(now.tv_nsec);
  }

  struct Buffer {
    wl_buffer* handle = nullptr;
    uint32_t* pixels = nullptr;
    bool busy = false;
  };

  struct State {
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    xdg_wm_base* wmBase = nullptr;
    zwp_linux_dmabuf_v1* dmabuf = nullptr;
    wp_presentation* presentation = nullptr;
    int width = 0;
    int height = 0;
    bool configured = false;
    bool frameDone = true;
    uint64_t measureFrom = 0;
    uint64_t dropped = 0;
    std::vector<double> agesMs;
  };

  struct Frame {
    State* state;
    uint64_t startedNs;
  };

  void onGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    auto* state = static_cast<State*>(data);
    const std::string_view advertised = interface;
    if (advertised == wl_compositor_interface.name) {
      state->compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
    } else if (advertised == wl_shm_interface.name) {
      state->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (advertised == xdg_wm_base_interface.name) {
      state->wmBase = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
    } else if (advertised == zwp_linux_dmabuf_v1_interface.name && version >= 3) {
      state->dmabuf =
          static_cast<zwp_linux_dmabuf_v1*>(wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 3));
    } else if (advertised == wp_presentation_interface.name) {
      state->presentation =
          static_cast<wp_presentation*>(wl_registry_bind(registry, name, &wp_presentation_interface, 1));
    }
  }
  constexpr wl_registry_listener kRegistry = {.global = onGlobal, .global_remove = [](void*, wl_registry*, uint32_t) {}};

  constexpr xdg_wm_base_listener kWmBase = {
      .ping = [](void*, xdg_wm_base* base, uint32_t serial) { xdg_wm_base_pong(base, serial); }
  };

  constexpr xdg_surface_listener kXdgSurface = {.configure = [](void* data, xdg_surface* surface, uint32_t serial) {
    xdg_surface_ack_configure(surface, serial);
    static_cast<State*>(data)->configured = true;
  }};

  constexpr xdg_toplevel_listener kToplevel = {
      .configure =
          [](void* data, xdg_toplevel*, int32_t width, int32_t height, wl_array*) {
            auto* state = static_cast<State*>(data);
            // The buffers are made once, for the first size that fills the screen.
            if (state->width == 0 && width > 0) {
              state->width = width;
              state->height = height;
            }
          },
      .close = [](void*, xdg_toplevel*) { std::exit(0); },
      .configure_bounds = [](void*, xdg_toplevel*, int32_t, int32_t) {},
      .wm_capabilities = [](void*, xdg_toplevel*, wl_array*) {},
  };

  constexpr wl_buffer_listener kBuffer = {.release = [](void* data, wl_buffer*) {
    static_cast<Buffer*>(data)->busy = false;
  }};

  constexpr wl_callback_listener kFrame = {.done = [](void* data, wl_callback* callback, uint32_t) {
    static_cast<State*>(data)->frameDone = true;
    wl_callback_destroy(callback);
  }};

  constexpr wp_presentation_feedback_listener kFeedback = {
      .sync_output = [](void*, struct wp_presentation_feedback*, wl_output*) {},
      .presented =
          [](void* data, struct wp_presentation_feedback* feedback, uint32_t secHi, uint32_t secLo, uint32_t nsec, uint32_t,
             uint32_t, uint32_t, uint32_t) {
            auto* frame = static_cast<Frame*>(data);
            const uint64_t shown = ((static_cast<uint64_t>(secHi) << 32U) | secLo) * kSecond + nsec;
            if (frame->startedNs >= frame->state->measureFrom) {
              frame->state->agesMs.push_back(static_cast<double>(shown - frame->startedNs) / 1e6);
            }
            wp_presentation_feedback_destroy(feedback);
            delete frame;
          },
      .discarded =
          [](void* data, struct wp_presentation_feedback* feedback) {
            auto* frame = static_cast<Frame*>(data);
            if (frame->startedNs >= frame->state->measureFrom) {
              ++frame->state->dropped;
            }
            wp_presentation_feedback_destroy(feedback);
            delete frame;
          },
  };

  bool makeBuffer(State& state, int udmabuf, Buffer& buffer) {
    const auto stride = static_cast<uint32_t>(state.width) * 4;
    const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const size_t size = (static_cast<size_t>(stride) * static_cast<size_t>(state.height) + page - 1) / page * page;
    const int memory = memfd_create("game-client", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    if (memory < 0 || ftruncate(memory, static_cast<off_t>(size)) != 0
        || fcntl(memory, F_ADD_SEALS, F_SEAL_SHRINK) != 0) {
      return false;
    }
    void* mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, memory, 0);
    if (mapped == MAP_FAILED) {
      return false;
    }
    buffer.pixels = static_cast<uint32_t*>(mapped);
    if (udmabuf < 0 || state.dmabuf == nullptr) {
      wl_shm_pool* pool = wl_shm_create_pool(state.shm, memory, static_cast<int32_t>(size));
      buffer.handle = wl_shm_pool_create_buffer(pool, 0, state.width, state.height, static_cast<int32_t>(stride), WL_SHM_FORMAT_XRGB8888);
      wl_shm_pool_destroy(pool);
      close(memory);
      wl_buffer_add_listener(buffer.handle, &kBuffer, &buffer);
      return true;
    }
    udmabuf_create create{.memfd = static_cast<uint32_t>(memory), .flags = UDMABUF_FLAGS_CLOEXEC, .offset = 0, .size = size};
    const int fd = ioctl(udmabuf, UDMABUF_CREATE, &create);
    close(memory);
    if (fd < 0) {
      return false;
    }
    zwp_linux_buffer_params_v1* params = zwp_linux_dmabuf_v1_create_params(state.dmabuf);
    zwp_linux_buffer_params_v1_add(params, fd, 0, 0, stride, 0, 0); // DRM_FORMAT_MOD_LINEAR
    buffer.handle =
        zwp_linux_buffer_params_v1_create_immed(params, state.width, state.height, DRM_FORMAT_XRGB8888, 0);
    zwp_linux_buffer_params_v1_destroy(params);
    close(fd);
    wl_buffer_add_listener(buffer.handle, &kBuffer, &buffer);
    return true;
  }

  // Dispatches events until `until`; false when the connection ended.
  bool dispatchUntil(wl_display* display, uint64_t until) {
    for (;;) {
      while (wl_display_prepare_read(display) != 0) {
        wl_display_dispatch_pending(display);
      }
      wl_display_flush(display);
      const uint64_t now = nowNs();
      const uint64_t left = until > now ? until - now : 0;
      const timespec timeout{.tv_sec = static_cast<time_t>(left / kSecond), .tv_nsec = static_cast<long>(left % kSecond)};
      pollfd fd{.fd = wl_display_get_fd(display), .events = POLLIN, .revents = 0};
      if (ppoll(&fd, 1, &timeout, nullptr) > 0) {
        if (wl_display_read_events(display) != 0) {
          return false;
        }
        wl_display_dispatch_pending(display);
      } else {
        wl_display_cancel_read(display);
      }
      if (nowNs() >= until) {
        return wl_display_get_error(display) == 0;
      }
    }
  }

} // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::println(stderr, "usage: game-client FPS SECONDS");
    return 2;
  }
  const auto fps = static_cast<uint64_t>(std::atoi(argv[1]));
  const auto seconds = static_cast<uint64_t>(std::atoi(argv[2]));
  const int udmabuf = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
  wl_display* display = wl_display_connect(nullptr);
  if (display == nullptr) {
    std::println(stderr, "no Wayland display");
    return 1;
  }
  State state;
  wl_registry* registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &kRegistry, &state);
  wl_display_roundtrip(display);
  if (state.shm == nullptr || state.presentation == nullptr) {
    std::println(stderr, "skip: no wp_presentation");
    return 77;
  }
  xdg_wm_base_add_listener(state.wmBase, &kWmBase, &state);
  wl_surface* surface = wl_compositor_create_surface(state.compositor);
  xdg_surface* xdgSurface = xdg_wm_base_get_xdg_surface(state.wmBase, surface);
  xdg_surface_add_listener(xdgSurface, &kXdgSurface, &state);
  xdg_toplevel* toplevel = xdg_surface_get_toplevel(xdgSurface);
  xdg_toplevel_add_listener(toplevel, &kToplevel, &state);
  const char* title = std::getenv("GAME_TITLE");
  xdg_toplevel_set_title(toplevel, title != nullptr ? title : "Game client");
  xdg_toplevel_set_app_id(toplevel, "game-client");
  int windowWidth = 0;
  int windowHeight = 0;
  if (const char* window = std::getenv("GAME_WINDOW"); window != nullptr) {
    std::sscanf(window, "%dx%d", &windowWidth, &windowHeight);
  } else {
    xdg_toplevel_set_fullscreen(toplevel, nullptr);
  }
  wl_surface_commit(surface);
  while (!state.configured) {
    if (wl_display_dispatch(display) < 0) {
      return 1;
    }
  }
  // A compositor without a display yet leaves the size to the window.
  if (state.width == 0 || state.height == 0) {
    state.width = windowWidth > 0 ? windowWidth : 1280;
    state.height = windowHeight > 0 ? windowHeight : 720;
  }

  std::array<Buffer, 4> buffers;
  for (Buffer& buffer : buffers) {
    if (!makeBuffer(state, udmabuf, buffer)) {
      std::println(stderr, "skip: no scanout buffer: {}", std::strerror(errno));
      return 77;
    }
  }
  if (const char* path = std::getenv("GAME_PICTURE"); path != nullptr) {
    constexpr int kWide = 1280;
    constexpr int kHigh = 720;
    std::vector<uint32_t> picture(static_cast<size_t>(kWide) * kHigh);
    if (std::FILE* file = std::fopen(path, "rb"); file != nullptr) {
      (void)std::fread(picture.data(), sizeof(uint32_t), picture.size(), file);
      std::fclose(file);
    }
    for (Buffer& buffer : buffers) {
      for (int y = 0; y < state.height; ++y) {
        for (int x = 0; x < state.width; ++x) {
          buffer.pixels[y * state.width + x] = picture[static_cast<size_t>(y * kHigh / state.height * kWide + x * kWide / state.width)];
        }
      }
    }
  }
  const char* stutterMs = std::getenv("GAME_STUTTER");
  const uint64_t stutter = stutterMs != nullptr ? static_cast<uint64_t>(std::atoi(stutterMs)) * 1'000'000 : 0;
  uint64_t nextStutter = nowNs() + 3 * kSecond;
  wl_region* opaque = wl_compositor_create_region(state.compositor);
  wl_region_add(opaque, 0, 0, state.width, state.height);
  wl_surface_set_opaque_region(surface, opaque);

  const uint64_t start = nowNs();
  const uint64_t end = start + (seconds + 1) * kSecond;
  state.measureFrom = start + kSecond;
  const uint64_t period = fps > 0 ? kSecond / fps : 0;
  uint64_t frameStart = start;
  for (uint32_t frame = 0; nowNs() < end; ++frame) {
    if (period == 0) {
      while (!state.frameDone) {
        if (wl_display_dispatch(display) < 0) {
          return 1;
        }
      }
      frameStart = nowNs();
      state.frameDone = false;
      wl_callback_add_listener(wl_surface_frame(surface), &kFrame, &state);
    }
    Buffer* buffer = nullptr;
    while ((buffer = std::ranges::find_if(buffers, [](const Buffer& b) { return !b.busy; })) == buffers.end()) {
      if (wl_display_dispatch(display) < 0) {
        return 1;
      }
    }
    // One moving column: enough to see on a recording, nothing to wait for.
    for (int y = 0; y < state.height && std::getenv("GAME_PICTURE") == nullptr; y += 4) {
      buffer->pixels[y * state.width + static_cast<int>(frame % static_cast<uint32_t>(state.width))] = 0xFFFFFFFF;
    }
    // The drawing time of an uncapped game is its whole period.
    if (period != 0 && !dispatchUntil(display, frameStart + period)) {
      return 1;
    }
    if (stutter != 0 && nowNs() >= nextStutter) {
      nextStutter += 3 * kSecond;
      if (!dispatchUntil(display, nowNs() + stutter)) {
        return 1;
      }
    }
    buffer->busy = true;
    struct wp_presentation_feedback* feedback = wp_presentation_feedback(state.presentation, surface);
    wp_presentation_feedback_add_listener(feedback, &kFeedback, new Frame{&state, frameStart});
    wl_surface_attach(surface, buffer->handle, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, state.width, state.height);
    wl_surface_commit(surface);
    wl_display_flush(display);
    if (frame == 0) {
      std::println("mapped");
      std::fflush(stdout);
    }
    frameStart = period != 0 ? std::max(frameStart + period, nowNs() - period) : frameStart;
  }
  dispatchUntil(display, nowNs() + kSecond / 5);

  std::ranges::sort(state.agesMs);
  if (state.agesMs.empty()) {
    std::println(stderr, "nothing was shown");
    return 1;
  }
  double sum = 0.0;
  for (const double age : state.agesMs) {
    sum += age;
  }
  const size_t count = state.agesMs.size();
  std::println(
      "shown={} dropped={} age_mean={:.2f} age_p95={:.2f} age_max={:.2f}", count, state.dropped,
      sum / static_cast<double>(count), state.agesMs[count * 95 / 100], state.agesMs.back()
  );
  return 0;
}
