// Captures outputs or a foreign toplevel through ext-image-copy-capture and prints every delivered frame and its size.
// One process can hold a cursor session on one output and a pixel-only session on another
// over a single connection, matching a portal process, so a same-client mixed capture can
// be regression-tested. Without --cursor the primary target is the pixel-only consumer; with --cursor it also creates
// a cursor session, the consumer whose cursor metadata only reaches a recording through a delivered main frame. The
// metadata payloads themselves are not asserted here: a headless backend has no DRM plane, so its cursor source
// always reports "no cursor". That is the running-session matrix; what the compositor's gate reads is the cursor
// session's attachment to a source, which is why both roles run in this one client.
// CAPTURE_CONTROL enables stdin sync LABEL commands, reporting each output's delivered frame count after a roundtrip.
// --window selects a toplevel identifier; buffer constraints changes recreate the shared-memory target.
// --thumbnail WxH takes the window's source from andromeda_toplevel_thumbnail_manager_v1 with those bounds; it prints
// "thumbnail-manager-missing" when the compositor offers no such global. --drop-source destroys the source object once
// its session exists, as the protocol allows. --save PATH writes every shared-memory frame
// to PATH as a PNG and then prints "saved LABEL N". --record PATH appends the bare pixels of every shared-memory frame it
// gets to PATH, four bytes each, and "WIDTH HEIGHT MILLISECONDS FORMAT NANOSECONDS" to PATH.idx. It asks for the next frame
// before it writes the last one, and SIGTERM ends it once all are written. It gets no frame that comes before it asked
// again, so whoever needs every one compares the nanoseconds with `andromeda output-frames`, which names them the same way.
// A protocol error ends the client with "protocol-error INTERFACE CODE".
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"

#include "andromeda-toplevel-thumbnail-v1-client-protocol.h"
#include <cairo.h>
#include <cstring>
#include <fcntl.h>
#include <gbm.h>
#include <xf86drm.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

namespace {
  // One capture role; a process runs one or two of these over its single wl_display connection.
  struct Target {
    std::string label;
    wl_output* output = nullptr;
    ext_image_capture_source_v1* source = nullptr;
    ext_image_copy_capture_session_v1* session = nullptr;
    ext_image_copy_capture_frame_v1* frame = nullptr;
    wl_buffer* buffer = nullptr;
    std::string_view wantedOutput;
    std::string_view wantedWindow;
    ext_foreign_toplevel_handle_v1* toplevel = nullptr;
    bool thumbnail = false;
    uint32_t thumbnailWidth = 0;
    uint32_t thumbnailHeight = 0;
    bool dropSource = false;
    std::string savePath;
    std::FILE* record = nullptr;
    std::uint64_t shownAt = 0; // in ns
    bool wantCursor = false;
    bool started = false;
    // Separate from `started`: session's done event arrive after startCapture() set it.
    bool announced = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bufferWidth = 0;
    uint32_t bufferHeight = 0;
    uint32_t frameWidth = 0;
    uint32_t frameHeight = 0;
    uint32_t format = 0;
    uint32_t frames = 0;
    uint32_t damage = 0;
    const std::uint32_t* pixels = nullptr;
    std::size_t pixelCount = 0;
  };

  struct State {
    wl_display* display = nullptr;
    wl_shm* shm = nullptr;
    // --dmabuf: GPU buffers on the device the session names, so the compositor copies with a render pass.
    bool dmabuf = false;
    zwp_linux_dmabuf_v1* linuxDmabuf = nullptr;
    dev_t dmabufDevice = 0;
    gbm_device* gbm = nullptr;
    wl_pointer* pointer = nullptr;
    ext_output_image_capture_source_manager_v1* sourceManager = nullptr;
    ext_foreign_toplevel_image_capture_source_manager_v1* windowSourceManager = nullptr;
    andromeda_toplevel_thumbnail_manager_v1* thumbnailManager = nullptr;
    ext_image_copy_capture_manager_v1* copyManager = nullptr;
    Target primary;
    Target pixel;
  } state;

  void printLine(std::string_view text) {
    std::println("{}", text);
    std::fflush(stdout);
  }

