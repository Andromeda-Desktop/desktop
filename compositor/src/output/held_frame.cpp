#include "output/held_frame.h"

#include "core/animation.h"
#include "core/log.h"
#include "design_tokens.h"
#include "output/held_planes.h"
#include "settings/animation_settings.h"
#include "wlr.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

extern "C" {
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/dmabuf.h>
}

namespace andromeda {
  namespace {

    constexpr Logger kLog("held-frame");

    struct HeldBuffer {
      wlr_buffer base;
      wlr_dmabuf_attributes dmabuf;
    };

    HeldBuffer* fromBuffer(wlr_buffer* buffer) {
      return reinterpret_cast<HeldBuffer*>(reinterpret_cast<char*>(buffer) - offsetof(HeldBuffer, base));
    }

    bool heldGetDmabuf(wlr_buffer* buffer, wlr_dmabuf_attributes* dmabuf) {
      *dmabuf = fromBuffer(buffer)->dmabuf;
      return true;
    }

    void heldDestroy(wlr_buffer* buffer) {
      HeldBuffer* held = fromBuffer(buffer);
      wlr_buffer_finish(buffer);
      wlr_dmabuf_attributes_finish(&held->dmabuf);
      delete held;
    }

    const wlr_buffer_impl kHeldBufferImpl = {
        .destroy = heldDestroy,
        .get_dmabuf = heldGetDmabuf,
        .get_shm = nullptr,
        .begin_data_ptr_access = nullptr,
        .end_data_ptr_access = nullptr,
    };

    struct BufferDrop {
      void operator()(wlr_buffer* buffer) const noexcept { wlr_buffer_drop(buffer); }
    };
    using OwnedBuffer = std::unique_ptr<wlr_buffer, BufferDrop>;

    // The layers, lowest first, drawn into one buffer of this size. Separate scene nodes would not do: in the cross
    // each would fade by itself, and what it covers would show through.
    OwnedBuffer flatten(wlr_output* output, std::span<const HeldLayer> layers, int width, int height) {
      const wlr_drm_format_set* formats = fx_renderer_get_render_formats(output->renderer);
      const wlr_drm_format* format =
          formats != nullptr ? wlr_drm_format_set_get(formats, DRM_FORMAT_XRGB8888) : nullptr;
      if (output->allocator == nullptr || format == nullptr) {
        return nullptr;
      }
      OwnedBuffer picture(wlr_allocator_create_buffer(output->allocator, width, height, format));
      // The pass comes first: it takes the GL context back from the render thread, which the imports below need.
      wlr_render_pass* pass =
          picture != nullptr ? wlr_renderer_begin_buffer_pass(output->renderer, picture.get(), nullptr) : nullptr;
      if (pass == nullptr) {
        return nullptr;
      }
      // What the display shows where no plane is.
      wlr_render_rect_options black{};
      black.box = {.x = 0, .y = 0, .width = width, .height = height};
      black.color = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F};
      black.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
      wlr_render_pass_add_rect(pass, &black);
      std::vector<wlr_texture*> textures;
      bool ok = true;
      for (const HeldLayer& layer : layers) {
        wlr_texture* texture = wlr_texture_from_buffer(output->renderer, layer.buffer);
        if (texture == nullptr) {
          ok = false;
          break;
        }
        textures.push_back(texture);
        wlr_render_texture_options image{};
        image.texture = texture;
        image.src_box = layer.src;
        image.dst_box = layer.box;
        wlr_render_pass_add_texture(pass, &image);
      }
      // Also after a failure: submitting is what frees the pass.
      ok = wlr_render_pass_submit(pass) && ok;
      for (wlr_texture* texture : textures) {
        wlr_texture_destroy(texture);
      }
      return ok ? std::move(picture) : nullptr;
    }

#if ANDROMEDA_HAS_NATIVE_DRM_POLICY
    struct ScanoutPlane {
      uint32_t plane = 0;
      uint32_t fb = 0;
      uint64_t zpos = 0;
      bool cursor = false;
      wlr_box box{};
      wlr_fbox src{};
      uint32_t fbProperty = 0;
      uint32_t crtcProperty = 0;
    };

