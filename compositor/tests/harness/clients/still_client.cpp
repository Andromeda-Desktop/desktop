// dsk_still_v1 client, driven by stdin: `still [pointer] [shm] [quiet]` asks for a still (several may run), `destroy`
// ends the newest, `overlay OUTPUT` names a layer surface in the newest still (AARRGGBB WIDTH HEIGHT after it make it
// visible, and `blur` after them asks for the blur of what lies behind it), `unoverlay` unmaps it, `bad-overlay` names
// a surface without a layer role, `animate OUTPUT` maps a bottom layer that changes with every frame callback, `frames`
// prints how many it drew. Each event prints a line; unless `quiet`, every buffer of a still is written to $STILL_DIR
// as a PNG before its `done` line.

#include <wayland-client.h>

#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include "desktop-unstable-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"

#include <cairo.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <linux/dma-buf.h>
#include <memory>
#include <poll.h>
#include <print>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <xf86drm.h>

namespace {

  struct Plane {
    int fd = -1;
    uint32_t offset = 0;
    uint32_t stride = 0;
    uint64_t modifier = 0;
  };

  struct Picture {
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = 0;
    std::vector<Plane> planes;
  };

  struct Still {
    int number = 0;
    dsk_still_v1* resource = nullptr;
    bool quiet = false;
    bool shared = false;
    double askedMs = 0;
    std::vector<Plane> planes;
    std::vector<Picture> pictures;
  };

  struct Output {
    wl_output* resource = nullptr;
    std::string name;
  };

  struct Layer {
    wl_surface* surface = nullptr;
    zwlr_layer_surface_v1* role = nullptr;
    ext_background_effect_surface_v1* blur = nullptr;
    wl_output* output = nullptr;
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t color = 0;
    bool configured = false;
    bool animated = false;
    uint32_t frames = 0;
    // Two buffers, so an animated layer never draws into the one on screen.
    wl_buffer* buffers[2]{};
    uint32_t* pixels[2]{};
  };

  struct State {
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    dsk_shell_v1* shell = nullptr;
    zwlr_layer_shell_v1* layerShell = nullptr;
    ext_background_effect_manager_v1* blurManager = nullptr;
    zwp_linux_dmabuf_v1* dmabuf = nullptr;
    dev_t device = 0;
    gbm_device* gbm = nullptr;
    std::vector<std::unique_ptr<Output>> outputs;
    std::vector<std::unique_ptr<Still>> stills;
    std::unique_ptr<Layer> overlay;
    std::unique_ptr<Layer> animation;
    int count = 0;
    bool quit = false;
  } state;

  double nowMs() {
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (static_cast<double>(time.tv_sec) * 1000.0) + (static_cast<double>(time.tv_nsec) / 1e6);
  }

  gbm_device* openGbm() {
    if (state.gbm != nullptr) {
      return state.gbm;
    }
    drmDevice* drm = nullptr;
    if (state.device == 0 || drmGetDeviceFromDevId(state.device, 0, &drm) != 0) {
      return nullptr;
    }
    const int fd = (drm->available_nodes & (1 << DRM_NODE_RENDER)) != 0
        ? open(drm->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC)
        : -1;
    drmFreeDevice(&drm);
    state.gbm = fd >= 0 ? gbm_create_device(fd) : nullptr;
    return state.gbm;
  }

  bool writePng(const Picture& picture, const void* pixels, uint32_t stride, const std::string& path) {
    const bool alpha = picture.format == DRM_FORMAT_ARGB8888 || picture.format == DRM_FORMAT_ABGR8888;
    const bool swapRedBlue = picture.format == DRM_FORMAT_ABGR8888 || picture.format == DRM_FORMAT_XBGR8888;
    if (!alpha && !swapRedBlue && picture.format != DRM_FORMAT_XRGB8888) {
      return false;
    }
    cairo_surface_t* surface = cairo_image_surface_create(
        alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, static_cast<int>(picture.width),
        static_cast<int>(picture.height)
    );
    cairo_surface_flush(surface);
    unsigned char* target = cairo_image_surface_get_data(surface);
    for (uint32_t y = 0; y < picture.height; ++y) {
      auto* row =
          reinterpret_cast<uint32_t*>(target + (static_cast<std::size_t>(y) * cairo_image_surface_get_stride(surface)));
      const auto* source =
          reinterpret_cast<const uint32_t*>(static_cast<const char*>(pixels) + (static_cast<std::size_t>(y) * stride));
      for (uint32_t x = 0; x < picture.width; ++x) {
        const uint32_t pixel = source[x];
        row[x] = swapRedBlue ? (pixel & 0xFF00FF00U) | ((pixel & 0xFFU) << 16) | ((pixel >> 16) & 0xFFU) : pixel;
      }
    }
    cairo_surface_mark_dirty(surface);
    const bool written = cairo_surface_write_to_png(surface, path.c_str()) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(surface);
    return written;
  }

