#pragma once

#include "platform/popup.h"
#include "wayland/surface.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class PopupGrabHost;

struct wl_output;
struct xdg_popup;

class PopupSurface : public WaylandSurface, public Popup {
public:
  explicit PopupSurface(WaylandConnection& connection);
  ~PopupSurface() override;

  bool initialize() override { return false; }
  // Attaches to the parent's layer or xdg surface; false when the parent has neither.
  bool initialize(const PopupParent& parent, PopupSurfaceConfig config) override;
  bool initialize(zwlr_layer_surface_v1* parentLayerSurface, wl_output* output, PopupSurfaceConfig config);
  bool initializeAsChild(xdg_surface* parentXdgSurface, wl_output* output, PopupSurfaceConfig config);
  bool resize(std::uint32_t width, std::uint32_t height, bool commit = true) override;
  bool repositionAnchor(const PopupSurfaceConfig& anchorConfig, bool commit = true) override;
  // New size and anchor in one reposition. The size applies on the compositor's configure, so no frame shows the new
  // size at the old place.
  bool retarget(const PopupSurfaceConfig& config);
  // A reposition was sent and its configure is not yet applied.
  [[nodiscard]] bool repositionPending() const noexcept { return m_appliedToken != m_repositionToken; }

  void setDismissedCallback(std::function<void()> callback) override;

  [[nodiscard]] xdg_surface* xdgSurface() const noexcept override { return m_xdgSurface; }
  [[nodiscard]] std::int32_t configuredX() const noexcept override { return m_configuredX; }
  [[nodiscard]] std::int32_t configuredY() const noexcept override { return m_configuredY; }

  static void handleXdgSurfaceConfigure(void* data, xdg_surface* surface, std::uint32_t serial);
  static void handlePopupConfigure(
      void* data, xdg_popup* popup, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height
  );
  static void handlePopupDone(void* data, xdg_popup* popup);
  static void handlePopupRepositioned(void* data, xdg_popup* popup, std::uint32_t token);

private:
  void destroyRoleObjects();
  // Decide whether to take xdg_popup_grab vs. enroll in the active focus_grab
  // host. Sets m_grabHost when we registered with the host.
  void wireGrab();
  void unenrollFromGrabHost();
  // The initial commit, then the first configure; negative when the display failed. An inert popup waits on a queue of
  // its own, so no other event runs.
  int commitAndAwaitConfigure();

  PopupSurfaceConfig m_config;
  xdg_surface* m_xdgSurface = nullptr;
  xdg_popup* m_popup = nullptr;
  std::function<void()> m_dismissedCallback;
  std::uint32_t m_pendingWidth = 0;
  std::uint32_t m_pendingHeight = 0;
  std::uint32_t m_repositionToken = 0;
  // Token of the latest xdg_popup.repositioned. While it is behind m_repositionToken, a configure sequence answers an
  // older reposition and must not overwrite the size the newest request asked for.
  std::uint32_t m_repositionedToken = 0;
  // Token whose configure placed the popup.
  std::uint32_t m_appliedToken = 0;
  // xdg_popup.configure of the sequence in progress, applied on its xdg_surface.configure.
  struct SequenceGeometry {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
  };
  std::optional<SequenceGeometry> m_sequenceGeometry;
  std::int32_t m_configuredX = 0;
  std::int32_t m_configuredY = 0;
  // The host this popup enrolled with, so unenrolling never reaches a host installed later.
  PopupGrabHost* m_grabHost = nullptr;
  // Set false by the destructor. The init roundtrip re-enters event dispatch and can
  // destroy this popup mid-init; a captured copy of this token lets init detect that
  // and avoid touching freed `this`.
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
