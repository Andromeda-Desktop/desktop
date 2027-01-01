#include "agents/agent_desktop.h"

#include "core/log.h"
#include "ext-data-control-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"
#include "render/core/texture_manager.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <wayland-client.h>

namespace {
  constexpr Logger kLog("agents");
  constexpr std::size_t kBuffers = 3; // one on screen, one the GPU may still read, one to fill
  constexpr int kMostPlanes = 4;
  constexpr std::array kTextTypes{"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "TEXT", "STRING"};

  std::uint32_t now() {
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count()
    );
  }

  // Where red, green and blue lie in a pixel; nothing for a format this cannot read.
  std::optional<std::array<int, 3>> channels(std::uint32_t format) {
    switch (format) {
    case WL_SHM_FORMAT_XRGB8888:
    case WL_SHM_FORMAT_ARGB8888:
      return std::array{2, 1, 0};
    case WL_SHM_FORMAT_XBGR8888:
    case WL_SHM_FORMAT_ABGR8888:
      return std::array{0, 1, 2};
    default:
      return std::nullopt;
    }
  }

  template <typename T> void drop(T*& object, void (*destroy)(T*)) {
    if (object != nullptr) {
      destroy(std::exchange(object, nullptr));
    }
  }
} // namespace

struct AgentDesktop::Buffer {
  AgentDesktop* owner = nullptr;
  zwp_linux_buffer_params_v1* asked = nullptr; // until the compositor takes or refuses it
  wl_buffer* wire = nullptr;
  unsigned texture = 0; // the picture itself, when the GPU shares it
  void* pixels = MAP_FAILED;
  std::size_t size = 0;

  Buffer() = default;
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  ~Buffer() {
    drop(asked, zwp_linux_buffer_params_v1_destroy);
    drop(wire, wl_buffer_destroy);
    if (pixels != MAP_FAILED) {
      munmap(pixels, size);
    }
  }

  static const zwp_linux_buffer_params_v1_listener kAsked;
};

const zwp_linux_buffer_params_v1_listener AgentDesktop::Buffer::kAsked{
    .created =
        [](void* data, zwp_linux_buffer_params_v1* /*params*/, wl_buffer* made) {
          auto& buffer = *static_cast<Buffer*>(data);
          drop(buffer.asked, zwp_linux_buffer_params_v1_destroy);
          buffer.wire = made;
          buffer.owner->m_hooks.changed();
        },
    .failed =
        [](void* data, zwp_linux_buffer_params_v1* /*params*/) {
          static_cast<Buffer*>(data)->owner->useMemory("its GPU takes none of this one's buffers");
        },
};

struct AgentDesktop::Wire {
  AgentDesktop* owner = nullptr;
  wl_display* display = nullptr;
  wl_registry* registry = nullptr;
  wl_callback* listed = nullptr;
  wl_seat* seat = nullptr;
  wl_output* output = nullptr;
  wl_shm* shm = nullptr;
  zwp_linux_dmabuf_v1* dmabuf = nullptr;
  ext_output_image_capture_source_manager_v1* sources = nullptr;
  ext_image_copy_capture_manager_v1* captures = nullptr;
  zwlr_virtual_pointer_manager_v1* pointers = nullptr;
  zwp_virtual_keyboard_manager_v1* keyboards = nullptr;
  ext_data_control_manager_v1* clipboards = nullptr;

  ext_image_capture_source_v1* source = nullptr;
  ext_image_copy_capture_session_v1* session = nullptr;
  ext_image_copy_capture_frame_v1* frame = nullptr;
  zwlr_virtual_pointer_v1* pointer = nullptr;
  zwp_virtual_keyboard_v1* keyboard = nullptr;
  ext_data_control_device_v1* clipboard = nullptr;
  ext_data_control_source_v1* offer = nullptr;

  // What a buffer must be.
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::optional<std::uint32_t> format;
  bool renewed = false; // a new set of them begins
  bool known = false;
  bool gpuFormats = false;

