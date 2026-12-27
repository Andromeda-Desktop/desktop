#pragma once

#include "core/deferred_close.h"
#include "platform/toplevel.h"
#include "wayland/surface.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class DskSurfaceClient;
struct dsk_app_menu_v1;
struct wl_array;
struct wl_output;
struct xdg_toplevel;
struct zxdg_toplevel_decoration_v1;
struct zxdg_exported_v2;
struct zxdg_imported_v2;
struct zwp_keyboard_shortcuts_inhibitor_v1;

class ToplevelSurface : public WaylandSurface, public Toplevel {
public:
  explicit ToplevelSurface(WaylandConnection& connection);
  ~ToplevelSurface() override;

  bool initialize() override { return false; }
  bool initialize(OutputId output, const ToplevelSurfaceConfig& config) override;
  bool initialize(wl_output* output, const ToplevelSurfaceConfig& config);

  [[nodiscard]] bool hasRootKeyboardFocus() const noexcept;
  void setClosedCallback(std::function<void()> callback) override;
  [[nodiscard]] bool closePending() const noexcept override { return m_deferredClose.pending(); }
  void setMinSize(std::uint32_t minWidth, std::uint32_t minHeight) override;
  void setMaxSize(std::uint32_t maxWidth, std::uint32_t maxHeight) override;
  void setTitle(const std::string& title) override;
  void beginMove(std::uint32_t serial) override;
  void beginResize(std::uint32_t serial, std::uint32_t edges) override;
  void setMaximized(bool maximized) override;
  void setFullscreen(bool fullscreen) override;
  void setMinimized() override;
  bool requestWindowSize(std::uint32_t width, std::uint32_t height) override;
  void showWindowMenu(std::uint32_t serial, std::int32_t x, std::int32_t y) override;
  void setParentWindow(std::string_view handle) override;
  void exportHandle(std::function<void(const std::string& handle)> ready) override;
  bool setCaptureSecure(bool secure) override;
  void setShortcutsInhibited(bool inhibited) override;
  void setMenuBar(const std::vector<MenuBarItem>& items, std::function<void(std::uint32_t id)> activated) override;
  void setStateCallback(std::function<void(const ToplevelState&)> callback) override {
    m_stateCallback = std::move(callback);
  }
  [[nodiscard]] const ToplevelState& state() const noexcept override { return m_state; }
  [[nodiscard]] std::uint32_t margin() const noexcept override { return m_margin; }
  [[nodiscard]] std::uint32_t windowWidth() const noexcept override { return m_windowWidth; }
  [[nodiscard]] std::uint32_t windowHeight() const noexcept override { return m_windowHeight; }

  [[nodiscard]] xdg_surface* xdgSurface() const noexcept override { return m_xdgSurface; }

  static void handleXdgSurfaceConfigure(void* data, xdg_surface* surface, std::uint32_t serial);
  static void handleToplevelConfigure(
      void* data, xdg_toplevel* toplevel, std::int32_t width, std::int32_t height, wl_array* states
  );
  static void handleToplevelClose(void* data, xdg_toplevel* toplevel);
  static void
  handleToplevelConfigureBounds(void* data, xdg_toplevel* toplevel, std::int32_t width, std::int32_t height);
  static void handleToplevelWmCapabilities(void* data, xdg_toplevel* toplevel, wl_array* capabilities);
  static void handleExportedHandle(void* data, zxdg_exported_v2* exported, const char* handle);
  static void handleImportedDestroyed(void* data, zxdg_imported_v2* imported);
  static void handleMenuActivated(void* data, dsk_app_menu_v1* menu, std::uint32_t id);

private:
  void destroyRoleObjects();

  xdg_surface* m_xdgSurface = nullptr;
  xdg_toplevel* m_toplevel = nullptr;
  zxdg_toplevel_decoration_v1* m_decoration = nullptr;
  zxdg_exported_v2* m_exported = nullptr;
  std::string m_exportHandle; // "" until the compositor answers
  std::vector<std::function<void(const std::string&)>> m_exportReady;
  zxdg_imported_v2* m_imported = nullptr;
  std::function<void()> m_parentLost;
  std::function<void()> m_closeRequested;
  zwp_keyboard_shortcuts_inhibitor_v1* m_shortcutsInhibitor = nullptr;
  dsk_app_menu_v1* m_menuBar = nullptr; // made on the first non-empty setMenuBar
  std::function<void(std::uint32_t)> m_menuActivated;
  std::function<void()> m_closedCallback;
  DeferredClose m_deferredClose;
  // The closed callback runs deferred, out of the Wayland event, and only while this surface lives: an owner that
  // replaced the surface in between never gets the old surface's close.
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  std::function<void(const ToplevelState&)> m_stateCallback;
  ToplevelState m_state;
  ToplevelState m_pendingState;
  std::uint32_t m_floatingWidth = 0; // last size with no maximized or fullscreen state
  std::uint32_t m_floatingHeight = 0;
  std::uint32_t m_resizeMargin = 0;
  std::uint32_t m_margin = 0;
  std::uint32_t m_minWidth = 0;
  std::uint32_t m_minHeight = 0;
  std::uint32_t m_maxWidth = 0;
  std::uint32_t m_maxHeight = 0;
  // The limits allow one size: the window has it, whatever size the compositor last suggested while it floats.
  [[nodiscard]] bool oneSize() const noexcept {
    return m_maxWidth > 0 && m_maxHeight > 0 && m_minWidth == m_maxWidth && m_minHeight == m_maxHeight;
  }
  // configure_bounds, 0 when the compositor sends none; the minimum size never exceeds it.
  std::uint32_t m_boundsWidth = 0;
  std::uint32_t m_boundsHeight = 0;
  void sendMinSize();
  std::uint32_t m_windowWidth = 0;
  std::uint32_t m_windowHeight = 0;
  decltype(ToplevelSurfaceConfig::sizeFromBounds) m_sizeFromBounds;
  std::uint32_t m_pendingWidth = 0;
  std::uint32_t m_pendingHeight = 0;
  // The client may pick its size: the compositor left it to the client and has since only repeated it, or passed on the
  // user's own resize. A size it gives in another way is a layout's, which the window keeps to.
  bool m_freeSize = false;
  std::int32_t m_lastToplevelWidth = 0;
  std::int32_t m_lastToplevelHeight = 0;
};