    // The DRM fd of a DRM output and the id of the CRTC that drives its connector; crtc 0 when there is none.
    std::pair<int, uint32_t> outputCrtc(wlr_output* output, drmModeModeInfo* mode) {
      if (!wlr_output_is_drm(output)) {
        return {-1, 0};
      }
      const int fd = wlr_backend_get_drm_fd(output->backend);
      if (fd < 0) {
        return {-1, 0};
      }
      drmModeConnector* connector = drmModeGetConnectorCurrent(fd, wlr_drm_connector_get_id(output));
      if (connector == nullptr) {
        return {fd, 0};
      }
      drmModeEncoder* encoder = connector->encoder_id != 0 ? drmModeGetEncoder(fd, connector->encoder_id) : nullptr;
      drmModeFreeConnector(connector);
      if (encoder == nullptr) {
        return {fd, 0};
      }
      drmModeCrtc* crtc = encoder->crtc_id != 0 ? drmModeGetCrtc(fd, encoder->crtc_id) : nullptr;
      drmModeFreeEncoder(encoder);
      if (crtc == nullptr || crtc->mode_valid == 0) {
        drmModeFreeCrtc(crtc);
        return {fd, 0};
      }
      *mode = crtc->mode;
      const uint32_t id = crtc->crtc_id;
      drmModeFreeCrtc(crtc);
      return {fd, id};
    }

    // Every plane that scans out a framebuffer on `crtcId`, with its stacking order and its place.
    std::vector<ScanoutPlane> scanoutPlanes(int fd, uint32_t crtcId) {
      std::vector<ScanoutPlane> planes;
      drmModePlaneRes* resources = drmModeGetPlaneResources(fd);
      if (resources == nullptr) {
        return planes;
      }
      for (uint32_t i = 0; i < resources->count_planes; ++i) {
        drmModePlane* plane = drmModeGetPlane(fd, resources->planes[i]);
        if (plane == nullptr) {
          continue;
        }
        if (plane->crtc_id == crtcId && plane->fb_id != 0) {
          ScanoutPlane entry{.plane = plane->plane_id, .fb = plane->fb_id};
          // 16.16 fixed point, as the kernel has SRC_X, SRC_Y, SRC_W and SRC_H.
          const auto fixed = [](uint64_t value) { return static_cast<double>(value) / 65536.0; };
          if (drmModeObjectProperties* props = drmModeObjectGetProperties(fd, plane->plane_id, DRM_MODE_OBJECT_PLANE)) {
            for (uint32_t p = 0; p < props->count_props; ++p) {
              drmModePropertyRes* property = drmModeGetProperty(fd, props->props[p]);
              if (property == nullptr) {
                continue;
              }
              const std::string_view name = property->name;
              const uint64_t value = props->prop_values[p];
              if (name == "zpos") {
                entry.zpos = value;
              } else if (name == "type") {
                entry.cursor = value == DRM_PLANE_TYPE_CURSOR;
              } else if (name == "CRTC_X") {
                // CRTC_X and CRTC_Y are signed.
                entry.box.x = static_cast<int>(static_cast<int64_t>(value));
              } else if (name == "CRTC_Y") {
                entry.box.y = static_cast<int>(static_cast<int64_t>(value));
              } else if (name == "CRTC_W") {
                entry.box.width = static_cast<int>(value);
              } else if (name == "CRTC_H") {
                entry.box.height = static_cast<int>(value);
              } else if (name == "SRC_X") {
                entry.src.x = fixed(value);
              } else if (name == "SRC_Y") {
                entry.src.y = fixed(value);
              } else if (name == "SRC_W") {
                entry.src.width = fixed(value);
              } else if (name == "SRC_H") {
                entry.src.height = fixed(value);
              } else if (name == "FB_ID") {
                entry.fbProperty = property->prop_id;
              } else if (name == "CRTC_ID") {
                entry.crtcProperty = property->prop_id;
              }
              drmModeFreeProperty(property);
            }
            drmModeFreeObjectProperties(props);
          }
          planes.push_back(entry);
        }
        drmModeFreePlane(plane);
      }
      drmModeFreePlaneResources(resources);
      return planes;
    }

    // GETFB2 makes new GEM handles: they are closed with it. Dmabufs exported from them keep the buffer alive.
    struct FramebufferClose {
      int fd = -1;
      void operator()(drmModeFB2* fb) const noexcept {
        for (int i = 0; i < 4; ++i) {
          // Planes of one buffer share a handle.
          if (fb->handles[i] != 0 && std::find(fb->handles, fb->handles + i, fb->handles[i]) == fb->handles + i) {
            drmCloseBufferHandle(fd, fb->handles[i]);
          }
        }
        drmModeFreeFB2(fb);
      }
    };
    using Framebuffer = std::unique_ptr<drmModeFB2, FramebufferClose>;