  Wire() = default;
  Wire(const Wire&) = delete;
  Wire& operator=(const Wire&) = delete;
  ~Wire() {
    drop(offer, ext_data_control_source_v1_destroy);
    drop(clipboard, ext_data_control_device_v1_destroy);
    drop(keyboard, zwp_virtual_keyboard_v1_destroy);
    drop(pointer, zwlr_virtual_pointer_v1_destroy);
    drop(frame, ext_image_copy_capture_frame_v1_destroy);
    drop(session, ext_image_copy_capture_session_v1_destroy);
    drop(source, ext_image_capture_source_v1_destroy);
    drop(clipboards, ext_data_control_manager_v1_destroy);
    drop(keyboards, zwp_virtual_keyboard_manager_v1_destroy);
    drop(pointers, zwlr_virtual_pointer_manager_v1_destroy);
    drop(captures, ext_image_copy_capture_manager_v1_destroy);
    drop(sources, ext_output_image_capture_source_manager_v1_destroy);
    drop(dmabuf, zwp_linux_dmabuf_v1_destroy);
    drop(shm, wl_shm_destroy);
    drop(output, wl_output_destroy);
    drop(seat, wl_seat_destroy);
    drop(listed, wl_callback_destroy);
    drop(registry, wl_registry_destroy);
    if (display != nullptr) {
      (void)wl_display_flush(display);
      wl_display_disconnect(display);
    }
  }

  static Wire& of(void* data) { return *static_cast<Wire*>(data); }

  template <typename T>
  void bind(T*& object, const wl_interface& interface, std::uint32_t name, std::uint32_t version, std::uint32_t most) {
    if (object == nullptr) {
      object = static_cast<T*>(wl_registry_bind(registry, name, &interface, std::min(version, most)));
    }
  }

  void global(std::uint32_t name, std::string_view interface, std::uint32_t version) {
    if (interface == wl_seat_interface.name) {
      bind(seat, wl_seat_interface, name, version, 1);
    } else if (interface == wl_output_interface.name) {
      bind(output, wl_output_interface, name, version, 1);
    } else if (interface == wl_shm_interface.name) {
      bind(shm, wl_shm_interface, name, version, 1);
    } else if (interface == zwp_linux_dmabuf_v1_interface.name && version >= 3) {
      bind(dmabuf, zwp_linux_dmabuf_v1_interface, name, version, 3);
    } else if (interface == ext_output_image_capture_source_manager_v1_interface.name) {
      bind(sources, ext_output_image_capture_source_manager_v1_interface, name, version, 1);
    } else if (interface == ext_image_copy_capture_manager_v1_interface.name) {
      bind(captures, ext_image_copy_capture_manager_v1_interface, name, version, 1);
    } else if (interface == zwlr_virtual_pointer_manager_v1_interface.name && version >= 2) {
      bind(pointers, zwlr_virtual_pointer_manager_v1_interface, name, version, 2);
    } else if (interface == zwp_virtual_keyboard_manager_v1_interface.name) {
      bind(keyboards, zwp_virtual_keyboard_manager_v1_interface, name, version, 1);
    } else if (interface == ext_data_control_manager_v1_interface.name) {
      bind(clipboards, ext_data_control_manager_v1_interface, name, version, 1);
    }
  }

  void renew() {
    if (!std::exchange(renewed, true)) {
      format.reset();
      gpuFormats = false;
    }
  }

  static const wl_registry_listener kRegistry;
  static const wl_callback_listener kListed;
  static const ext_image_copy_capture_session_v1_listener kSession;
  static const ext_image_copy_capture_frame_v1_listener kFrame;
  static const ext_data_control_source_v1_listener kOffer;
  // What is copied there stays there; an offer must still be taken and let go.
  static const ext_data_control_device_v1_listener kClipboard;
};

