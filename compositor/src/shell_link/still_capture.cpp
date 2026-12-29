#include "shell_link/still_capture.h"

#include "core/log.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "desktop-unstable-v1-protocol.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "output/screen_freeze.h"
#include "output/screens.h"
#include "policy/cursor_part.h"
#include "policy/policy_context.h"
#include "scene/scene_layers.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "util/listener.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <functional>
#include <map>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/types/wlr_capture_copy.h>
#include <wlr/util/transform.h>
}

namespace andromeda {
  namespace {
    constexpr Logger kLog("still-capture");
    constexpr int kOverlayTimeoutMs = 2000;
    // Title and app id together stay under the 4096 bytes of one Wayland message.
    constexpr std::size_t kMaxNameBytes = 1024;

    std::string clipped(const char* text) {
      const std::string_view value = text != nullptr ? text : "";
      std::size_t end = std::min(value.size(), kMaxNameBytes);
      while (end < value.size() && end > 0 && (static_cast<unsigned char>(value[end]) & 0xC0U) == 0x80U) {
        --end;
      }
      return std::string(value.substr(0, end));
    }

    bool exportable(wlr_buffer* buffer) {
      wlr_dmabuf_attributes attributes{};
      return buffer != nullptr && wlr_buffer_get_dmabuf(buffer, &attributes);
    }

    // A locked buffer the client can import; null on failure.
    LockedBuffer allocate(wlr_output* output, int width, int height, const wlr_drm_format* format) {
      wlr_buffer* buffer = wlr_allocator_create_buffer(output->allocator, width, height, format);
      if (buffer == nullptr) {
        return nullptr;
      }
      LockedBuffer locked(wlr_buffer_lock(buffer));
      wlr_buffer_drop(buffer);
      return exportable(locked.get()) ? std::move(locked) : nullptr;
    }

    // A memfd picture, written once and then sealed.
    struct SharedBuffer {
      wlr_buffer base{};
      int fd = -1;
      // Mapped until sealed.
      void* pixels = nullptr;
      std::size_t size = 0;
      uint32_t format = 0;
    };

    void sharedBufferDestroy(wlr_buffer* buffer) {
      SharedBuffer* self = wl_container_of(buffer, self, base);
      wlr_buffer_finish(buffer);
      if (self->pixels != nullptr) {
        munmap(self->pixels, self->size);
      }
      close(self->fd);
      delete self;
    }

    bool sharedBufferGetShm(wlr_buffer* buffer, wlr_shm_attributes* attributes) {
      SharedBuffer* self = wl_container_of(buffer, self, base);
      *attributes = {
          .fd = self->fd,
          .format = self->format,
          .width = buffer->width,
          .height = buffer->height,
          .stride = buffer->width * 4,
          .offset = 0,
      };
      return true;
    }

    bool
    sharedBufferBeginAccess(wlr_buffer* buffer, uint32_t /*flags*/, void** data, uint32_t* format, size_t* stride) {
      SharedBuffer* self = wl_container_of(buffer, self, base);
      *data = self->pixels;
      *format = self->format;
      *stride = static_cast<size_t>(buffer->width) * 4;
      return self->pixels != nullptr;
    }

    void sharedBufferEndAccess(wlr_buffer* /*buffer*/) {}

    const wlr_buffer_impl kSharedBufferImpl = {
        .destroy = sharedBufferDestroy,
        .get_dmabuf = nullptr,
        .get_shm = sharedBufferGetShm,
        .begin_data_ptr_access = sharedBufferBeginAccess,
        .end_data_ptr_access = sharedBufferEndAccess,
    };