    Framebuffer framebuffer(int fd, uint32_t fbId) {
      return Framebuffer(drmModeGetFB2(fd, fbId), FramebufferClose{.fd = fd});
    }

    // The buffer behind an fb id, as the inode of its dmabuf export: fb ids are reused, buffers are not. The dmabuf fd
    // stays open in `keep` so the buffer (and its inode) cannot be freed and reused while it is compared.
    ino_t bufferInode(int fd, uint32_t fbId, std::shared_ptr<void>* keep) {
      const Framebuffer fb = framebuffer(fd, fbId);
      if (fb == nullptr || fb->handles[0] == 0) {
        return 0;
      }
      int dmabuf = -1;
      const bool exported = drmPrimeHandleToFD(fd, fb->handles[0], DRM_CLOEXEC, &dmabuf) == 0;
      struct stat info{};
      if (!exported || fstat(dmabuf, &info) != 0) {
        if (dmabuf >= 0) {
          close(dmabuf);
        }
        return 0;
      }
      if (keep != nullptr) {
        *keep = std::shared_ptr<void>(nullptr, [dmabuf](void*) { close(dmabuf); });
      } else {
        close(dmabuf);
      }
      return info.st_ino;
    }

    // Whether the display reads no alpha from this format. An unknown one counts as having it: then what lies below is
    // drawn too, which changes nothing under an opaque plane.
    bool opaqueFormat(uint32_t format) {
      switch (format) {
      case DRM_FORMAT_XRGB8888:
      case DRM_FORMAT_XBGR8888:
      case DRM_FORMAT_XRGB2101010:
      case DRM_FORMAT_XBGR2101010:
      case DRM_FORMAT_XRGB16161616F:
      case DRM_FORMAT_XBGR16161616F:
      case DRM_FORMAT_RGB565:
      case DRM_FORMAT_NV12:
      case DRM_FORMAT_P010:
        return true;
      default:
        return false;
      }
    }

    // A framebuffer as dmabuf fds.
    OwnedBuffer exportFramebuffer(int fd, uint32_t fbId) {
      const Framebuffer fb = framebuffer(fd, fbId);
      if (fb == nullptr || fb->handles[0] == 0) {
        return nullptr;
      }
      auto* held = new HeldBuffer{};
      held->dmabuf.width = static_cast<int32_t>(fb->width);
      held->dmabuf.height = static_cast<int32_t>(fb->height);
      held->dmabuf.format = fb->pixel_format;
      held->dmabuf.modifier = (fb->flags & DRM_MODE_FB_MODIFIERS) != 0 ? fb->modifier : DRM_FORMAT_MOD_INVALID;
      for (int i = 0; i < 4 && fb->handles[i] != 0; ++i) {
        int planeFd = -1;
        if (drmPrimeHandleToFD(fd, fb->handles[i], DRM_CLOEXEC, &planeFd) != 0) {
          wlr_dmabuf_attributes_finish(&held->dmabuf);
          delete held;
          return nullptr;
        }
        held->dmabuf.fd[i] = planeFd;
        held->dmabuf.offset[i] = fb->offsets[i];
        held->dmabuf.stride[i] = fb->pitches[i];
        held->dmabuf.n_planes = i + 1;
      }
      wlr_buffer_init(&held->base, &kHeldBufferImpl, held->dmabuf.width, held->dmabuf.height);
      return OwnedBuffer(&held->base);
    }