const wl_registry_listener AgentDesktop::Wire::kRegistry{
    .global = [](void* data, wl_registry* /*registry*/, std::uint32_t name, const char* interface,
                 std::uint32_t version) { of(data).global(name, interface, version); },
    .global_remove = [](void* /*data*/, wl_registry* /*registry*/, std::uint32_t /*name*/) {},
};

const wl_callback_listener AgentDesktop::Wire::kListed{
    .done = [](void* data, wl_callback* /*callback*/, std::uint32_t /*serial*/) {
      drop(of(data).listed, wl_callback_destroy);
      of(data).owner->begin();
    },
};

const ext_image_copy_capture_session_v1_listener AgentDesktop::Wire::kSession{
    .buffer_size =
        [](void* data, ext_image_copy_capture_session_v1* /*session*/, std::uint32_t width, std::uint32_t height) {
          of(data).renew();
          of(data).width = width;
          of(data).height = height;
        },
    .shm_format =
        [](void* data, ext_image_copy_capture_session_v1* /*session*/, std::uint32_t format) {
          of(data).renew();
          if (!of(data).format && channels(format)) {
            of(data).format = format;
          }
        },
    .dmabuf_device = [](void* data, ext_image_copy_capture_session_v1* /*session*/,
                        wl_array* /*device*/) { of(data).renew(); },
    .dmabuf_format =
        [](void* data, ext_image_copy_capture_session_v1* /*session*/, std::uint32_t /*format*/,
           wl_array* /*modifiers*/) {
          of(data).renew();
          of(data).gpuFormats = true;
        },
    .done =
        [](void* data, ext_image_copy_capture_session_v1* /*session*/) {
          Wire& wire = of(data);
          wire.renewed = false;
          wire.known = true;
          wire.owner->dropBuffers();
          wire.owner->m_hooks.changed();
        },
    .stopped =
        [](void* data, ext_image_copy_capture_session_v1* /*session*/) {
          of(data).owner->lose("it shows nothing any more");
        },
};

const ext_image_copy_capture_frame_v1_listener AgentDesktop::Wire::kFrame{
    .transform = [](void* /*data*/, ext_image_copy_capture_frame_v1* /*frame*/, std::uint32_t /*transform*/) {},
    .damage = [](void* /*data*/, ext_image_copy_capture_frame_v1* /*frame*/, std::int32_t /*x*/, std::int32_t /*y*/,
                 std::int32_t /*width*/, std::int32_t /*height*/) {},
    .presentation_time = [](void* /*data*/, ext_image_copy_capture_frame_v1* /*frame*/, std::uint32_t /*high*/,
                            std::uint32_t /*low*/, std::uint32_t /*nanoseconds*/) {},
    .ready =
        [](void* data, ext_image_copy_capture_frame_v1* /*frame*/) {
          Wire& wire = of(data);
          drop(wire.frame, ext_image_copy_capture_frame_v1_destroy);
          wire.owner->m_fresh = std::exchange(wire.owner->m_filling, nullptr);
          wire.owner->m_hooks.changed();
        },
    .failed =
        [](void* data, ext_image_copy_capture_frame_v1* /*frame*/, std::uint32_t reason) {
          Wire& wire = of(data);
          AgentDesktop& owner = *wire.owner;
          drop(wire.frame, ext_image_copy_capture_frame_v1_destroy);
          owner.m_filling = nullptr;
          if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) {
            // The desktop has another size now: its `done` comes next.
            wire.known = false;
            owner.dropBuffers();
            return;
          }
          if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED || !owner.m_gpu) {
            owner.lose("its picture cannot be taken");
            return;
          }
          owner.useMemory("it cannot draw into this GPU's buffers");
        },
};

const ext_data_control_source_v1_listener AgentDesktop::Wire::kOffer{
    .send =
        [](void* data, ext_data_control_source_v1* /*source*/, const char* /*type*/, std::int32_t fd) {
          (void)fcntl(fd, F_SETFL, O_NONBLOCK);
          of(data).owner->m_pastes.push_back({.fd = ipc::Fd(fd), .text = of(data).owner->m_offered});
        },
    .cancelled =
        [](void* data, ext_data_control_source_v1* source) {
          if (of(data).offer == source) {
            of(data).offer = nullptr;
          }
          ext_data_control_source_v1_destroy(source);
        },
};