  void printTarget(const Target& target, std::string_view text) {
    std::println("{} {}", text, target.label);
    std::fflush(stdout);
  }

  bool pixelWanted() { return !state.pixel.wantedOutput.empty(); }

  void outputName(void*, wl_output* output, const char* name) {
    const std::string_view entry(name);
    if (state.primary.wantedWindow.empty()
        && state.primary.output == nullptr
        && (state.primary.wantedOutput.empty() || state.primary.wantedOutput == name)) {
      state.primary.output = output;
      state.primary.label = name;
    }
    if (state.pixel.output == nullptr && !state.pixel.wantedOutput.empty() && state.pixel.wantedOutput == entry) {
      state.pixel.output = output;
      state.pixel.label = name;
    }
  }

  void
  outputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
  void outputMode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
  void outputDone(void*, wl_output*) {}
  void outputScale(void*, wl_output*, int32_t) {}
  void outputDescription(void*, wl_output*, const char*) {}
  constexpr wl_output_listener kOutputListener = {
      .geometry = outputGeometry,
      .mode = outputMode,
      .done = outputDone,
      .scale = outputScale,
      .name = outputName,
      .description = outputDescription,
  };

  void seatCapabilities(void*, wl_seat* seat, uint32_t capabilities) {
    if (state.primary.wantCursor && state.pointer == nullptr && (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0) {
      state.pointer = wl_seat_get_pointer(seat);
    }
  }
  void seatName(void*, wl_seat*, const char*) {}
  constexpr wl_seat_listener kSeatListener = {.capabilities = seatCapabilities, .name = seatName};

  void requestFrame(Target& target);
  void createBuffer(Target& target);

  // Writes recorded frames on its own thread, each from the buffer it came in.
  class Recorder {
  public:
    struct Frame {
      wl_buffer* buffer = nullptr;
      const std::uint32_t* pixels = nullptr;
      std::size_t pixelCount = 0;
      std::uint32_t width = 0;
      std::uint32_t height = 0;
      std::uint32_t format = 0;
      std::uint64_t shownAt = 0;
    };

    ~Recorder() { finish(); }

    void start(std::FILE* record, std::FILE* index) {
      m_record = record;
      m_index = index;
      m_thread = std::thread([this] { write(); });
    }

    // The target goes on with a buffer that is written already, or with none.
    void take(Target& target) {
      const std::scoped_lock lock(m_mutex);
      m_frames.push_back({.buffer = target.buffer, .pixels = target.pixels, .pixelCount = target.pixelCount,
                          .width = target.bufferWidth, .height = target.bufferHeight, .format = target.format,
                          .shownAt = target.shownAt});
      target.buffer = nullptr;
      target.pixels = nullptr;
      target.pixelCount = 0;
      for (auto it = m_free.begin(); it != m_free.end(); ++it) {
        if (it->width == target.width && it->height == target.height) {
          target.buffer = it->buffer;
          target.pixels = it->pixels;
          target.pixelCount = it->pixelCount;
          m_free.erase(it);
          break;
        }
      }
      m_changed.notify_one();
    }

    // Another buffer for later: the time to make one is longer than the time to the next frame.
    void lay(Target& target) {
      const std::scoped_lock lock(m_mutex);
      m_free.push_back({.buffer = target.buffer, .pixels = target.pixels, .pixelCount = target.pixelCount,
                        .width = target.bufferWidth, .height = target.bufferHeight, .format = target.format});
      target.buffer = nullptr;
      target.pixels = nullptr;
      target.pixelCount = 0;
    }

    void finish() {
      if (!m_thread.joinable()) {
        return;
      }
      {
        const std::scoped_lock lock(m_mutex);
        m_ends = true;
        m_changed.notify_one();
      }
      m_thread.join();
      std::fclose(m_record);
      std::fclose(m_index);
    }

  private:
    void write() {
      std::unique_lock lock(m_mutex);
      while (true) {
        m_changed.wait(lock, [this] { return m_ends || !m_frames.empty(); });
        if (m_frames.empty()) {
          return;
        }
        const Frame frame = m_frames.front();
        m_frames.pop_front();
        lock.unlock();
        std::fwrite(frame.pixels, sizeof(std::uint32_t), frame.pixelCount, m_record);
        std::fflush(m_record);
        std::println(m_index, "{} {} {} {} {}", frame.width, frame.height, frame.shownAt / 1000000, frame.format, frame.shownAt);
        std::fflush(m_index);
        lock.lock();
        m_free.push_back(frame);
      }
    }

    std::FILE* m_record = nullptr;
    std::FILE* m_index = nullptr;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::deque<Frame> m_frames;
    std::vector<Frame> m_free;
    bool m_ends = false;
    std::thread m_thread;
  } recorder;

  volatile std::sig_atomic_t ended = 0;

  // Writes the frame through a temporary file, so a reader never sees a partial PNG.
  bool savePng(const Target& target) {
    const bool alpha = target.format == WL_SHM_FORMAT_ARGB8888 || target.format == WL_SHM_FORMAT_ABGR8888;
    const bool swapRedBlue = target.format == WL_SHM_FORMAT_ABGR8888 || target.format == WL_SHM_FORMAT_XBGR8888;
    if (target.pixels == nullptr
        || !(alpha || swapRedBlue || target.format == WL_SHM_FORMAT_XRGB8888)) {
      return false;
    }
    cairo_surface_t* surface = cairo_image_surface_create(
        alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, static_cast<int>(target.bufferWidth),
        static_cast<int>(target.bufferHeight)
    );
    cairo_surface_flush(surface);
    unsigned char* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    for (uint32_t y = 0; y < target.bufferHeight; ++y) {
      auto* row = reinterpret_cast<std::uint32_t*>(data + static_cast<std::ptrdiff_t>(y) * stride);
      const std::uint32_t* source = target.pixels + static_cast<std::size_t>(y) * target.bufferWidth;
      for (uint32_t x = 0; x < target.bufferWidth; ++x) {
        const std::uint32_t pixel = source[x];
        row[x] = swapRedBlue ? (pixel & 0xFF00FF00U) | ((pixel & 0xFFU) << 16) | ((pixel >> 16) & 0xFFU) : pixel;
      }
    }
    cairo_surface_mark_dirty(surface);
    const std::string temporary = target.savePath + ".part";
    const bool written = cairo_surface_write_to_png(surface, temporary.c_str()) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(surface);
    return written && std::rename(temporary.c_str(), target.savePath.c_str()) == 0;
  }

  void frameTransform(void*, ext_image_copy_capture_frame_v1*, uint32_t) {}
  void frameDamage(void* data, ext_image_copy_capture_frame_v1*, int32_t, int32_t, int32_t, int32_t) {
    static_cast<Target*>(data)->damage++;
  }
  void framePresentationTime(
      void* data, ext_image_copy_capture_frame_v1*, uint32_t secondsHigh, uint32_t secondsLow, uint32_t nanoseconds
  ) {
    static_cast<Target*>(data)->shownAt =
        ((static_cast<std::uint64_t>(secondsHigh) << 32) | secondsLow) * 1000000000 + nanoseconds;
  }
  void frameReady(void* data, ext_image_copy_capture_frame_v1* frame) {
    auto& target = *static_cast<Target*>(data);
    target.frames++;
    std::println(
        "frame {} {} damage {} size {} {}", target.label, target.frames, target.damage, target.frameWidth,
        target.frameHeight
    );
    // CAPTURE_PIXELS: whether the whole frame is one colour (a lock blank) and that colour, so a check can tell a
    // covered output from one that shows content.
    if (target.pixels != nullptr && std::getenv("CAPTURE_PIXELS") != nullptr) {
      const bool uniform = std::all_of(
          target.pixels, target.pixels + target.pixelCount, [&](std::uint32_t p) { return p == target.pixels[0]; }
      );
      std::println("pixels {} uniform={} color={:08x}", target.label, uniform ? 1 : 0, target.pixels[0]);
    }
    if (!target.savePath.empty()) {
      std::println("{} {} {}", savePng(target) ? "saved" : "save-failed", target.label, target.frames);
    }
    if (target.record != nullptr && target.pixels != nullptr) {
      recorder.take(target);
      createBuffer(target);
    }
    std::fflush(stdout);
    ext_image_copy_capture_frame_v1_destroy(frame);
    target.frame = nullptr;
    requestFrame(target);
  }
  void frameFailed(void* data, ext_image_copy_capture_frame_v1* frame, uint32_t reason) {
    auto& target = *static_cast<Target*>(data);
    std::println("failed {} {}", target.label, reason);
    std::fflush(stdout);
    ext_image_copy_capture_frame_v1_destroy(frame);
    target.frame = nullptr;
    requestFrame(target);
  }
  constexpr ext_image_copy_capture_frame_v1_listener kFrameListener = {
      .transform = frameTransform,
      .damage = frameDamage,
      .presentation_time = framePresentationTime,
      .ready = frameReady,
      .failed = frameFailed,
  };

  gbm_device* openGbm() {
    if (state.gbm != nullptr || state.dmabufDevice == 0) {
      return state.gbm;
    }
    drmDevice* drm = nullptr;
    if (drmGetDeviceFromDevId(state.dmabufDevice, 0, &drm) != 0) {
      return nullptr;
    }
    const int fd = (drm->available_nodes & (1 << DRM_NODE_RENDER)) != 0
        ? open(drm->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC)
        : -1;
    drmFreeDevice(&drm);
    state.gbm = fd >= 0 ? gbm_create_device(fd) : nullptr;
    return state.gbm;
  }

  wl_buffer* createDmabuf(const Target& target) {
    gbm_device* gbm = openGbm();
    gbm_bo* bo = gbm != nullptr ? gbm_bo_create(
                                      gbm, target.width, target.height, GBM_FORMAT_XRGB8888,
                                      GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING
                                  )
                                : nullptr;
    if (bo == nullptr || state.linuxDmabuf == nullptr) {
      return nullptr;
    }
    const uint64_t modifier = gbm_bo_get_modifier(bo);
    const int fd = gbm_bo_get_fd(bo);
    zwp_linux_buffer_params_v1* params = zwp_linux_dmabuf_v1_create_params(state.linuxDmabuf);
    zwp_linux_buffer_params_v1_add(
        params, fd, 0, gbm_bo_get_offset(bo, 0), gbm_bo_get_stride(bo), static_cast<uint32_t>(modifier >> 32),
        static_cast<uint32_t>(modifier & 0xFFFFFFFFU)
    );
    wl_buffer* buffer = zwp_linux_buffer_params_v1_create_immed(
        params, static_cast<int32_t>(target.width), static_cast<int32_t>(target.height), GBM_FORMAT_XRGB8888, 0
    );
    zwp_linux_buffer_params_v1_destroy(params);
    close(fd);
    return buffer;
  }

  void createBuffer(Target& target) {
    if (state.dmabuf && target.width != 0 && target.height != 0 && target.buffer == nullptr) {
      target.buffer = createDmabuf(target);
      if (target.buffer == nullptr) {
        printTarget(target, "buffer-failed");
        std::exit(1);
      }
      target.bufferWidth = target.width;
      target.bufferHeight = target.height;
      return;
    }
    if (state.shm == nullptr || state.dmabuf
        || target.width == 0
        || target.height == 0
        || (target.buffer != nullptr && target.bufferWidth == target.width && target.bufferHeight == target.height)) {
      return;
    }
    if (target.buffer != nullptr) {
      wl_buffer_destroy(target.buffer);
    }
    const int stride = static_cast<int>(target.width) * 4;
    const std::size_t size = static_cast<std::size_t>(stride) * target.height;
    const int fd = memfd_create("capture-buffer", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) != 0) {
      printTarget(target, "buffer-failed");
      std::exit(1);
    }
    wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int>(size));
    target.buffer = wl_shm_pool_create_buffer(
        pool, 0, static_cast<int>(target.width), static_cast<int>(target.height), stride,
        target.format != 0 ? target.format : static_cast<std::uint32_t>(WL_SHM_FORMAT_ARGB8888)
    );
    wl_shm_pool_destroy(pool);
    if (target.pixels != nullptr) {
      munmap(const_cast<std::uint32_t*>(target.pixels), target.pixelCount * 4);
    }
    // Filled in now: the compositor does not wait for pages while it copies a frame.
    void* map = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, 0);
    target.pixels = map == MAP_FAILED ? nullptr : static_cast<const std::uint32_t*>(map);
    target.pixelCount = target.pixels != nullptr ? size / 4 : 0;
    close(fd);
    target.bufferWidth = target.width;
    target.bufferHeight = target.height;
  }

  void requestFrame(Target& target) {
    if (target.session == nullptr || target.buffer == nullptr || target.frame != nullptr) {
      return;
    }
    target.damage = 0;
    target.frameWidth = target.bufferWidth;
    target.frameHeight = target.bufferHeight;
    target.frame = ext_image_copy_capture_session_v1_create_frame(target.session);
    ext_image_copy_capture_frame_v1_add_listener(target.frame, &kFrameListener, &target);
    ext_image_copy_capture_frame_v1_attach_buffer(target.frame, target.buffer);
    ext_image_copy_capture_frame_v1_capture(target.frame);
  }

  void sessionBufferSize(void* data, ext_image_copy_capture_session_v1*, uint32_t width, uint32_t height) {
    auto& target = *static_cast<Target*>(data);
    target.width = width;
    target.height = height;
  }
  void sessionShmFormat(void* data, ext_image_copy_capture_session_v1*, uint32_t format) {
    auto& target = *static_cast<Target*>(data);
    if (target.format == 0) {
      target.format = format;
    }
  }

  void sessionDmabufDevice(void*, ext_image_copy_capture_session_v1*, wl_array* device) {
    if (device->size == sizeof(dev_t)) {
      std::memcpy(&state.dmabufDevice, device->data, sizeof(dev_t));
    }
  }
  void sessionDmabufFormat(void*, ext_image_copy_capture_session_v1*, uint32_t, wl_array*) {}
  void sessionDone(void* data, ext_image_copy_capture_session_v1*) {
    auto& target = *static_cast<Target*>(data);
    std::println("constraints {} {} {}", target.label, target.width, target.height);
    std::fflush(stdout);
    if (!target.announced) {
      target.announced = true;
      printTarget(target, "session-ready");
    }
    constexpr int kLaid = 8;
    for (int i = 0; target.record != nullptr && target.frame == nullptr && i < kLaid; ++i) {
      createBuffer(target);
      recorder.lay(target);
    }
    createBuffer(target);
    requestFrame(target);
  }
  void sessionStopped(void* data, ext_image_copy_capture_session_v1*) {
    printTarget(*static_cast<Target*>(data), "session-stopped");
  }
  constexpr ext_image_copy_capture_session_v1_listener kSessionListener = {
      .buffer_size = sessionBufferSize,
      .shm_format = sessionShmFormat,
      .dmabuf_device = sessionDmabufDevice,
      .dmabuf_format = sessionDmabufFormat,
      .done = sessionDone,
      .stopped = sessionStopped,
  };

  void startCapture(Target& target) {
    if (target.started
        || state.shm == nullptr
        || state.copyManager == nullptr
        || (target.wantCursor && state.pointer == nullptr)) {
      return;
    }
    if (target.wantedWindow.empty()) {
      if (target.output == nullptr || state.sourceManager == nullptr) {
        return;
      }
      target.source = ext_output_image_capture_source_manager_v1_create_source(state.sourceManager, target.output);
    } else if (target.thumbnail) {
      if (target.toplevel == nullptr || state.thumbnailManager == nullptr) {
        return;
      }
      target.source = andromeda_toplevel_thumbnail_manager_v1_create_source(
          state.thumbnailManager, target.toplevel, target.thumbnailWidth, target.thumbnailHeight
      );
    } else {
      if (target.toplevel == nullptr || state.windowSourceManager == nullptr) {
        return;
      }
      target.source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(
          state.windowSourceManager, target.toplevel
      );
    }
    target.started = true;
    target.session = ext_image_copy_capture_manager_v1_create_session(state.copyManager, target.source, 0);
    ext_image_copy_capture_session_v1_add_listener(target.session, &kSessionListener, &target);
    if (target.wantCursor) {
      ext_image_copy_capture_manager_v1_create_pointer_cursor_session(state.copyManager, target.source, state.pointer);
    }
    if (target.dropSource) {
      ext_image_capture_source_v1_destroy(target.source);
      target.source = nullptr;
    }
    printTarget(target, "started");
  }

  void toplevelClosed(void*, ext_foreign_toplevel_handle_v1*) {}
  void toplevelDone(void*, ext_foreign_toplevel_handle_v1*) {}
  void toplevelTitle(void*, ext_foreign_toplevel_handle_v1*, const char*) {}
  void toplevelAppId(void*, ext_foreign_toplevel_handle_v1*, const char*) {}
  void toplevelIdentifier(void*, ext_foreign_toplevel_handle_v1* handle, const char* identifier) {
    if (state.primary.wantedWindow == identifier) {
      state.primary.toplevel = handle;
      state.primary.label = std::string("window:") + identifier;
    }
  }
  constexpr ext_foreign_toplevel_handle_v1_listener kToplevelListener = {
      .closed = toplevelClosed,
      .done = toplevelDone,
      .title = toplevelTitle,
      .app_id = toplevelAppId,
      .identifier = toplevelIdentifier,
  };
  void listToplevel(void*, ext_foreign_toplevel_list_v1*, ext_foreign_toplevel_handle_v1* handle) {
    ext_foreign_toplevel_handle_v1_add_listener(handle, &kToplevelListener, nullptr);
  }
  void listFinished(void*, ext_foreign_toplevel_list_v1*) {}
  constexpr ext_foreign_toplevel_list_v1_listener kToplevelListListener = {
      .toplevel = listToplevel,
      .finished = listFinished,
  };
  void registryGlobal(void*, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    const std::string_view iface(interface);
    if (iface == wl_shm_interface.name) {
      state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (iface == zwp_linux_dmabuf_v1_interface.name && version >= 3) {
      state.linuxDmabuf =
          static_cast<zwp_linux_dmabuf_v1*>(wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 3));
    } else if (iface == wl_seat_interface.name) {
      auto* seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
      wl_seat_add_listener(seat, &kSeatListener, nullptr);
    } else if (iface == wl_output_interface.name) {
      // v4 for the name event, so a two-output check can pick its own output.
      auto* output =
          static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 4U)));
      wl_output_add_listener(output, &kOutputListener, nullptr);
    } else if (iface == ext_output_image_capture_source_manager_v1_interface.name) {
      state.sourceManager = static_cast<ext_output_image_capture_source_manager_v1*>(
          wl_registry_bind(registry, name, &ext_output_image_capture_source_manager_v1_interface, 1)
      );
    } else if (iface == ext_image_copy_capture_manager_v1_interface.name) {
      state.copyManager = static_cast<ext_image_copy_capture_manager_v1*>(
          wl_registry_bind(registry, name, &ext_image_copy_capture_manager_v1_interface, 1)
      );
    } else if (iface == ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) {
      state.windowSourceManager = static_cast<ext_foreign_toplevel_image_capture_source_manager_v1*>(
          wl_registry_bind(registry, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1)
      );
    } else if (iface == andromeda_toplevel_thumbnail_manager_v1_interface.name) {
      state.thumbnailManager = static_cast<andromeda_toplevel_thumbnail_manager_v1*>(
          wl_registry_bind(registry, name, &andromeda_toplevel_thumbnail_manager_v1_interface, 1)
      );
    } else if (iface == ext_foreign_toplevel_list_v1_interface.name) {
      auto* list = static_cast<ext_foreign_toplevel_list_v1*>(
          wl_registry_bind(registry, name, &ext_foreign_toplevel_list_v1_interface, 1)
      );
      ext_foreign_toplevel_list_v1_add_listener(list, &kToplevelListListener, nullptr);
    }
  }
  void registryGlobalRemove(void*, wl_registry*, uint32_t) {}
  constexpr wl_registry_listener kRegistryListener = {.global = registryGlobal, .global_remove = registryGlobalRemove};

  bool readCommands(std::string& commands) {
    char buffer[1024];
    const ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (count <= 0) {
      return count < 0 && (errno == EINTR || errno == EAGAIN);
    }
    commands.append(buffer, static_cast<size_t>(count));
    size_t newline = 0;
    while ((newline = commands.find('\n')) != std::string::npos) {
      std::istringstream command(commands.substr(0, newline));
      commands.erase(0, newline + 1);
      std::string action;
      std::string label;
      command >> action >> label;
      if (action != "sync" || label.empty() || wl_display_roundtrip(state.display) < 0) {
        printLine("sync-failed");
        return false;
      }
      std::println("synced {} {} {}", label, state.primary.label, state.primary.frames);
      if (pixelWanted()) {
        std::println("synced {} {} {}", label, state.pixel.label, state.pixel.frames);
      }
      std::fflush(stdout);
    }
    return true;
  }
} // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--cursor") {
      state.primary.wantCursor = true;
    } else if (arg == "--dmabuf") {
      state.dmabuf = true;
    } else if (arg == "--output" && i + 1 < argc) {
      state.primary.wantedOutput = argv[++i];
    } else if (arg == "--pixel-output" && i + 1 < argc) {
      state.pixel.wantedOutput = argv[++i];
    } else if (arg == "--window" && i + 1 < argc) {
      state.primary.wantedWindow = argv[++i];
    } else if (arg == "--thumbnail" && i + 1 < argc
               && std::sscanf(argv[++i], "%ux%u", &state.primary.thumbnailWidth, &state.primary.thumbnailHeight) == 2) {
      state.primary.thumbnail = true;
    } else if (arg == "--drop-source") {
      state.primary.dropSource = true;
    } else if (arg == "--save" && i + 1 < argc) {
      state.primary.savePath = argv[++i];
    } else if (arg == "--record" && i + 1 < argc) {
      const std::string path = argv[++i];
      state.primary.record = std::fopen(path.c_str(), "wb");
      std::FILE* index = std::fopen((path + ".idx").c_str(), "w");
      if (state.primary.record == nullptr || index == nullptr) {
        printLine("capture-client: cannot write the record");
        return 2;
      }
      recorder.start(state.primary.record, index);
      struct sigaction action = {};
      action.sa_handler = [](int) { ended = 1; };
      sigaction(SIGTERM, &action, nullptr);
    } else {
      printLine(
          "usage: capture-client [--cursor] [--dmabuf] [--output NAME | --window ID [--thumbnail WxH]] "
          "[--drop-source] [--pixel-output NAME] [--save PATH] [--record PATH]"
      );
      return 2;
    }
  }
  if (state.primary.thumbnail && state.primary.wantedWindow.empty()) {
    printLine("capture-client: --thumbnail needs --window");
    return 2;
  }
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    printLine("connect-failed");
    return 1;
  }
  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, nullptr);
  for (int i = 0; i < 4 && !(state.primary.started && (!pixelWanted() || state.pixel.started)); ++i) {
    wl_display_roundtrip(state.display);
    startCapture(state.primary);
    if (pixelWanted()) {
      startCapture(state.pixel);
    }
  }
  if (!state.primary.started || (pixelWanted() && !state.pixel.started)) {
    if (state.primary.thumbnail && state.thumbnailManager == nullptr) {
      printLine("thumbnail-manager-missing");
    }
    printLine("start-failed");
    return 1;
  }
  const bool control = std::getenv("CAPTURE_CONTROL") != nullptr;
  std::string commands;
  while (ended == 0 && wl_display_dispatch_pending(state.display) >= 0) {
    if (wl_display_flush(state.display) < 0 && errno != EAGAIN) {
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
      break;
    }
    if (((sources[0].revents & POLLIN) != 0 && wl_display_dispatch(state.display) < 0)
        || (sources[0].revents & (POLLERR | POLLHUP)) != 0) {
      break;
    }
    if ((sources[1].revents & (POLLIN | POLLHUP)) != 0 && !readCommands(commands)) {
      break;
    }
  }
  recorder.finish();
  if (ended != 0) {
    return 0;
  }
  const wl_interface* interface = nullptr;
  if (wl_display_get_error(state.display) == EPROTO) {
    const uint32_t code = wl_display_get_protocol_error(state.display, &interface, nullptr);
    std::println("protocol-error {} {}", interface != nullptr ? interface->name : "unknown", code);
    std::fflush(stdout);
  }
  return 1;
}
