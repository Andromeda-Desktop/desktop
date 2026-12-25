#pragma once

#include "capture/capture_session.h"
#include "protocols/ipc_channel.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

struct dsk_still_v1;
struct dsk_still_v1_listener;
struct wl_surface;

// A dmabuf of the compositor's, with the descriptors this process owns.
struct StillBuffer {
  struct Plane {
    ipc::Fd fd;
    std::uint32_t offset = 0;
    std::uint32_t stride = 0;
  };
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t format = 0;
  std::uint64_t modifier = 0;
  std::vector<Plane> planes;
};

struct StillScreen {
  std::string output;
  StillBuffer buffer;
  // In 120ths.
  std::uint32_t scale = 120;
  // wl_output.transform.
  std::int32_t transform = 0;
  // wp_color_manager_v1 values; sdrWhite in cd/m2 and sdrTransfer for an HDR screen, else 0.
  std::uint32_t primaries = 0;
  std::uint32_t transferFunction = 0;
  std::uint32_t sdrWhite = 0;
  std::uint32_t sdrTransfer = 0;
};

struct StillWindow {
  // ext_foreign_toplevel_handle_v1.identifier.
  std::string identifier;
  std::string title;
  std::string appId;
  LogicalRect box;
  std::uint32_t cornerRadius = 0;
  // Bottom first.
  std::uint32_t stacking = 0;
  StillBuffer buffer;
};

struct StillPointer {
  int x = 0;
  int y = 0;
  int hotspotX = 0;
  int hotspotY = 0;
  StillBuffer buffer;
};

struct Still {
  std::vector<StillScreen> screens;
  std::vector<StillWindow> windows;
  std::optional<StillPointer> pointer;
};

// One dsk_still_v1: the compositor holds every screen while this object lives.
class StillRequest {
public:
  struct Failed {
    std::string reason;
    // The session is locked.
    bool locked = false;
    bool screenRemoved = false;
  };
  // The still comes once. A failure comes once, instead of it or after it, and the screens are live again.
  using Result = std::variant<Still, Failed>;
  // The callback may destroy the request.
  using Callback = std::function<void(capture_session::SessionId session, Result result)>;

  StillRequest(dsk_still_v1* still, capture_session::SessionId session, Callback onResult);
  ~StillRequest();
  StillRequest(const StillRequest&) = delete;
  StillRequest& operator=(const StillRequest&) = delete;

  [[nodiscard]] capture_session::SessionId session() const noexcept { return m_session; }
  // The root surface of one of this client's layer surfaces, drawn over the held picture of its screen. A held still
  // with no overlay mapped for 2 s fails.
  void addOverlay(wl_surface* surface);

private:
  static const dsk_still_v1_listener kListener;
  [[nodiscard]] StillBuffer takeBuffer(std::uint32_t width, std::uint32_t height, std::uint32_t format);
  void finish(Result result);

  dsk_still_v1* m_still;
  capture_session::SessionId m_session;
  Callback m_onResult;
  // Planes of the buffer the next frame, window or pointer event names.
  std::vector<StillBuffer::Plane> m_planes;
  std::uint64_t m_modifier = 0;
  Still m_pending;
};