const ext_data_control_device_v1_listener AgentDesktop::Wire::kClipboard{
    .data_offer =
        [](void* /*data*/, ext_data_control_device_v1* /*device*/, ext_data_control_offer_v1* offer) {
          static constexpr ext_data_control_offer_v1_listener kIgnored{
              .offer = [](void* /*data*/, ext_data_control_offer_v1* /*offer*/, const char* /*type*/) {},
          };
          ext_data_control_offer_v1_add_listener(offer, &kIgnored, nullptr);
        },
    .selection = [](void* /*data*/, ext_data_control_device_v1* /*device*/,
                    ext_data_control_offer_v1* offer) { drop(offer, ext_data_control_offer_v1_destroy); },
    .finished =
        [](void* data, ext_data_control_device_v1* /*device*/) {
          drop(of(data).clipboard, ext_data_control_device_v1_destroy);
        },
    .primary_selection = [](void* /*data*/, ext_data_control_device_v1* /*device*/,
                            ext_data_control_offer_v1* offer) { drop(offer, ext_data_control_offer_v1_destroy); },
};

AgentDesktop::AgentDesktop(Hooks hooks) : m_hooks(std::move(hooks)) {}

AgentDesktop::~AgentDesktop() { disconnect(); }

void AgentDesktop::disconnect() {
  releaseInput();
  dropBuffers();
  m_pastes.clear();
  m_wire.reset();
}

bool AgentDesktop::connect(const std::string& display) {
  auto wire = std::make_unique<Wire>();
  wire->owner = this;
  wire->display = wl_display_connect(display.c_str());
  if (wire->display == nullptr) {
    kLog.warn("cannot connect to {}", display);
    return false;
  }
  wire->registry = wl_display_get_registry(wire->display);
  wl_registry_add_listener(wire->registry, &Wire::kRegistry, wire.get());
  wire->listed = wl_display_sync(wire->display);
  wl_callback_add_listener(wire->listed, &Wire::kListed, wire.get());
  m_wire = std::move(wire);
  return true;
}

void AgentDesktop::begin() {
  Wire& wire = *m_wire;
  if (wire.seat == nullptr
      || wire.output == nullptr
      || wire.sources == nullptr
      || wire.captures == nullptr
      || wire.pointers == nullptr
      || wire.keyboards == nullptr) {
    lose("it does not let this shell in");
    return;
  }
  wire.source = ext_output_image_capture_source_manager_v1_create_source(wire.sources, wire.output);
  wire.session = ext_image_copy_capture_manager_v1_create_session(
      wire.captures, wire.source, EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS
  );
  ext_image_copy_capture_session_v1_add_listener(wire.session, &Wire::kSession, &wire);
  wire.pointer =
      zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(wire.pointers, wire.seat, wire.output);
  wire.keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(wire.keyboards, wire.seat);
  if (wire.clipboards != nullptr) {
    wire.clipboard = ext_data_control_manager_v1_get_data_device(wire.clipboards, wire.seat);
    ext_data_control_device_v1_add_listener(wire.clipboard, &Wire::kClipboard, &wire);
  }
  setKeymap(std::exchange(m_keymap, {}));
  offerText(std::exchange(m_offered, {}));
}

void AgentDesktop::lose(const char* why) {
  if (!std::exchange(m_lost, true)) {
    kLog.warn("an agent's desktop is gone: {}", why);
    m_hooks.lost();
  }
}

void AgentDesktop::useMemory(const char* why) {
  kLog.info("the picture of an agent's desktop goes through memory: {}", why);
  m_gpu = false;
  dropBuffers();
  m_hooks.changed();
}