  // A shared-memory buffer as the protocol promises it: one linear plane, sealed against writes and size changes.
  bool saveShared(const Picture& picture, const std::string& path) {
    if (picture.planes.size() != 1 || picture.planes.front().modifier != DRM_FORMAT_MOD_LINEAR) {
      return false;
    }
    const Plane& plane = picture.planes.front();
    constexpr int kSeals = F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW;
    const int seals = fcntl(plane.fd, F_GET_SEALS);
    const std::size_t size = plane.offset + (static_cast<std::size_t>(plane.stride) * picture.height);
    if (seals < 0 || (seals & kSeals) != kSeals || lseek(plane.fd, 0, SEEK_END) < static_cast<off_t>(size)) {
      return false;
    }
    void* mapping = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, plane.fd, 0);
    if (mapping == MAP_FAILED) {
      return false;
    }
    const bool written = writePng(picture, static_cast<const char*>(mapping) + plane.offset, plane.stride, path);
    munmap(mapping, size);
    return written;
  }

  // A linear dmabuf of the software renderer: memory any process can map.
  bool saveMapped(const Picture& picture, const std::string& path) {
    if (picture.planes.size() != 1 || picture.planes.front().modifier != DRM_FORMAT_MOD_LINEAR) {
      return false;
    }
    const Plane& plane = picture.planes.front();
    const std::size_t size = plane.offset + (static_cast<std::size_t>(plane.stride) * picture.height);
    void* mapping = mmap(nullptr, size, PROT_READ, MAP_SHARED, plane.fd, 0);
    if (mapping == MAP_FAILED) {
      std::println("error mapping {}: {}", picture.name, std::strerror(errno));
      return false;
    }
    // Refused by anything but a dmabuf.
    dma_buf_sync sync{.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
    if (ioctl(plane.fd, DMA_BUF_IOCTL_SYNC, &sync) != 0) {
      std::println("error reading {}: {}", picture.name, std::strerror(errno));
      munmap(mapping, size);
      return false;
    }
    const bool written = writePng(picture, static_cast<const char*>(mapping) + plane.offset, plane.stride, path);
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
    ioctl(plane.fd, DMA_BUF_IOCTL_SYNC, &sync);
    munmap(mapping, size);
    return written;
  }

  // Imports the buffer as a client of the compositor would, and writes what it holds.
  bool savePng(const Picture& picture, const std::string& path) {
    gbm_device* gbm = openGbm();
    if (gbm == nullptr) {
      return saveMapped(picture, path);
    }
    if (picture.planes.empty() || picture.planes.size() > 4) {
      return false;
    }
    gbm_import_fd_modifier_data data{};
    data.width = picture.width;
    data.height = picture.height;
    data.format = picture.format;
    data.num_fds = static_cast<uint32_t>(picture.planes.size());
    data.modifier = picture.planes.front().modifier;
    for (std::size_t i = 0; i < picture.planes.size(); ++i) {
      data.fds[i] = picture.planes[i].fd;
      data.strides[i] = static_cast<int>(picture.planes[i].stride);
      data.offsets[i] = static_cast<int>(picture.planes[i].offset);
    }
    gbm_bo* bo = gbm_bo_import(gbm, GBM_BO_IMPORT_FD_MODIFIER, &data, GBM_BO_USE_RENDERING);
    if (bo == nullptr) {
      return false;
    }
    uint32_t stride = 0;
    void* mapping = nullptr;
    void* pixels = gbm_bo_map(bo, 0, 0, picture.width, picture.height, GBM_BO_TRANSFER_READ, &stride, &mapping);
    if (pixels == nullptr) {
      gbm_bo_destroy(bo);
      return false;
    }
    const bool written = writePng(picture, pixels, stride, path);
    gbm_bo_unmap(bo, mapping);
    gbm_bo_destroy(bo);
    return written;
  }

  void closePlanes(Still& still) {
    for (const Picture& picture : still.pictures) {
      for (const Plane& plane : picture.planes) {
        close(plane.fd);
      }
    }
    still.pictures.clear();
    for (const Plane& plane : still.planes) {
      close(plane.fd);
    }
    still.planes.clear();
  }

  void take(Still& still, std::string name, uint32_t width, uint32_t height, uint32_t format) {
    still.pictures.push_back(
        {.name = std::move(name), .width = width, .height = height, .format = format, .planes = std::move(still.planes)}
    );
    still.planes.clear();
  }

  const dsk_still_v1_listener kStillListener = {
      .plane = [](void* data, dsk_still_v1*, int32_t fd, uint32_t, uint32_t offset, uint32_t stride, uint32_t high,
                  uint32_t low) {
        static_cast<Still*>(data)->planes.push_back(
            {.fd = fd, .offset = offset, .stride = stride, .modifier = (static_cast<uint64_t>(high) << 32) | low}
        );
      },
      .frame = [](void* data, dsk_still_v1*, const char* output, uint32_t width, uint32_t height, uint32_t format,
                  uint32_t scale, uint32_t transform, uint32_t primaries, uint32_t transfer, uint32_t sdrWhite,
                  uint32_t sdrTransfer) {
        auto& still = *static_cast<Still*>(data);
        std::println(
            "still {} frame {} {}x{} scale {} transform {} primaries {} transfer {} white {} sdr-transfer {}",
            still.number, output, width, height, scale, transform, primaries, transfer, sdrWhite, sdrTransfer
        );
        take(still, std::string("frame-") + output, width, height, format);
      },
      .window = [](void* data, dsk_still_v1*, const char* identifier, const char* title, const char* appId, int32_t x,
                   int32_t y, int32_t width, int32_t height, uint32_t radius, uint32_t stacking, uint32_t bufferWidth,
                   uint32_t bufferHeight, uint32_t format) {
        auto& still = *static_cast<Still*>(data);
        std::println(
            "still {} window {} box {} {} {} {} radius {} stacking {} buffer {}x{} id {} title {}", still.number, appId,
            x, y, width, height, radius, stacking, bufferWidth, bufferHeight, identifier, title
        );
        take(still, std::string("window-") + appId, bufferWidth, bufferHeight, format);
      },
      .pointer = [](void* data, dsk_still_v1*, int32_t x, int32_t y, int32_t hotspotX, int32_t hotspotY,
                    uint32_t width, uint32_t height, uint32_t format) {
        auto& still = *static_cast<Still*>(data);
        std::println("still {} pointer {} {} hotspot {} {} size {}x{}", still.number, x, y, hotspotX, hotspotY, width,
                     height);
        take(still, "pointer", width, height, format);
      },
      .done = [](void* data, dsk_still_v1*) {
        auto& still = *static_cast<Still*>(data);
        const double elapsed = nowMs() - still.askedMs;
        std::size_t bytes = 0;
        const char* directory = std::getenv("STILL_DIR");
        for (const Picture& picture : still.pictures) {
          for (const Plane& plane : picture.planes) {
            const off_t size = lseek(plane.fd, 0, SEEK_END);
            bytes += size > 0 ? static_cast<std::size_t>(size) : 0;
          }
          if (!still.quiet && directory != nullptr) {
            const std::string path = std::string(directory) + "/" + picture.name + ".png";
            const bool saved = still.shared ? saveShared(picture, path) : savePng(picture, path);
            std::println("still {} {} {}", still.number, saved ? "saved" : "save-failed", picture.name);
          }
        }
        std::println("still {} done ms {:.3f} bytes {}", still.number, elapsed, bytes);
        closePlanes(still);
      },
      .failed = [](void* data, dsk_still_v1*, uint32_t reason) {
        auto& still = *static_cast<Still*>(data);
        std::println("still {} failed {}", still.number, reason);
        closePlanes(still);
      },
  };

  const wl_callback_listener* frameListener();

  void paint(Layer& layer) {
    const uint32_t index = layer.frames % 2;
    const std::size_t count = static_cast<std::size_t>(layer.width) * layer.height;
    if (layer.buffers[index] == nullptr) {
      const std::size_t size = count * 4;
      const int fd = memfd_create("still-client", MFD_CLOEXEC);
      if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) != 0) {
        std::println("error shm {}", std::strerror(errno));
        state.quit = true;
        return;
      }
      layer.pixels[index] = static_cast<uint32_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
      wl_shm_pool* pool = wl_shm_create_pool(state.shm, fd, static_cast<int32_t>(size));
      layer.buffers[index] = wl_shm_pool_create_buffer(
          pool, 0, static_cast<int32_t>(layer.width), static_cast<int32_t>(layer.height),
          static_cast<int32_t>(layer.width * 4), WL_SHM_FORMAT_ARGB8888
      );
      wl_shm_pool_destroy(pool);
      close(fd);
    }
    // An animated layer is a colour that steps with every frame, under a bar that moves.
    const uint32_t color = layer.animated ? 0xFF000000U | ((layer.frames * 7U % 256U) << 16) | 0x4080U : layer.color;
    for (std::size_t i = 0; i < count; ++i) {
      const bool bar = layer.animated && (i % layer.width) / 40 == layer.frames % (layer.width / 40);
      layer.pixels[index][i] = bar ? 0xFFFFFFFFU : color;
    }
    wl_surface_attach(layer.surface, layer.buffers[index], 0, 0);
    wl_surface_damage_buffer(layer.surface, 0, 0, static_cast<int32_t>(layer.width), static_cast<int32_t>(layer.height));
    if (layer.animated) {
      wl_callback_add_listener(wl_surface_frame(layer.surface), frameListener(), &layer);
    }
    wl_surface_commit(layer.surface);
  }

  const wl_callback_listener kFrameListener = {
      .done = [](void* data, wl_callback* callback, uint32_t) {
        wl_callback_destroy(callback);
        auto& layer = *static_cast<Layer*>(data);
        if (++layer.frames == 3) {
          std::println("animating");
        }
        paint(layer);
      },
  };

  const wl_callback_listener* frameListener() { return &kFrameListener; }

  const zwlr_layer_surface_v1_listener kLayerListener = {
      .configure = [](void* data, zwlr_layer_surface_v1* role, uint32_t serial, uint32_t width, uint32_t height) {
        auto& layer = *static_cast<Layer*>(data);
        zwlr_layer_surface_v1_ack_configure(role, serial);
        if (layer.configured) {
          return;
        }
        layer.configured = true;
        layer.width = width;
        layer.height = height;
        paint(layer);
        if (!layer.animated) {
          wl_display_roundtrip(state.display);
          std::println("overlay-mapped {}", layer.name);
        }
      },
      .closed = [](void* data, zwlr_layer_surface_v1*) {
        std::println("layer-closed {}", static_cast<Layer*>(data)->name);
      },
  };

  std::unique_ptr<Layer> makeLayer(const std::string& output, uint32_t shellLayer, const char* name) {
    auto layer = std::make_unique<Layer>();
    for (const auto& candidate : state.outputs) {
      if (candidate->name == output) {
        layer->output = candidate->resource;
      }
    }
    if (layer->output == nullptr) {
      std::println("error no output {}", output);
      return nullptr;
    }
    layer->name = output;
    layer->surface = wl_compositor_create_surface(state.compositor);
    layer->role =
        zwlr_layer_shell_v1_get_layer_surface(state.layerShell, layer->surface, layer->output, shellLayer, name);
    zwlr_layer_surface_v1_add_listener(layer->role, &kLayerListener, layer.get());
    zwlr_layer_surface_v1_set_anchor(layer->role, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_exclusive_zone(layer->role, -1);
    return layer;
  }

  void dropLayer(std::unique_ptr<Layer>& layer) {
    if (layer != nullptr) {
      if (layer->blur != nullptr) {
        ext_background_effect_surface_v1_destroy(layer->blur);
      }
      zwlr_layer_surface_v1_destroy(layer->role);
      wl_surface_destroy(layer->surface);
      layer.reset();
    }
  }

  void command(const std::string& line) {
    std::istringstream words(line);
    std::string verb;
    words >> verb;
    if (verb == "still") {
      auto still = std::make_unique<Still>();
      still->number = ++state.count;
      uint32_t options = 0;
      for (std::string flag; words >> flag;) {
        if (flag == "pointer") {
          options |= DSK_SHELL_V1_STILL_OPTION_POINTER;
        }
        still->shared = still->shared || flag == "shm";
        still->quiet = still->quiet || flag == "quiet";
      }
      if (still->shared) {
        options |= DSK_SHELL_V1_STILL_OPTION_SHARED_MEMORY;
      }
      still->askedMs = nowMs();
      still->resource = dsk_shell_v1_capture_still(state.shell, options);
      dsk_still_v1_add_listener(still->resource, &kStillListener, still.get());
      state.stills.push_back(std::move(still));
    } else if (verb == "destroy" && !state.stills.empty()) {
      closePlanes(*state.stills.back());
      dsk_still_v1_destroy(state.stills.back()->resource);
      state.stills.pop_back();
      wl_display_roundtrip(state.display);
      std::println("released");
    } else if (verb == "overlay" && !state.stills.empty()) {
      std::string output;
      std::string color = "00000000";
      uint32_t width = 1;
      uint32_t height = 1;
      std::string effect;
      words >> output >> color >> width >> height >> effect;
      dropLayer(state.overlay);
      state.overlay = makeLayer(output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "andromeda-screenshot-region");
      if (state.overlay != nullptr) {
        state.overlay->color = static_cast<uint32_t>(std::stoul(color, nullptr, 16));
        zwlr_layer_surface_v1_set_size(state.overlay->role, width, height);
        dsk_still_v1_add_overlay(state.stills.back()->resource, state.overlay->surface);
        if (effect == "blur") {
          if (state.blurManager == nullptr) {
            std::println("error no background effect global");
            return;
          }
          state.overlay->blur =
              ext_background_effect_manager_v1_get_background_effect(state.blurManager, state.overlay->surface);
          wl_region* region = wl_compositor_create_region(state.compositor);
          wl_region_add(region, 0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height));
          ext_background_effect_surface_v1_set_blur_region(state.overlay->blur, region);
          wl_region_destroy(region);
        }
        wl_surface_commit(state.overlay->surface);
      }
    } else if (verb == "unoverlay") {
      dropLayer(state.overlay);
      wl_display_roundtrip(state.display);
      std::println("overlay-removed");
    } else if (verb == "bad-overlay" && !state.stills.empty()) {
      dsk_still_v1_add_overlay(state.stills.back()->resource, wl_compositor_create_surface(state.compositor));
    } else if (verb == "animate") {
      std::string output;
      words >> output;
      state.animation = makeLayer(output, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "still-animation");
      if (state.animation != nullptr) {
        state.animation->animated = true;
        zwlr_layer_surface_v1_set_size(state.animation->role, 400, 300);
        wl_surface_commit(state.animation->surface);
      }
    } else if (verb == "frames" && state.animation != nullptr) {
      std::println("frames {}", state.animation->frames);
    } else if (verb == "quit") {
      state.quit = true;
    } else {
      std::println("error command {}", line);
    }
  }

  const wl_output_listener kOutputListener = {
      .geometry = [](void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {},
      .mode = [](void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {},
      .done = [](void*, wl_output*) {},
      .scale = [](void*, wl_output*, int32_t) {},
      .name = [](void* data, wl_output*, const char* name) { static_cast<Output*>(data)->name = name; },
      .description = [](void*, wl_output*, const char*) {},
  };

  const zwp_linux_dmabuf_feedback_v1_listener kFeedbackListener = {
      .done = [](void*, zwp_linux_dmabuf_feedback_v1*) {},
      .format_table = [](void*, zwp_linux_dmabuf_feedback_v1*, int32_t fd, uint32_t) { close(fd); },
      .main_device = [](void*, zwp_linux_dmabuf_feedback_v1*, wl_array* device) {
        if (device->size == sizeof(dev_t)) {
          std::memcpy(&state.device, device->data, sizeof(dev_t));
        }
      },
      .tranche_done = [](void*, zwp_linux_dmabuf_feedback_v1*) {},
      .tranche_target_device = [](void*, zwp_linux_dmabuf_feedback_v1*, wl_array*) {},
      .tranche_formats = [](void*, zwp_linux_dmabuf_feedback_v1*, wl_array*) {},
      .tranche_flags = [](void*, zwp_linux_dmabuf_feedback_v1*, uint32_t) {},
  };

  const wl_registry_listener kRegistryListener = {
      .global = [](void*, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
        const std::string_view id(interface);
        if (id == wl_compositor_interface.name) {
          state.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 4));
        } else if (id == wl_shm_interface.name) {
          state.shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
        } else if (id == dsk_shell_v1_interface.name && version >= DSK_SHELL_V1_CAPTURE_STILL_SINCE_VERSION) {
          state.shell = static_cast<dsk_shell_v1*>(wl_registry_bind(registry, name, &dsk_shell_v1_interface, 18));
        } else if (id == zwlr_layer_shell_v1_interface.name) {
          state.layerShell = static_cast<zwlr_layer_shell_v1*>(
              wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 4)
          );
        } else if (id == ext_background_effect_manager_v1_interface.name) {
          state.blurManager = static_cast<ext_background_effect_manager_v1*>(
              wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1)
          );
        } else if (id == zwp_linux_dmabuf_v1_interface.name) {
          state.dmabuf =
              static_cast<zwp_linux_dmabuf_v1*>(wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 4));
        } else if (id == wl_output_interface.name) {
          Output& output = *state.outputs.emplace_back(std::make_unique<Output>());
          output.resource = static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, 4));
          wl_output_add_listener(output.resource, &kOutputListener, &output);
        }
      },
      .global_remove = [](void*, wl_registry*, uint32_t) {},
  };

} // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  state.display = wl_display_connect(nullptr);
  if (state.display == nullptr) {
    std::println("error connect");
    return 1;
  }
  wl_registry* registry = wl_display_get_registry(state.display);
  wl_registry_add_listener(registry, &kRegistryListener, nullptr);
  wl_display_roundtrip(state.display);
  if (state.compositor == nullptr || state.shm == nullptr || state.shell == nullptr || state.layerShell == nullptr) {
    std::println("error missing global");
    return 1;
  }
  // A session without a DRM device has no dmabufs to import: only `still shm` works there.
  zwp_linux_dmabuf_feedback_v1* feedback =
      state.dmabuf != nullptr ? zwp_linux_dmabuf_v1_get_default_feedback(state.dmabuf) : nullptr;
  if (feedback != nullptr) {
    zwp_linux_dmabuf_feedback_v1_add_listener(feedback, &kFeedbackListener, nullptr);
  }
  wl_display_roundtrip(state.display);
  std::println("ready");

  std::string input;
  while (!state.quit) {
    wl_display_dispatch_pending(state.display);
    wl_display_flush(state.display);
    pollfd fds[2]{{.fd = wl_display_get_fd(state.display), .events = POLLIN, .revents = 0},
                  {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0}};
    if (poll(fds, 2, -1) < 0 && errno != EINTR) {
      break;
    }
    if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0 && wl_display_dispatch(state.display) < 0) {
      const wl_interface* interface = nullptr;
      uint32_t id = 0;
      const uint32_t code = wl_display_get_protocol_error(state.display, &interface, &id);
      std::println("error protocol {} {}", interface != nullptr ? interface->name : "-", code);
      return 1;
    }
    if ((fds[1].revents & (POLLIN | POLLHUP)) != 0) {
      char chunk[256];
      const ssize_t length = read(STDIN_FILENO, chunk, sizeof(chunk));
      if (length <= 0) {
        break;
      }
      input.append(chunk, static_cast<std::size_t>(length));
      for (std::size_t end = input.find('\n'); end != std::string::npos; end = input.find('\n')) {
        command(input.substr(0, end));
        input.erase(0, end + 1);
      }
    }
  }
  wl_display_disconnect(state.display);
  return 0;
}
