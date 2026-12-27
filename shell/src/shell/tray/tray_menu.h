#pragma once

#include "core/timer_manager.h"
#include "dbus/tray/tray_service.h"
#include "ui/controls/context_menu_popup.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class RenderContext;
class WaylandConnection;
struct PointerEvent;

// What the menu takes from the tray widget's settings.
struct TrayMenuSettings {
  bool drawer = false;
  std::vector<std::string> pinned;
};

// The dbusmenu of a tray item in the shell's menu: it loads the rows, keeps them current while the menu is open and
// tells the app what opened, closed and was picked.
class TrayMenu {
public:
  TrayMenu() = default;
  ~TrayMenu();
  TrayMenu(const TrayMenu&) = delete;
  TrayMenu& operator=(const TrayMenu&) = delete;

  // `settings` answers for `config` as it is at the call.
  void initialize(
      WaylandConnection& wayland, ConfigService* config, TrayService* tray, RenderContext* renderContext,
      std::function<TrayMenuSettings()> settings
  );
  void onTrayChanged();

  void toggleForItem(const std::string& itemId, float contentScale, const TrayMenuAnchor& anchor);
  void close();
  void setClosedCallback(std::function<void()> callback);
  [[nodiscard]] bool isOpen() const noexcept { return m_open; }

  [[nodiscard]] bool onPointerEvent(const PointerEvent& event);

private:
  // A submenu row the user opened: its rows on screen, or the call that shows them once the app sends some.
  struct Submenu {
    std::int32_t parentId = 0;
    std::vector<TrayMenuEntry> rows;
    ContextMenuPopup::SubmenuReady waiting;
  };

  [[nodiscard]] std::vector<TrayMenuEntry> loadRows();
  void refreshRows();
  void retryRows(int attempt);
  void openPopup(float contentScale, const TrayMenuAnchor& anchor);
  void loadSubmenu(std::int32_t parentId, ContextMenuPopup::SubmenuReady ready);
  void submenuClosed(std::int32_t parentId);
  void dismissed();
  void activate(std::int32_t entryId);
  void notifyClosed(std::int32_t entryId);
  [[nodiscard]] std::optional<TrayItemInfo> activeTrayItem() const;
  [[nodiscard]] bool activeItemPinned() const;
  bool toggleActiveItemPinned();

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  TrayService* m_tray = nullptr;
  RenderContext* m_renderContext = nullptr;
  std::function<TrayMenuSettings()> m_settings;

  std::unique_ptr<ContextMenuPopup> m_menu;
  bool m_open = false;
  std::string m_activeItemId;
  std::vector<TrayMenuEntry> m_rows;
  std::vector<Submenu> m_submenus;
  std::string m_lastClosedItemId;
  std::chrono::steady_clock::time_point m_lastCloseTime;

  Timer m_retryTimer;
  std::function<void()> m_closedCallback;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