void AgentDesktop::dropBuffers() {
  if (m_wire != nullptr) {
    drop(m_wire->frame, ext_image_copy_capture_frame_v1_destroy);
  }
  for (const auto& buffer : m_buffers) {
    if (buffer->texture != 0) {
      m_deadTextures.push_back(buffer->texture);
    }
  }
  m_buffers.clear();
  m_shown = nullptr;
  m_fresh = nullptr;
  m_filling = nullptr;
}

void AgentDesktop::releaseTextures(TextureManager& textures, bool contextLost) {
  dropBuffers();
  if (contextLost) {
    m_uploaded = {};
  } else {
    textures.unload(m_uploaded);
    glDeleteTextures(static_cast<GLsizei>(m_deadTextures.size()), m_deadTextures.data());
  }
  m_deadTextures.clear();
}

TextureHandle AgentDesktop::update(TextureManager& textures) {
  if (m_wire == nullptr || m_lost) {
    return {};
  }
  if (m_buffers.empty() && m_wire->known) {
    allocate(textures);
  }
  if (Buffer* fresh = std::exchange(m_fresh, nullptr); fresh != nullptr) {
    m_shown = fresh;
    if (fresh->texture == 0) {
      const auto order = *channels(*m_wire->format);
      const auto* from = static_cast<const std::uint8_t*>(fresh->pixels);
      std::vector<std::uint8_t> rgba(fresh->size);
      for (std::size_t i = 0; i < fresh->size; i += 4) {
        rgba[i] = from[i + static_cast<std::size_t>(order[0])];
        rgba[i + 1] = from[i + static_cast<std::size_t>(order[1])];
        rgba[i + 2] = from[i + static_cast<std::size_t>(order[2])];
        rgba[i + 3] = 255;
      }
      (void)textures.replace(
          m_uploaded, rgba.data(), static_cast<int>(m_wire->width), static_cast<int>(m_wire->height),
          TextureDataFormat::Rgba
      );
    }
  }
  capture();
  if (m_shown == nullptr) {
    return {};
  }
  if (m_shown->texture == 0) {
    return m_uploaded;
  }
  const int width = static_cast<int>(m_wire->width);
  const int height = static_cast<int>(m_wire->height);
  return {
      .id = TextureId(m_shown->texture), .width = width, .height = height, .sourceWidth = width, .sourceHeight = height
  };
}

void AgentDesktop::capture() {
  const bool ready = std::ranges::all_of(m_buffers, [](const auto& buffer) { return buffer->wire != nullptr; });
  if (m_buffers.empty() || !ready || m_filling != nullptr) {
    return;
  }
  // The one shown longest ago: the GPU is done with it.
  const auto shown = std::ranges::find(m_buffers, m_shown, &std::unique_ptr<Buffer>::get);
  const std::size_t next =
      shown == m_buffers.end() ? 0 : (static_cast<std::size_t>(shown - m_buffers.begin()) + 1) % m_buffers.size();
  m_filling = m_buffers[next].get();
  Wire& wire = *m_wire;
  wire.frame = ext_image_copy_capture_session_v1_create_frame(wire.session);
  ext_image_copy_capture_frame_v1_add_listener(wire.frame, &Wire::kFrame, &wire);
  ext_image_copy_capture_frame_v1_attach_buffer(wire.frame, m_filling->wire);
  ext_image_copy_capture_frame_v1_damage_buffer(
      wire.frame, 0, 0, static_cast<std::int32_t>(wire.width), static_cast<std::int32_t>(wire.height)
  );
  ext_image_copy_capture_frame_v1_capture(wire.frame);
}

void AgentDesktop::allocate(TextureManager& textures) {
  glDeleteTextures(static_cast<GLsizei>(m_deadTextures.size()), m_deadTextures.data());
  m_deadTextures.clear();
  if (m_gpu && !allocateGpu(textures)) {
    useMemory("this GPU shares no buffer");
  }
  if (!m_gpu && !allocateShared()) {
    dropBuffers();
    lose("no memory for its picture");
  }
}