    // A locked buffer of a 32-bit `format`; null on failure.
    LockedBuffer allocateShared(int width, int height, uint32_t format) {
      const std::size_t size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
      const int fd = memfd_create("andromeda-still", MFD_CLOEXEC | MFD_ALLOW_SEALING);
      if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) != 0) {
        kLog.error("memfd of {} bytes for a still failed", size);
        if (fd >= 0) {
          close(fd);
        }
        return nullptr;
      }
      void* pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      if (pixels == MAP_FAILED) {
        kLog.error("mapping {} bytes for a still failed", size);
        close(fd);
        return nullptr;
      }
      auto* shared = new SharedBuffer{.base = {}, .fd = fd, .pixels = pixels, .size = size, .format = format};
      wlr_buffer_init(&shared->base, &kSharedBufferImpl, width, height);
      LockedBuffer locked(wlr_buffer_lock(&shared->base));
      wlr_buffer_drop(&shared->base);
      return locked;
    }

    bool seal(wlr_buffer* buffer) {
      SharedBuffer* self = wl_container_of(buffer, self, base);
      // A write seal is refused while a writable mapping exists.
      munmap(std::exchange(self->pixels, nullptr), self->size);
      return fcntl(self->fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0;
    }

    // The planes of an exportable or shared `buffer`; returns its DRM format.
    uint32_t sendPlanes(wl_resource* resource, wlr_buffer* buffer) {
      wlr_dmabuf_attributes attributes{};
      // First: a software renderer's buffer is both, and a client imports the dmabuf. A shared one has no dmabuf.
      if (!wlr_buffer_get_dmabuf(buffer, &attributes)) {
        wlr_shm_attributes shm{};
        wlr_buffer_get_shm(buffer, &shm);
        // One linear plane: modifier 0.
        dsk_still_v1_send_plane(
            resource, shm.fd, 0, static_cast<uint32_t>(shm.offset), static_cast<uint32_t>(shm.stride), 0, 0
        );
        return shm.format;
      }
      for (int plane = 0; plane < attributes.n_planes; ++plane) {
        dsk_still_v1_send_plane(
            resource, attributes.fd[plane], static_cast<uint32_t>(plane), attributes.offset[plane],
            attributes.stride[plane], static_cast<uint32_t>(attributes.modifier >> 32),
            static_cast<uint32_t>(attributes.modifier & 0xFFFFFFFFU)
        );
      }
      return attributes.format;
    }
  } // namespace

  // One buffer of a still on its way into shared memory.
  struct StillCapture::ShmCopy {
    ShmCopy() = default;
    ~ShmCopy() { wlr_capture_copy_cancel(&copy); }
    ShmCopy(const ShmCopy&) = delete;
    ShmCopy& operator=(const ShmCopy&) = delete;

    StillCapture* owner = nullptr;
    // Takes `destination` once it is written.
    LockedBuffer* slot = nullptr;
    LockedBuffer source;
    LockedBuffer destination;
    capture_copy copy{};
  };

  struct StillCapture::Still {
    struct Screen {
      Output* output = nullptr;
      // The geometry the still was taken at; a change ends it.
      wlr_box box{};
      int width = 0;
      int height = 0;
      float scale = 1.0F;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
      // Set by the commit that showed this screen's frame; its buffers are dropped once sent.
      std::unique_ptr<StillTake> take;
      LockedBuffer shown;
    };
    struct Overlay {
      wlr_surface* surface = nullptr;
      Listener destroy;
      Listener map;
      Listener unmap;
    };

    [[nodiscard]] Screen* screen(const Output* output) {
      const auto found = std::ranges::find(screens, output, &Screen::output);
      return found != screens.end() ? &*found : nullptr;
    }

    wl_resource* resource = nullptr;
    uint64_t id = 0;
    bool pointer = false;
    bool sharedMemory = false;
    bool started = false;
    bool done = false;
    std::vector<std::unique_ptr<ShmCopy>> copies;
    std::size_t unread = 0;
    bool readFailed = false;
    std::vector<Screen> screens;
    // The one screen that takes each window, by the window's identifier.
    std::map<std::string, const Output*, std::less<>> windowScreens;
    std::vector<std::unique_ptr<Overlay>> overlays;
    wl_event_source* overlayTimer = nullptr;
  };

  StillCapture::StillCapture(const PolicyContext& context) : m_context(context) { m_context.ports.still = this; }

  StillCapture::~StillCapture() {
    if (std::unique_ptr<Still> still = std::move(m_still)) {
      release(*still);
    }
    for (wl_resource* resource : m_resources) {
      wl_resource_set_user_data(resource, nullptr);
    }
    m_context.ports.still = &noStill();
  }

  void StillCapture::create(wl_client* client, uint32_t id, bool pointer, bool sharedMemory) {
    static const struct dsk_still_v1_interface kImplementation = {
        .destroy = &StillCapture::handleDestroy,
        .add_overlay = &StillCapture::handleAddOverlay,
    };
    wl_resource* resource = wl_resource_create(client, &dsk_still_v1_interface, 1, id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &kImplementation, this, handleResourceDestroyed);
    m_resources.push_back(resource);

    if (m_context.model.session.locked()) {
      dsk_still_v1_send_failed(resource, DSK_STILL_V1_FAILURE_LOCKED);
      return;
    }
    if (sleeping(m_context.model.session.activity())) {
      dsk_still_v1_send_failed(resource, DSK_STILL_V1_FAILURE_SLEEPING);
      return;
    }
    if (m_still != nullptr) {
      dsk_still_v1_send_failed(resource, DSK_STILL_V1_FAILURE_BUSY);
      return;
    }
    static uint64_t serial = 0;
    m_still = std::make_unique<Still>();
    m_still->resource = resource;
    m_still->id = ++serial;
    m_still->pointer = pointer;
    m_still->sharedMemory = sharedMemory;
    start();
  }

  void StillCapture::start() {
    std::vector<Output*> outputs;
    for (const auto& output : m_context.model.screens.all()) {
      if (output->wlr()->enabled && output->desktopEnabled() && output->mirrorSource() == nullptr && !output->dpmsOff()) {
        outputs.push_back(output.get());
      }
    }
    // A theme switch holds its frame or fades it out: take every screen once all are done. A dark one never is.
    if (std::ranges::any_of(outputs, [](Output* output) { return output->freeze().phase() != FreezePhase::Idle; })) {
      return;
    }
    if (outputs.empty()) {
      fail(DSK_STILL_V1_FAILURE_CAPTURE);
      return;
    }
    m_still->started = true;
    for (Output* output : outputs) {
      wlr_output* wlr = output->wlr();
      m_still->screens.push_back({
          .output = output,
          .box = output->layoutBox(),
          .width = wlr->width,
          .height = wlr->height,
          .scale = wlr->scale,
          .transform = wlr->transform,
          .take = nullptr,
          .shown = nullptr,
      });
      (void)output->freeze().askStill();
    }
    liftOverlays();
  }

  void StillCapture::screenIdle() {
    if (m_still != nullptr && !m_still->started) {
      start();
    }
  }

  std::unique_ptr<StillTake> StillCapture::prepare(Output& output) {
    Still::Screen* screen = m_still != nullptr ? m_still->screen(&output) : nullptr;
    wlr_output* wlr = output.wlr();
    if (screen == nullptr || screen->take != nullptr || !stillCapturingPhase(output.freeze().phase())
        || wlr->swapchain == nullptr || wlr->allocator == nullptr) {
      return nullptr;
    }
    auto take = std::make_unique<StillTake>();
    take->still = m_still->id;
    take->frame = allocate(wlr, wlr->width, wlr->height, &wlr->swapchain->format);
    const bool hdr = output.hdrActive();
    take->primaries = wlr_color_manager_v1_primaries_from_wlr(
        hdr ? WLR_COLOR_NAMED_PRIMARIES_BT2020 : WLR_COLOR_NAMED_PRIMARIES_SRGB
    );
    take->transferFunction = wlr_color_manager_v1_transfer_function_from_wlr(
        hdr ? WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ : WLR_COLOR_TRANSFER_FUNCTION_SRGB
    );
    take->sdrWhite = hdr ? static_cast<uint32_t>(std::lround(output.sdrWhite())) : 0;
    take->sdrTransfer = hdr ? wlr_color_manager_v1_transfer_function_from_wlr(
                                  wlr_scene_output_get_sdr_transfer_function(output.sceneOutput())
                              )
                            : 0;
    take->hdr = hdr;
    if (const DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
        dsk != nullptr && dsk->anySecure()) {
      // Before the magnifier: the still holds the frame unzoomed.
      take->secure = output.secureFrameBoxes(*dsk, nullptr);
    }
    if (take->frame == nullptr || !collectWindows(output, *take) || !takePointer(output, *take)) {
      kLog.error("output '{}': failed to draw the buffers of a still", wlr->name);
      fail(DSK_STILL_V1_FAILURE_CAPTURE);
      return nullptr;
    }
    return take;
  }

  bool StillCapture::collectWindows(Output& output, StillTake& take) {
    struct Seen {
      View* view;
      // Its place in the scene, bottom first.
      uint32_t stacking;
      const Still::Screen* sharpest;
    };
    struct Walk {
      const std::vector<Still::Screen>& screens;
      uint32_t buffers = 0;
      std::vector<Seen> views;
    };
    Walk walk{.screens = m_still->screens, .views = {}};
    wlr_scene_node_for_each_buffer(
        &m_context.model.layers.scene()->tree.node,
        [](wlr_scene_buffer* buffer, int lx, int ly, void* data) {
          auto* walk = static_cast<Walk*>(data);
          ++walk->buffers;
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          View* view = sceneSurface != nullptr ? View::fromSurface(sceneSurface->surface) : nullptr;
          if (view == nullptr) {
            return;
          }
          const wlr_box box{.x = lx, .y = ly, .width = buffer->dst_width, .height = buffer->dst_height};
          const Still::Screen* sharpest = nullptr;
          for (const Still::Screen& screen : walk->screens) {
            wlr_box shared{};
            if (screen.take == nullptr && wlr_box_intersection(&shared, &box, &screen.box)
                && (sharpest == nullptr || screen.scale > sharpest->scale)) {
              sharpest = &screen;
            }
          }
          if (sharpest == nullptr) {
            return;
          }
          const auto seen = std::ranges::find(walk->views, view, &Seen::view);
          if (seen == walk->views.end()) {
            walk->views.push_back({.view = view, .stacking = walk->buffers, .sharpest = sharpest});
          } else if (sharpest->scale > seen->sharpest->scale) {
            seen->sharpest = sharpest;
          }
        },
        &walk
    );

    for (const auto& [view, stacking, sharpest] : walk.views) {
      const char* identifier = view->extForeignIdentifier();
      wlr_scene_tree* captureTree = view->captureTree();
      if (!view->mapped() || !view->shown() || view->captureBlocked() || captureTree == nullptr
          || identifier == nullptr) {
        continue;
      }
      // Decided once: the window may move between the frames of two screens.
      if (m_still->windowScreens.try_emplace(identifier, sharpest->output).first->second != &output) {
        continue;
      }
      wlr_box extents{};
      wlr_scene_tree* beneath = wlr_scene_tree_create(captureTree);
      if (beneath == nullptr) {
        return false;
      }
      // Under the surfaces, so that a popup that reaches over the title bar stays on top.
      wlr_scene_node_lower_to_bottom(&beneath->node);
      std::unique_ptr<ViewChromeAttachment> titleBar = view->makeStillTitleBar(beneath, output.wlr()->scale);
      LockedBuffer picture(andromedafx_scene_node_render(
          &captureTree->node, output.wlr()->scale, DRM_FORMAT_ARGB8888,
          wl_display_get_event_loop(m_context.model.device.display()), m_context.model.device.allocator(),
          m_context.model.device.renderer(), &extents
      ));
      titleBar.reset();
      wlr_scene_node_destroy(&beneath->node);
      if (!exportable(picture.get())) {
        return false;
      }
      int x = 0;
      int y = 0;
      wlr_scene_node_coords(&view->chromeParent()->node, &x, &y);
      take.windows.push_back({
          .identifier = identifier,
          .title = clipped(view->title()),
          .appId = clipped(view->appId()),
          .box = {.x = x + extents.x, .y = y + extents.y, .width = extents.width, .height = extents.height},
          .cornerRadius = static_cast<uint32_t>(std::max(0, view->contentCornerRadius())),
          .stacking = stacking,
          .picture = std::move(picture),
      });
    }
    return true;
  }

  bool StillCapture::takePointer(Output& output, StillTake& take) {
    const CursorPart* cursor = m_context.above.cursor.get();
    const wlr_box area = output.layoutBox();
    // At an edge its picture shows on two screens; it belongs to the one it points at.
    if (!m_still->pointer || cursor == nullptr
        || !wlr_box_contains_point(&area, cursor->wlr()->x, cursor->wlr()->y)
        || std::ranges::any_of(m_still->screens, [](const Still::Screen& screen) {
             return screen.take != nullptr && screen.take->pointer.has_value();
           })) {
      return true;
    }
    wlr_output_cursor* image = nullptr;
    wl_list_for_each(image, &output.wlr()->cursors, link) {
      if (!image->enabled || !image->visible || image->texture == nullptr) {
        continue;
      }
      wlr_render_texture_options options{};
      options.texture = image->texture;
      options.src_box = image->src_box;
      options.dst_box = {
          .x = 0, .y = 0, .width = static_cast<int>(image->width), .height = static_cast<int>(image->height)
      };
      options.transform = wlr_output_transform_invert(image->transform);
      options.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
      LockedBuffer picture = draw(output, DRM_FORMAT_ARGB8888, options);
      if (picture == nullptr) {
        return false;
      }
      take.pointer = StillPointer{
          .x = static_cast<int>(std::lround(cursor->wlr()->x)),
          .y = static_cast<int>(std::lround(cursor->wlr()->y)),
          .hotspotX = image->hotspot_x,
          .hotspotY = image->hotspot_y,
          .picture = std::move(picture),
      };
      return true;
    }
    return true;
  }

  LockedBuffer StillCapture::draw(Output& output, uint32_t format, const wlr_render_texture_options& options) {
    wlr_renderer* renderer = m_context.model.device.renderer();
    const wlr_drm_format_set* formats = fx_renderer_get_render_formats(renderer);
    const wlr_drm_format* drawable = formats != nullptr ? wlr_drm_format_set_get(formats, format) : nullptr;
    LockedBuffer target =
        drawable != nullptr ? allocate(output.wlr(), options.dst_box.width, options.dst_box.height, drawable) : nullptr;
    wlr_render_pass* pass =
        target != nullptr ? wlr_renderer_begin_buffer_pass(renderer, target.get(), nullptr) : nullptr;
    if (pass == nullptr) {
      return nullptr;
    }
    wlr_render_pass_add_texture(pass, &options);
    return wlr_render_pass_submit(pass) ? std::move(target) : nullptr;
  }

  void StillCapture::readBack() {
    struct Picture {
      Output* output;
      LockedBuffer* slot;
      uint32_t format;
    };
    std::vector<Picture> pictures;
    for (Still::Screen& screen : m_still->screens) {
      // The renderer reads 10 bits back in this channel order only.
      pictures.push_back(
          {screen.output, &screen.shown, screen.take->hdr ? DRM_FORMAT_XBGR2101010 : DRM_FORMAT_XRGB8888}
      );
      for (StillWindow& window : screen.take->windows) {
        pictures.push_back({screen.output, &window.picture, DRM_FORMAT_ARGB8888});
      }
      if (screen.take->pointer) {
        pictures.push_back({screen.output, &screen.take->pointer->picture, DRM_FORMAT_ARGB8888});
      }
    }
    for (const Picture& picture : pictures) {
      auto copy = std::make_unique<ShmCopy>();
      copy->owner = this;
      copy->slot = picture.slot;
      copy->source.reset(wlr_buffer_lock(picture.slot->get()));
      wlr_dmabuf_attributes attributes{};
      wlr_buffer_get_dmabuf(copy->source.get(), &attributes);
      // An 8-bit read of a 10-bit buffer is not one the renderer has to offer: draw it into 8 bits first.
      if (picture.format != DRM_FORMAT_XBGR2101010
          && attributes.format != DRM_FORMAT_XRGB8888
          && attributes.format != DRM_FORMAT_ARGB8888) {
        wlr_texture* texture = wlr_texture_from_buffer(m_context.model.device.renderer(), copy->source.get());
        wlr_render_texture_options options{};
        options.texture = texture;
        options.dst_box = {.x = 0, .y = 0, .width = copy->source->width, .height = copy->source->height};
        options.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
        copy->source = texture != nullptr ? draw(*picture.output, DRM_FORMAT_XRGB8888, options) : nullptr;
        if (texture != nullptr) {
          wlr_texture_destroy(texture);
        }
      }
      if (copy->source != nullptr) {
        copy->destination = allocateShared(copy->source->width, copy->source->height, picture.format);
      }
      if (copy->destination == nullptr) {
        fail(DSK_STILL_V1_FAILURE_CAPTURE);
        return;
      }
      m_still->copies.push_back(std::move(copy));
    }

    // Counted before the first starts: a copy may finish inside its start, and the last one ends the reading.
    Still& still = *m_still;
    const std::size_t count = still.copies.size();
    still.unread = count;
    for (std::size_t i = 0; i < count; ++i) {
      ShmCopy& copy = *still.copies[i];
      wlr_capture_copy_start(
          &copy.copy, m_context.model.device.renderer(), copy.source.get(), copy.destination.get(), nullptr, true,
          nullptr, &StillCapture::onCopied, &copy
      );
    }
  }

  void StillCapture::onCopied(void* data, bool ok) {
    ShmCopy& copy = *static_cast<ShmCopy*>(data);
    StillCapture& self = *copy.owner;
    Still& still = *self.m_still;
    if (ok && seal(copy.destination.get())) {
      *copy.slot = std::move(copy.destination);
    } else {
      still.readFailed = true;
    }
    if (--still.unread != 0) {
      return;
    }
    if (still.readFailed) {
      kLog.error("failed to read a still back into shared memory");
      self.fail(DSK_STILL_V1_FAILURE_CAPTURE);
    } else {
      self.deliver();
    }
  }

  void StillCapture::taken(Output& output, std::unique_ptr<StillTake> take) {
    Still::Screen* screen = m_still != nullptr ? m_still->screen(&output) : nullptr;
    // The still it was drawn for ended while the frame was on its way.
    if (screen == nullptr || screen->take != nullptr || take->still != m_still->id) {
      return;
    }
    LockedBuffer shown;
    if (take->secure.empty()) {
      shown.reset(wlr_buffer_lock(take->frame.get()));
    } else {
      wlr_output* wlr = output.wlr();
      shown = allocate(wlr, take->frame->width, take->frame->height, &wlr->swapchain->format);
      if (shown != nullptr && !output.paintRedacted(take->frame.get(), shown.get(), take->secure)) {
        shown.reset();
      }
    }
    if (shown == nullptr
        || !output.freeze().holdStill(
            {.shown = shown.get(), .live = take->frame.get(), .secure = take->secure, .hdr = take->hdr}
        )) {
      kLog.error("output '{}': failed to hold a still", output.wlr()->name);
      fail(DSK_STILL_V1_FAILURE_CAPTURE);
      return;
    }
    screen->shown = std::move(shown);
    screen->take = std::move(take);
    if (std::ranges::all_of(m_still->screens, [](const Still::Screen& other) { return other.take != nullptr; })) {
      if (m_still->sharedMemory) {
        readBack();
      } else {
        deliver();
      }
    }
  }

  void StillCapture::deliver() {
    wl_resource* resource = m_still->resource;
    std::vector<const StillWindow*> windows;
    for (const Still::Screen& screen : m_still->screens) {
      const StillTake& take = *screen.take;
      const uint32_t format = sendPlanes(resource, screen.shown.get());
      dsk_still_v1_send_frame(
          resource, screen.output->wlr()->name, static_cast<uint32_t>(screen.shown->width),
          static_cast<uint32_t>(screen.shown->height), format,
          static_cast<uint32_t>(std::lround(screen.scale * 120.0F)), screen.transform, take.primaries,
          take.transferFunction, take.sdrWhite, take.sdrTransfer
      );
      for (const StillWindow& window : take.windows) {
        windows.push_back(&window);
      }
    }
    std::ranges::stable_sort(windows, {}, &StillWindow::stacking);
    uint32_t stacking = 0;
    for (const StillWindow* window : windows) {
      const uint32_t format = sendPlanes(resource, window->picture.get());
      dsk_still_v1_send_window(
          resource, window->identifier.c_str(), window->title.c_str(), window->appId.c_str(), window->box.x,
          window->box.y, window->box.width, window->box.height, window->cornerRadius, stacking++,
          static_cast<uint32_t>(window->picture->width), static_cast<uint32_t>(window->picture->height), format
      );
    }
    for (const Still::Screen& screen : m_still->screens) {
      if (const std::optional<StillPointer>& pointer = screen.take->pointer) {
        const uint32_t format = sendPlanes(resource, pointer->picture.get());
        dsk_still_v1_send_pointer(
            resource, pointer->x, pointer->y, pointer->hotspotX, pointer->hotspotY,
            static_cast<uint32_t>(pointer->picture->width), static_cast<uint32_t>(pointer->picture->height), format
        );
      }
    }
    dsk_still_v1_send_done(resource);

    // The client has its own descriptors, and the held pictures are locked by their scene nodes.
    m_still->done = true;
    m_still->copies.clear();
    for (Still::Screen& screen : m_still->screens) {
      screen.take->frame.reset();
      screen.take->windows.clear();
      screen.take->pointer.reset();
      screen.shown.reset();
      screen.output->freeze().showOverlay();
    }
    armOverlayTimer();
  }

  void StillCapture::captureFailed(const Output& output) {
    if (m_still != nullptr && m_still->screen(&output) != nullptr) {
      kLog.warn("output '{}': no frame in time for a still", output.wlr()->name);
      fail(DSK_STILL_V1_FAILURE_CAPTURE);
    }
  }

  void StillCapture::sessionLocked() {
    if (m_still != nullptr) {
      fail(DSK_STILL_V1_FAILURE_LOCKED);
    }
  }

  void StillCapture::sessionSleeping() {
    if (m_still != nullptr) {
      fail(DSK_STILL_V1_FAILURE_SLEEPING);
    }
  }

  void StillCapture::outputRemoved(const Output& output) {
    if (m_still != nullptr && m_still->screen(&output) != nullptr) {
      fail(DSK_STILL_V1_FAILURE_SCREEN_REMOVED);
    }
  }

  void StillCapture::outputsChanged() {
    if (m_still == nullptr) {
      return;
    }
    // The screen whose fade it waits for may have gone dark.
    if (!m_still->started) {
      start();
      return;
    }
    for (const Still::Screen& screen : m_still->screens) {
      const Output& output = *screen.output;
      const wlr_output* wlr = output.wlr();
      if (!wlr->enabled || !output.desktopEnabled() || output.mirrorSource() != nullptr) {
        fail(DSK_STILL_V1_FAILURE_SCREEN_REMOVED);
        return;
      }
      const wlr_box box = output.layoutBox();
      if (!wlr_box_equal(&box, &screen.box) || wlr->width != screen.width || wlr->height != screen.height
          || wlr->scale != screen.scale || wlr->transform != screen.transform) {
        fail(DSK_STILL_V1_FAILURE_SCREEN_CHANGED);
        return;
      }
    }
  }

  void StillCapture::fail(uint32_t reason) {
    std::unique_ptr<Still> still = std::move(m_still);
    dsk_still_v1_send_failed(still->resource, reason);
    release(*still);
  }

  // The caller has taken `still` out of m_still: the outputs' idle callbacks must not restart it.
  void StillCapture::release(Still& still) {
    if (still.overlayTimer != nullptr) {
      wl_event_source_remove(std::exchange(still.overlayTimer, nullptr));
    }
    // Before the freezes drop their trees, which the lifted surfaces are in.
    for (const auto& overlay : still.overlays) {
      if (LayerSurface* layer = LayerSurface::fromSurface(overlay->surface)) {
        layer->lower();
      }
    }
    still.overlays.clear();
    still.copies.clear();
    for (const Still::Screen& screen : still.screens) {
      screen.output->freeze().releaseStill();
    }
  }

  void StillCapture::addOverlay(wl_resource* resource, wl_client* client, wl_resource* surfaceResource) {
    wlr_surface* surface = wlr_surface_from_resource(surfaceResource);
    const LayerSurface* layer = LayerSurface::fromSurface(surface);
    if (layer == nullptr || layer->layerSurface()->surface != surface
        || wl_resource_get_client(surfaceResource) != client) {
      wl_resource_post_error(
          resource, DSK_STILL_V1_ERROR_INVALID_OVERLAY, "add_overlay needs a layer surface of this client"
      );
      return;
    }
    if (m_still == nullptr || m_still->resource != resource
        || std::ranges::any_of(m_still->overlays, [surface](const auto& overlay) {
             return overlay->surface == surface;
           })) {
      return;
    }
    Still::Overlay& overlay = *m_still->overlays.emplace_back(std::make_unique<Still::Overlay>());
    overlay.surface = surface;
    overlay.destroy.connect(&surface->events.destroy, [this, surface](void*) {
      // Erasing the overlay destroys this closure: only copies on the stack are used after it.
      StillCapture* self = this;
      wlr_surface* gone = surface;
      std::erase_if(self->m_still->overlays, [gone](const auto& other) { return other->surface == gone; });
      self->armOverlayTimer();
    });
    overlay.map.connect(&surface->events.map, [this](void*) {
      liftOverlays();
      armOverlayTimer();
    });
    overlay.unmap.connect(&surface->events.unmap, [this](void*) { armOverlayTimer(); });
    liftOverlays();
    armOverlayTimer();
  }

  void StillCapture::liftOverlays() {
    for (const auto& overlay : m_still->overlays) {
      LayerSurface* layer = LayerSurface::fromSurface(overlay->surface);
      const Still::Screen* screen = layer != nullptr ? m_still->screen(layer->output()) : nullptr;
      if (screen != nullptr) {
        layer->lift(*screen->output, screen->output->freeze().overlayTree());
      }
    }
  }

  // A held still with no overlay on screen would be a frozen desktop, so it ends.
  void StillCapture::armOverlayTimer() {
    if (!m_still->done) {
      return;
    }
    const bool shown = std::ranges::any_of(m_still->overlays, [](const auto& overlay) { return overlay->surface->mapped; });
    if (m_still->overlayTimer == nullptr) {
      if (shown) {
        return;
      }
      m_still->overlayTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_context.model.device.display()), onOverlayTimer, this);
      wl_event_source_timer_update(m_still->overlayTimer, kOverlayTimeoutMs);
    } else if (shown) {
      wl_event_source_remove(std::exchange(m_still->overlayTimer, nullptr));
    }
  }

  int StillCapture::onOverlayTimer(void* data) {
    static_cast<StillCapture*>(data)->fail(DSK_STILL_V1_FAILURE_NO_OVERLAY);
    return 0;
  }

  void StillCapture::handleResourceDestroyed(wl_resource* resource) {
    auto* self = static_cast<StillCapture*>(wl_resource_get_user_data(resource));
    if (self == nullptr) {
      return;
    }
    std::erase(self->m_resources, resource);
    if (self->m_still != nullptr && self->m_still->resource == resource) {
      const std::unique_ptr<Still> still = std::move(self->m_still);
      self->release(*still);
    }
  }

  void StillCapture::handleDestroy(wl_client* /*client*/, wl_resource* resource) { wl_resource_destroy(resource); }

  void StillCapture::handleAddOverlay(wl_client* client, wl_resource* resource, wl_resource* surface) {
    if (auto* self = static_cast<StillCapture*>(wl_resource_get_user_data(resource))) {
      self->addOverlay(resource, client, surface);
    }
  }

} // namespace andromeda