    // The picture on this output's CRTC: the framebuffer of its one plane, or a drawing of several. `pointer` takes the
    // pointer's plane of the same moment.
    OwnedBuffer exportCrtcFrame(wlr_output* output, std::optional<LoginPointer>& pointer) {
      drmModeModeInfo mode{};
      const auto [fd, crtcId] = outputCrtc(output, &mode);
      if (crtcId == 0) {
        return nullptr;
      }
      std::vector<HeldPlane> planes;
      for (const ScanoutPlane& plane : scanoutPlanes(fd, crtcId)) {
        if (plane.cursor) {
          pointer = {.plane = plane.box, .modeWidth = mode.hdisplay, .modeHeight = mode.vdisplay};
        }
        const Framebuffer fb = framebuffer(fd, plane.fb);
        planes.push_back({
            .fb = plane.fb,
            .zpos = plane.zpos,
            .box = plane.box,
            .src = plane.src,
            .opaque = fb != nullptr && opaqueFormat(fb->pixel_format),
            .cursor = plane.cursor,
        });
      }
      planes = heldPicture(std::move(planes), mode.hdisplay, mode.vdisplay);
      std::vector<OwnedBuffer> buffers;
      std::vector<HeldLayer> layers;
      for (const HeldPlane& plane : planes) {
        OwnedBuffer buffer = exportFramebuffer(fd, plane.fb);
        if (buffer == nullptr) {
          kLog.warn("output '{}': could not read a plane of the previous frame", output->name);
          return nullptr;
        }
        layers.push_back({.buffer = buffer.get(), .src = plane.src, .box = plane.box});
        buffers.push_back(std::move(buffer));
      }
      if (buffers.size() == 1) {
        return std::move(buffers.front());
      }
      if (buffers.empty()) {
        return nullptr;
      }
      OwnedBuffer picture = flatten(output, layers, mode.hdisplay, mode.vdisplay);
      if (picture == nullptr) {
        kLog.warn("output '{}': could not join {} planes of the previous frame", output->name, layers.size());
      } else {
        kLog.info("output '{}': the previous frame was on {} planes", output->name, layers.size());
      }
      return picture;
    }
#else
    OwnedBuffer exportCrtcFrame(wlr_output*, std::optional<LoginPointer>&) { return nullptr; }
#endif

  } // namespace

#if ANDROMEDA_HAS_NATIVE_DRM_POLICY
  std::vector<ForeignPlane> foreignPlanes(wlr_output* output) {
    drmModeModeInfo mode{};
    const auto [fd, crtcId] = outputCrtc(output, &mode);
    std::vector<ForeignPlane> planes;
    if (crtcId == 0) {
      return planes;
    }
    for (const ScanoutPlane& plane : scanoutPlanes(fd, crtcId)) {
      ForeignPlane entry{.plane = plane.plane, .crtc = crtcId, .fb = plane.fb, .buffer = 0, .keep = nullptr};
      entry.buffer = bufferInode(fd, plane.fb, &entry.keep);
      if (entry.buffer != 0) {
        planes.push_back(std::move(entry));
      }
    }
    return planes;
  }

  int disableForeignPlanes(wlr_output* output, const std::vector<ForeignPlane>& before) {
    drmModeModeInfo mode{};
    const auto [fd, crtcId] = outputCrtc(output, &mode);
    if (crtcId == 0 || before.empty() || before.front().crtc != crtcId) {
      return 0;
    }
    drmModeAtomicReq* request = drmModeAtomicAlloc();
    if (request == nullptr) {
      return 0;
    }
    int count = 0;
    for (const ScanoutPlane& plane : scanoutPlanes(fd, crtcId)) {
      const bool stale = std::ranges::any_of(before, [&](const ForeignPlane& old) {
        return old.plane == plane.plane && old.fb == plane.fb && bufferInode(fd, plane.fb, nullptr) == old.buffer;
      });
      if (stale && plane.fbProperty != 0 && plane.crtcProperty != 0) {
        drmModeAtomicAddProperty(request, plane.plane, plane.fbProperty, 0);
        drmModeAtomicAddProperty(request, plane.plane, plane.crtcProperty, 0);
        ++count;
      }
    }
    // Blocking: it runs in the present handler, after the page flip completed, so no flip is pending; the output misses
    // one frame once. Without atomic modesetting (WLR_DRM_NO_ATOMIC) the commit fails with EINVAL.
    if (count > 0 && drmModeAtomicCommit(fd, request, 0, nullptr) != 0) {
      if (errno != EOPNOTSUPP) {
        kLog.warn("output '{}': could not turn off {} planes left by the previous master: {}", output->name, count,
                  std::strerror(errno));
      }
      count = 0;
    }
    drmModeAtomicFree(request);
    return count;
  }
#else
  std::vector<ForeignPlane> foreignPlanes(wlr_output*) { return {}; }
  int disableForeignPlanes(wlr_output*, const std::vector<ForeignPlane>&) { return 0; }