bool AgentDesktop::allocateGpu(TextureManager& textures) {
  static const auto createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  static const auto destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  static const auto query =
      reinterpret_cast<PFNEGLEXPORTDMABUFIMAGEQUERYMESAPROC>(eglGetProcAddress("eglExportDMABUFImageQueryMESA"));
  static const auto share =
      reinterpret_cast<PFNEGLEXPORTDMABUFIMAGEMESAPROC>(eglGetProcAddress("eglExportDMABUFImageMESA"));
  if (m_wire->dmabuf == nullptr
      || !m_wire->gpuFormats
      || createImage == nullptr
      || destroyImage == nullptr
      || query == nullptr
      || share == nullptr) {
    return false;
  }
  const EGLDisplay display = eglGetCurrentDisplay();
  const auto width = static_cast<std::int32_t>(m_wire->width);
  const auto height = static_cast<std::int32_t>(m_wire->height);
  while (m_buffers.size() < kBuffers) {
    auto buffer = std::make_unique<Buffer>();
    buffer->owner = this;
    glGenTextures(1, &buffer->texture);
    glBindTexture(GL_TEXTURE_2D, buffer->texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    glBindTexture(GL_TEXTURE_2D, 0);
    textures.setFilter(TextureId(buffer->texture), TextureFilter::Linear);
    const EGLImageKHR image = createImage(
        display, eglGetCurrentContext(), EGL_GL_TEXTURE_2D_KHR,
        reinterpret_cast<EGLClientBuffer>(std::uintptr_t{buffer->texture}), nullptr
    );
    int fourcc = 0;
    int planes = 0;
    std::array<EGLuint64KHR, kMostPlanes> modifiers{};
    std::array<int, kMostPlanes> fds{-1, -1, -1, -1};
    std::array<EGLint, kMostPlanes> strides{};
    std::array<EGLint, kMostPlanes> offsets{};
    const bool shared = image != EGL_NO_IMAGE_KHR
        && query(display, image, &fourcc, &planes, nullptr) == EGL_TRUE
        && planes >= 1
        && planes <= kMostPlanes
        && query(display, image, &fourcc, &planes, modifiers.data()) == EGL_TRUE
        && share(display, image, fds.data(), strides.data(), offsets.data()) == EGL_TRUE;
    if (image != EGL_NO_IMAGE_KHR) {
      destroyImage(display, image);
    }
    Buffer& kept = *m_buffers.emplace_back(std::move(buffer));
    if (!shared) {
      return false;
    }
    kept.asked = zwp_linux_dmabuf_v1_create_params(m_wire->dmabuf);
    zwp_linux_buffer_params_v1_add_listener(kept.asked, &Buffer::kAsked, &kept);
    for (std::size_t i = 0; i < static_cast<std::size_t>(planes); ++i) {
      // Planes in one buffer object come with one descriptor.
      const int fd = fds[i] >= 0 ? fds[i] : fds[0];
      zwp_linux_buffer_params_v1_add(
          kept.asked, fd, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(offsets[i]),
          static_cast<std::uint32_t>(strides[i]), static_cast<std::uint32_t>(modifiers[0] >> 32U),
          static_cast<std::uint32_t>(modifiers[0] & 0xFFFFFFFFU)
      );
    }
    zwp_linux_buffer_params_v1_create(kept.asked, width, height, static_cast<std::uint32_t>(fourcc), 0);
    for (const int fd : fds) {
      if (fd >= 0) {
        close(fd); // the request holds a copy
      }
    }
  }
  return true;
}

bool AgentDesktop::allocateShared() {
  if (m_wire->shm == nullptr
      || !m_wire->format
      || m_wire->width == 0
      || m_wire->height == 0
      || m_wire->width > 16384
      || m_wire->height > 16384) {
    return false;
  }
  const auto width = static_cast<std::int32_t>(m_wire->width);
  const auto height = static_cast<std::int32_t>(m_wire->height);
  while (m_buffers.size() < kBuffers) {
    auto buffer = std::make_unique<Buffer>();
    buffer->size = std::size_t{m_wire->width} * m_wire->height * 4;
    const ipc::Fd fd(memfd_create("agent-desktop", MFD_CLOEXEC));
    if (!fd || ftruncate(fd.get(), static_cast<off_t>(buffer->size)) != 0) {
      return false;
    }
    buffer->pixels = mmap(nullptr, buffer->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0);
    if (buffer->pixels == MAP_FAILED) {
      return false;
    }
    wl_shm_pool* pool = wl_shm_create_pool(m_wire->shm, fd.get(), static_cast<std::int32_t>(buffer->size));
    buffer->wire = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, *m_wire->format);
    wl_shm_pool_destroy(pool);
    m_buffers.push_back(std::move(buffer));
  }
  return true;
}

