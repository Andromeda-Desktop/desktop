#pragma once

#include "dbus/appmenu/app_menu_registrar.h"
#include "shell/bar/widgets/active_window_widget.h"
#include "core/latest_request.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct ContextMenuControlEntry;
class Box;
class AppMenuRows;
class AppMenuSource;
struct DbusMenuNode;
class SessionBus;
class CompositorPlatform;
class ConfigService;
class ContextMenuPopup;
class InputArea;
class Glyph;
class Surface;
class Label;
class RenderContext;
struct wl_output;

class WindowMenuWidget : public ActiveWindowWidget {
public:
  WindowMenuWidget(
      wl_output* output, ConfigService& config, CompositorPlatform& platform, RenderContext& renderContext,
      std::string barPosition, SessionBus* bus, AppMenuRegistrar* registrar, std::optional<Options> island = std::nullopt
  );
  ~WindowMenuWidget() override;

  // The width the menus may fill before the next bar section; 0 keeps the half-bar default.
  // True when it changed: lay the widget out.
  [[nodiscard]] bool setMenuSpace(float width) { return std::exchange(m_menuSpace, width) != width; }

  // The bar's own surface: a menu opened from the keyboard has no pointer to say where it belongs.
  void setBarSurface(Surface& surface) { m_barSurface = &surface; }
  // An arrow of its own beside a task or a title.
  void attachToBar(Surface& surface, bool task);
  [[nodiscard]] bool attached() const { return m_attached; }
  // Opens the menus the focused window exports, or closes them. False when it has none here.
  [[nodiscard]] bool toggleAppMenu(bool keyboard);
  [[nodiscard]] bool holdsAnchor() const;
  // Reads the menus of any window into `rows`; `key` names the ones it holds. True once they are there. Not `waiting`
  // (the pointer only came near): asks just the apps that take a moment to answer.
  bool readMenus(
      std::string_view windowId, std::string& key, std::shared_ptr<AppMenuRows>& rows, bool waiting,
      std::function<void()> onLoaded
  ) const;
  void create() override;
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event) override;
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return m_island; }

private:
  struct Item {
    InputArea* area = nullptr;
    Box* fill = nullptr;
    Label* label = nullptr;
    bool hovered = false;
    // Index of the app menu's top-level node; -1 opens the Window menu (the app name, and the fallback "Window"),
    // -2 is the » item.
    std::int32_t menuId = -1;
    // In the » menu, or the » item while everything fits.
    bool hidden = false;
  };
  [[nodiscard]] const DbusMenuNode* appMenuRoot() const;
  [[nodiscard]] bool bindingIsCurrent(bool allowGrab) const;
  [[nodiscard]] Surface* menuParent() const;
  void rebuildItems();
  void openAppMenu(std::size_t item);
  void showAppMenu(std::size_t item, std::vector<ContextMenuControlEntry> entries, std::optional<std::int32_t> topId);
  [[nodiscard]] bool openPopup(std::size_t index, std::vector<ContextMenuControlEntry> entries);
  void cancelPendingOpen();
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void syncFills();
  void openMenu(std::size_t item);

  wl_output* m_output = nullptr;
  ConfigService& m_config;
  CompositorPlatform& m_platform;
  RenderContext& m_renderContext;
  std::string m_barPosition;
  SessionBus* m_bus = nullptr;
  const AppMenuRegistrar* m_registrar = nullptr;
  bool m_island = false;
  Surface* m_barSurface = nullptr;
  bool m_attached = false;
  Glyph* m_arrow = nullptr;
  Box* m_divider = nullptr;
  bool m_task = false;
  bool m_keyboardOpen = false;
  LatestRequest m_pending;
  std::vector<Item> m_items;
  // Shared so popup callbacks hold them weakly: a deferred activation never reaches a newer app's client.
  std::shared_ptr<AppMenuSource> m_appMenu;
  bool m_itemsDirty = true;
  std::unique_ptr<ContextMenuPopup> m_menu;
  // A top menu the app is still preparing (dbusmenu AboutToShow and GetLayout): no popup yet, so it blocks nothing but
  // a rebuild of the items it names.
  struct PendingOpen {
    std::weak_ptr<AppMenuSource> source;
    std::int32_t topId = 0;
  };
  std::optional<PendingOpen> m_pendingOpen;
  // The item whose popup is open.
  std::size_t m_openItem = static_cast<std::size_t>(-1);
  float m_barWidth = 0.0F;
  float m_islandHeight = 0.0F;
  float m_menuSpace = 0.0F;
  bool m_switchingMenu = false;
  std::string m_appId;
  std::string m_appName;
  std::string m_windowId;
  std::string m_menuKey; // kind, then service and paths, or window id and serial
};