#endif

  double crossStep(std::optional<double>& last, double nowMsec) {
    const double step = last ? AnimatedValue::clockStep(nowMsec - *last) : AnimatedValue::firstStep();
    last = nowMsec;
    return step / 1000.0;
  }

  std::unique_ptr<HeldFrame>
  HeldFrame::capture(wlr_output* output, wlr_scene_tree* parent, std::optional<LoginPointer>& pointer) {
    const OwnedBuffer buffer = exportCrtcFrame(output, pointer);
    std::unique_ptr<HeldFrame> frame = buffer != nullptr ? hold(buffer.get(), parent) : nullptr;
    if (frame != nullptr) {
      kLog.info("output '{}': holding the previous frame ({}x{})", output->name, buffer->width, buffer->height);
    }
    return frame;
  }

  std::unique_ptr<HeldFrame>
  HeldFrame::join(wlr_output* output, std::span<const HeldLayer> layers, int width, int height, wlr_scene_tree* parent) {
    const OwnedBuffer buffer = flatten(output, layers, width, height);
    return buffer != nullptr ? hold(buffer.get(), parent) : nullptr;
  }

  std::unique_ptr<HeldFrame> HeldFrame::hold(wlr_buffer* buffer, wlr_scene_tree* parent) {
    // The scene node holds its own reference; the frame dies with the node.
    wlr_scene_buffer* node = wlr_scene_buffer_create(parent, buffer);
    return node != nullptr ? std::unique_ptr<HeldFrame>(new HeldFrame(node, buffer->width, buffer->height)) : nullptr;
  }

  std::unique_ptr<HeldFrame>
  HeldFrame::copy(wlr_output* output, wlr_renderer* renderer, wlr_buffer* frame, wlr_scene_tree* parent) {
    if (output->allocator == nullptr || output->swapchain == nullptr) {
      return nullptr;
    }
    wlr_buffer* copy = wlr_allocator_create_buffer(output->allocator, frame->width, frame->height, &output->swapchain->format);
    if (copy == nullptr) {
      return nullptr;
    }
    wlr_texture* texture = wlr_texture_from_buffer(renderer, frame);
    wlr_render_pass* pass = texture != nullptr ? wlr_renderer_begin_buffer_pass(renderer, copy, nullptr) : nullptr;
    bool ok = pass != nullptr;
    if (ok) {
      wlr_render_texture_options image{};
      image.texture = texture;
      image.dst_box = {.x = 0, .y = 0, .width = frame->width, .height = frame->height};
      image.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
      wlr_render_pass_add_texture(pass, &image);
      ok = wlr_render_pass_submit(pass);
    }
    if (texture != nullptr) {
      wlr_texture_destroy(texture);
    }
    wlr_scene_buffer* node = ok ? wlr_scene_buffer_create(parent, copy) : nullptr;
    wlr_buffer_drop(copy);
    if (node == nullptr) {
      return nullptr;
    }
    wlr_scene_buffer_set_transform(node, output->transform);
    return std::unique_ptr<HeldFrame>(new HeldFrame(node, frame->width, frame->height));
  }

  bool HeldFrame::loginHandoff() {
    const char* value = std::getenv("ANDROMEDA_LOGIN_HANDOFF");
    if (value == nullptr) {
      return false;
    }
    char* end = nullptr;
    const long long stamp = std::strtoll(value, &end, 10);
    const long long now = static_cast<long long>(std::time(nullptr));
    return end != value && *end == '\0' && stamp <= now && now - stamp <= 15;
  }

  HeldFrame::HeldFrame(wlr_scene_buffer* node, int bufferWidth, int bufferHeight)
      : m_node(node), m_bufferWidth(bufferWidth), m_bufferHeight(bufferHeight) {
    // A picture of the screen: pointer hit tests pass through it to the surfaces below.
    m_node->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
  }

  HeldFrame::~HeldFrame() { wlr_scene_node_destroy(&m_node->node); }

  void HeldFrame::setBox(int x, int y, int width, int height) {
    m_x = x;
    m_y = y;
    m_width = width;
    m_height = height;
    apply();
  }

  void HeldFrame::release(bool reducedMotion) {
    if (m_released) {
      return;
    }
    m_released = true;
    m_progress = desk::motion::Spring(0.0, 1.0, motionSpring(reducedMotion ? Tokens::springFadeOut : Tokens::springClose));
    m_progress.setThreshold(1.0 / 256.0);
  }

  bool HeldFrame::step(double seconds) {
    if (!m_released) {
      return true;
    }
    m_progress.step(seconds);
    apply();
    return !m_progress.settled();
  }

  void HeldFrame::apply() {
    if (m_width <= 0 || m_height <= 0) {
      return;
    }
    // The cross is opacity only: any scale reads as the frame shifting.
    const double t = m_released ? std::clamp(m_progress.value(), 0.0, 1.0) : 0.0;
    wlr_scene_buffer_set_dest_size(m_node, m_width, m_height);
    wlr_scene_node_set_position(&m_node->node, m_x, m_y);
    wlr_scene_buffer_set_opacity(m_node, static_cast<float>(1.0 - t));
  }

} // namespace andromeda