void AgentDesktop::movePointer(double x, double y) {
  constexpr std::uint32_t kExtent = 1U << 20U;
  if (m_wire == nullptr || m_wire->pointer == nullptr) {
    return;
  }
  const auto at = [](double part) { return static_cast<std::uint32_t>(std::clamp(part, 0.0, 1.0) * (kExtent - 1)); };
  zwlr_virtual_pointer_v1_motion_absolute(m_wire->pointer, now(), at(x), at(y), kExtent, kExtent);
  zwlr_virtual_pointer_v1_frame(m_wire->pointer);
}

void AgentDesktop::button(std::uint32_t button, bool pressed) {
  if (m_wire == nullptr || m_wire->pointer == nullptr || std::ranges::contains(m_buttons, button) == pressed) {
    return;
  }
  if (pressed) {
    m_buttons.push_back(button);
  } else {
    std::erase(m_buttons, button);
  }
  zwlr_virtual_pointer_v1_button(
      m_wire->pointer, now(), button, pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED
  );
  zwlr_virtual_pointer_v1_frame(m_wire->pointer);
}

void AgentDesktop::scroll(const PointerEvent& event) {
  if (m_wire == nullptr || m_wire->pointer == nullptr) {
    return;
  }
  zwlr_virtual_pointer_v1_axis_source(m_wire->pointer, event.axisSource);
  if (event.axisDiscrete != 0) {
    zwlr_virtual_pointer_v1_axis_discrete(
        m_wire->pointer, now(), event.axis, wl_fixed_from_double(event.axisValue), event.axisDiscrete
    );
  } else {
    zwlr_virtual_pointer_v1_axis(m_wire->pointer, now(), event.axis, wl_fixed_from_double(event.axisValue));
  }
  zwlr_virtual_pointer_v1_frame(m_wire->pointer);
}

void AgentDesktop::setKeymap(const std::string& text) {
  if (text == m_keymap) {
    return;
  }
  if (m_wire == nullptr || m_wire->keyboard == nullptr) {
    m_keymap = text;
    return;
  }
  // With one NUL at its end: the seat's text has it already, and a second one makes the keymap invalid.
  const std::size_t size = std::strlen(text.c_str()) + 1;
  const ipc::Fd fd(memfd_create("agent-keymap", MFD_CLOEXEC));
  if (!fd || write(fd.get(), text.c_str(), size) != static_cast<ssize_t>(size)) {
    kLog.warn("cannot share the keyboard layout with an agent's desktop");
    return;
  }
  releaseInput();
  m_keymap = text;
  zwp_virtual_keyboard_v1_keymap(
      m_wire->keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd.get(), static_cast<std::uint32_t>(size)
  );
  zwp_virtual_keyboard_v1_modifiers(
      m_wire->keyboard, m_modifiers.depressed, m_modifiers.latched, m_modifiers.locked, m_modifiers.group
  );
}

