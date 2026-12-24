#include "server/still_capture.h"

#include "core/log.h"
#include "desktop-unstable-v1-protocol.h"
#include "input/cursor.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "output/screen_freeze.h"
#include "server/dsk_surface.h"
#include "server/server.h"
#include "util/listener.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <drm_fourcc.h>
#include <string_view>
#include <utility>

extern "C" {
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

    // The planes of an exportable `buffer`; returns its DRM format.
    uint32_t sendPlanes(wl_resource* resource, wlr_buffer* buffer) {
      wlr_dmabuf_attributes attributes{};
      wlr_buffer_get_dmabuf(buffer, &attributes);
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

  void WlrBufferUnlock::operator()(wlr_buffer* buffer) const { wlr_buffer_unlock(buffer); }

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
    bool started = false;
    bool done = false;
    std::vector<Screen> screens;
    std::vector<std::unique_ptr<Overlay>> overlays;
    wl_event_source* overlayTimer = nullptr;
  };

  StillCapture::StillCapture(Server& server) : m_server(server) {}

  StillCapture::~StillCapture() {
    if (std::unique_ptr<Still> still = std::move(m_still)) {
      release(*still);
    }
    for (wl_resource* resource : m_resources) {
      wl_resource_set_user_data(resource, nullptr);
    }
  }

  void StillCapture::create(wl_client* client, uint32_t id, bool pointer) {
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

    if (m_server.sessionLocked()) {
      dsk_still_v1_send_failed(resource, DSK_STILL_V1_FAILURE_LOCKED);
      return;
    }
    if (sleeping(m_server.activity())) {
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
    start();
  }

  void StillCapture::start() {
    std::vector<Output*> outputs;
    for (const auto& output : m_server.outputs()) {
      // A theme switch holds its frame or fades it out: take every screen once all are done.
      if (output->freeze().phase() != FreezePhase::Idle) {
        return;
      }
      if (output->wlr()->enabled && output->desktopEnabled() && output->mirrorSource() == nullptr && !output->dpmsOff()) {
        outputs.push_back(output.get());
      }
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
    take->hdr = hdr;
    if (const DskSurfaceManager* dsk = m_server.dskSurfaces(); dsk != nullptr && dsk->anySecure()) {
      // Before the magnifier: the still holds the frame unzoomed.
      take->secure = output.secureFrameBoxes(*dsk, std::nullopt);
    }
    if (take->frame == nullptr || !collectWindows(output, *take) || !takePointer(output, *take)) {
      kLog.error("output '{}': failed to draw the buffers of a still", wlr->name);
      fail(DSK_STILL_V1_FAILURE_CAPTURE);
      return nullptr;
    }
    return take;
  }

  bool StillCapture::collectWindows(Output& output, StillTake& take) {
    struct Walk {
      wlr_box area;
      uint32_t buffers = 0;
      // Bottom to top, each with its place in the scene.
      std::vector<std::pair<View*, uint32_t>> views;
    };
    Walk walk{.area = output.layoutBox(), .views = {}};
    wlr_scene_node_for_each_buffer(
        &m_server.scene()->tree.node,
        [](wlr_scene_buffer* buffer, int lx, int ly, void* data) {
          auto* walk = static_cast<Walk*>(data);
          ++walk->buffers;
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          View* view = sceneSurface != nullptr ? View::fromSurface(sceneSurface->surface) : nullptr;
          const wlr_box box{.x = lx, .y = ly, .width = buffer->dst_width, .height = buffer->dst_height};
          wlr_box shared{};
          if (view != nullptr && wlr_box_intersection(&shared, &box, &walk->area)
              && std::ranges::none_of(walk->views, [view](const auto& entry) { return entry.first == view; })) {
            walk->views.emplace_back(view, walk->buffers);
          }
        },
        &walk
    );

    for (const auto& [view, stacking] : walk.views) {
      const char* identifier = view->extForeignIdentifier();
      wlr_scene_tree* captureTree = view->captureTree();
      if (!view->mapped() || !view->shown() || view->captureBlocked() || captureTree == nullptr
          || identifier == nullptr) {
        continue;
      }
      const bool taken = std::ranges::any_of(m_still->screens, [identifier](const Still::Screen& screen) {
        return screen.take != nullptr && std::ranges::any_of(screen.take->windows, [identifier](const auto& window) {
          return window.identifier == identifier;
        });
      });
      if (taken) {
        continue;
      }
      wlr_box extents{};
      LockedBuffer picture(andromedafx_scene_node_render(
          &captureTree->node, output.wlr()->scale, DRM_FORMAT_ARGB8888, wl_display_get_event_loop(m_server.display()),
          m_server.allocator(), m_server.renderer(), &extents
      ));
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
          .cornerRadius = static_cast<uint32_t>(std::max(0, view->decorationCornerRadius())),
          .stacking = stacking,
          .picture = std::move(picture),
      });
    }
    return true;
  }

  bool StillCapture::takePointer(Output& output, StillTake& take) {
    const Cursor* cursor = m_server.cursor();
    if (!m_still->pointer || cursor == nullptr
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
      wlr_renderer* renderer = m_server.renderer();
      const wlr_drm_format_set* formats = fx_renderer_get_render_formats(renderer);
      const wlr_drm_format* format =
          formats != nullptr ? wlr_drm_format_set_get(formats, DRM_FORMAT_ARGB8888) : nullptr;
      const int width = static_cast<int>(image->width);
      const int height = static_cast<int>(image->height);
      LockedBuffer picture = format != nullptr ? allocate(output.wlr(), width, height, format) : nullptr;
      wlr_render_pass* pass =
          picture != nullptr ? wlr_renderer_begin_buffer_pass(renderer, picture.get(), nullptr) : nullptr;
      if (pass == nullptr) {
        return false;
      }
      wlr_render_texture_options options{};
      options.texture = image->texture;
      options.src_box = image->src_box;
      options.dst_box = {.x = 0, .y = 0, .width = width, .height = height};
      options.transform = wlr_output_transform_invert(image->transform);
      options.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
      wlr_render_pass_add_texture(pass, &options);
      if (!wlr_render_pass_submit(pass)) {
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
      deliver();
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
          take.transferFunction, take.sdrWhite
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
      kLog.warn("output '{}': no frame within 200 ms of a still", output.wlr()->name);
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
        layer->lift(screen->output->freeze().overlayTree());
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
          wl_event_loop_add_timer(wl_display_get_event_loop(m_server.display()), onOverlayTimer, this);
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
