#include "capture/still_request.h"

#include "desktop-unstable-v1-client-protocol.h"

#include <utility>

namespace {

  const char* failureText(std::uint32_t reason) {
    switch (reason) {
    case DSK_STILL_V1_FAILURE_LOCKED:
      return "the session is locked";
    case DSK_STILL_V1_FAILURE_SLEEPING:
      return "the computer is going to sleep";
    case DSK_STILL_V1_FAILURE_SCREEN_REMOVED:
      return "a screen was removed";
    case DSK_STILL_V1_FAILURE_SCREEN_CHANGED:
      return "a screen changed";
    case DSK_STILL_V1_FAILURE_BUSY:
      return "another capture holds the screens";
    case DSK_STILL_V1_FAILURE_NO_OVERLAY:
      return "no capture overlay was shown";
    default:
      return "the compositor could not take the screens";
    }
  }

} // namespace

const dsk_still_v1_listener StillRequest::kListener = {
    .plane = [](void* data, dsk_still_v1*, std::int32_t fd, std::uint32_t /*index*/, std::uint32_t offset,
                std::uint32_t stride, std::uint32_t modifierHigh, std::uint32_t modifierLow) {
      auto* self = static_cast<StillRequest*>(data);
      // Planes come in index order.
      self->m_planes.push_back({.fd = ipc::Fd(fd), .offset = offset, .stride = stride});
      self->m_modifier = (static_cast<std::uint64_t>(modifierHigh) << 32) | modifierLow;
    },
    .frame = [](void* data, dsk_still_v1*, const char* output, std::uint32_t width, std::uint32_t height,
                std::uint32_t format, std::uint32_t scale, std::uint32_t transform, std::uint32_t primaries,
                std::uint32_t transferFunction, std::uint32_t sdrWhite, std::uint32_t sdrTransfer) {
      auto* self = static_cast<StillRequest*>(data);
      self->m_pending.screens.push_back({
          .output = output,
          .buffer = self->takeBuffer(width, height, format),
          .scale = scale,
          .transform = static_cast<std::int32_t>(transform),
          .primaries = primaries,
          .transferFunction = transferFunction,
          .sdrWhite = sdrWhite,
          .sdrTransfer = sdrTransfer,
      });
    },
    .window = [](void* data, dsk_still_v1*, const char* identifier, const char* title, const char* appId,
                 std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height, std::uint32_t cornerRadius,
                 std::uint32_t stacking, std::uint32_t bufferWidth, std::uint32_t bufferHeight, std::uint32_t format) {
      auto* self = static_cast<StillRequest*>(data);
      self->m_pending.windows.push_back({
          .identifier = identifier,
          .title = title,
          .appId = appId,
          .box = {.x = x, .y = y, .width = width, .height = height},
          .cornerRadius = cornerRadius,
          .stacking = stacking,
          .buffer = self->takeBuffer(bufferWidth, bufferHeight, format),
      });
    },
    .pointer = [](void* data, dsk_still_v1*, std::int32_t x, std::int32_t y, std::int32_t hotspotX,
                  std::int32_t hotspotY, std::uint32_t width, std::uint32_t height, std::uint32_t format) {
      auto* self = static_cast<StillRequest*>(data);
      self->m_pending.pointer = StillPointer{
          .x = x,
          .y = y,
          .hotspotX = hotspotX,
          .hotspotY = hotspotY,
          .buffer = self->takeBuffer(width, height, format),
      };
    },
    .done = [](void* data, dsk_still_v1*) {
      auto* self = static_cast<StillRequest*>(data);
      self->finish(std::exchange(self->m_pending, {}));
    },
    .failed = [](void* data, dsk_still_v1*, std::uint32_t reason) {
      auto* self = static_cast<StillRequest*>(data);
      self->m_planes.clear();
      self->m_pending = {};
      self->finish(
          Failed{
              .reason = failureText(reason),
              .locked = reason == DSK_STILL_V1_FAILURE_LOCKED,
              .screenRemoved = reason == DSK_STILL_V1_FAILURE_SCREEN_REMOVED,
          }
      );
    },
};

StillRequest::StillRequest(dsk_still_v1* still, capture_session::SessionId session, Callback onResult)
    : m_still(still), m_session(session), m_onResult(std::move(onResult)) {
  dsk_still_v1_add_listener(m_still, &kListener, this);
}

StillRequest::~StillRequest() { dsk_still_v1_destroy(m_still); }

void StillRequest::addOverlay(wl_surface* surface) { dsk_still_v1_add_overlay(m_still, surface); }

StillBuffer StillRequest::takeBuffer(std::uint32_t width, std::uint32_t height, std::uint32_t format) {
  return {
      .width = width,
      .height = height,
      .format = format,
      .modifier = m_modifier,
      .planes = std::exchange(m_planes, {}),
  };
}

void StillRequest::finish(Result result) {
  // Copies: the callback may destroy this.
  const Callback onResult = m_onResult;
  const capture_session::SessionId session = m_session;
  onResult(session, std::move(result));
}