void AgentDesktop::setModifiers(const WaylandSeat::ModifierMasks& masks) {
  if (masks == m_modifiers) {
    return;
  }
  m_modifiers = masks;
  if (m_wire != nullptr && m_wire->keyboard != nullptr && !m_keymap.empty()) {
    zwp_virtual_keyboard_v1_modifiers(m_wire->keyboard, masks.depressed, masks.latched, masks.locked, masks.group);
  }
}

void AgentDesktop::key(std::uint32_t key, bool pressed) {
  // A key without a keymap is a protocol error.
  if (m_wire == nullptr
      || m_wire->keyboard == nullptr
      || m_keymap.empty()
      || std::ranges::contains(m_keys, key) == pressed) {
    return;
  }
  if (pressed) {
    m_keys.push_back(key);
  } else {
    std::erase(m_keys, key);
  }
  zwp_virtual_keyboard_v1_key(
      m_wire->keyboard, now(), key, pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED
  );
}

void AgentDesktop::releaseButtons() {
  while (!m_buttons.empty()) {
    button(m_buttons.back(), false);
  }
}

void AgentDesktop::releaseInput() {
  while (!m_keys.empty()) {
    key(m_keys.back(), false);
  }
  releaseButtons();
  WaylandSeat::ModifierMasks none = m_modifiers;
  none.depressed = 0;
  none.latched = 0;
  setModifiers(none);
}

void AgentDesktop::offerText(const std::string& text) {
  m_offered = text;
  if (m_wire == nullptr || m_wire->clipboard == nullptr) {
    return;
  }
  ext_data_control_source_v1* before = m_wire->offer;
  m_wire->offer = nullptr;
  if (!text.empty()) {
    m_wire->offer = ext_data_control_manager_v1_create_data_source(m_wire->clipboards);
    ext_data_control_source_v1_add_listener(m_wire->offer, &Wire::kOffer, m_wire.get());
    for (const char* type : kTextTypes) {
      ext_data_control_source_v1_offer(m_wire->offer, type);
    }
    ext_data_control_device_v1_set_selection(m_wire->clipboard, m_wire->offer);
  }
  drop(before, ext_data_control_source_v1_destroy);
}

void AgentDesktop::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_wire == nullptr || m_lost) {
    return;
  }
  const bool full = wl_display_flush(m_wire->display) < 0 && errno == EAGAIN;
  fds.push_back({
      .fd = wl_display_get_fd(m_wire->display),
      .events = static_cast<short>(full ? POLLIN | POLLOUT : POLLIN),
      .revents = 0,
  });
  for (const Paste& paste : m_pastes) {
    fds.push_back({.fd = paste.fd.get(), .events = POLLOUT, .revents = 0});
  }
}

void AgentDesktop::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  if (m_wire == nullptr || m_lost || startIdx >= fds.size()) {
    return;
  }
  for (std::size_t i = 0; i < m_pastes.size() && startIdx + 1 + i < fds.size(); ++i) {
    if (fds[startIdx + 1 + i].revents == 0) {
      continue;
    }
    Paste& paste = m_pastes[i];
    const ssize_t count = write(paste.fd.get(), paste.text.data() + paste.sent, paste.text.size() - paste.sent);
    if (count > 0) {
      paste.sent += static_cast<std::size_t>(count);
    } else if (count == 0 || (errno != EAGAIN && errno != EINTR)) {
      paste.sent = paste.text.size();
    }
  }
  std::erase_if(m_pastes, [](const Paste& paste) { return paste.sent >= paste.text.size(); });
  if (fds[startIdx].revents == 0) {
    return;
  }
  wl_display* display = m_wire->display;
  while (wl_display_prepare_read(display) != 0) {
    if (wl_display_dispatch_pending(display) < 0) {
      break;
    }
  }
  if (wl_display_get_error(display) != 0
      || wl_display_read_events(display) < 0
      || wl_display_dispatch_pending(display) < 0) {
    lose(std::strerror(wl_display_get_error(display)));
  }
}
