#pragma once

#include "dock/dock_trash.h"
#include "config/config_types.h"
#include "dock/dock_settings.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "shell/chrome_edges.h"
#include "shell/chrome_leaving.h"
#include "shell/dock/dock_launch.h"
#include "shell/drag_hold.h"
#include "shell/focus/shell_focus.h"
#include "shell/tooltip/taskbar_preview.h"
#include "app_catalog/desktop_entry.h"
#include "system/icon_resolver.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

struct wl_output;

class DesktopFileOps;
class LiveActivities;
class DirectoryWatcher;

class CompositorPlatform;
class ConfigService;
class InputArea;
class IpcService;
class NotificationManager;
class RenderContext;
struct DragPoint;
struct PointerEvent;
class LinkService;
struct WaylandOutput;
struct wl_surface;
struct zwlr_foreign_toplevel_handle_v1;

namespace shelf { class Store; }
namespace shell::dock {
  struct DockInstance;
  struct DockItemAction;
  struct DockPopup;
} // namespace shell::dock

class Dock : public ShellFocusSurfaces {
public:
  Dock();
  ~Dock() override;

  // Keyboard reach: a dock is one row. While it holds the keyboard it stays shown, above fullscreen windows.
  [[nodiscard]] std::vector<Row> focusRows(wl_output* output) override;
  void holdKeyboard(wl_surface* surface, LayerShellKeyboard mode) override;
  // A dock laid out again or went.
  void setRowsChangedCallback(std::function<void()> callback) { m_rowsChangedCallback = std::move(callback); }

  bool initialize(
      CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext,
      const NotificationManager* notifications
  );
  void reload();
  void show();
  /// Tears down dock surfaces without changing config (e.g. lockscreen widget editor overlay).
  void suppressDisplay();
  void unsuppressDisplay();
  void onWorkspaceChanged();
  void scheduleSmartAutoHideReevaluation();
  void onBarPointer(const shell::PointerOnBar& pointer);
  void closeAllInstances();
  void onOutputChange();
  void refresh();
  void onTimeTick();
  // The bars a Focus leaves on screen (Bar::setFocusBars): a hidden one holds no dock.
  void setFocusBars(std::optional<std::vector<std::string>> names);
  void toggleVisibility();
  void requestLayout();
  void requestRedraw();
  // The open preview and item menu, routed before every other shell surface so an outside press always closes them.
  bool onPopupPointerEvent(const PointerEvent& event);
  bool onPointerEvent(const PointerEvent& event);
  [[nodiscard]] std::vector<wl_surface*> surfaces() const;

  void registerIpc(IpcService& ipc);
  /// Enables the Trash cell: drops go to `ops`, and `watcher` reports when the Trash gains or loses files.
  void setShelf(shelf::Store*, std::function<void()> visibilityChanged);
  void shelfChanged();
  bool visibleOn(wl_output*) const;
  // The room a dock keeps free at the bottom of an output; 0 without one there.
  [[nodiscard]] int reservedBottom(wl_output* output) const;
  // How far up from the output's lower or right end a shown dock reaches, without what other surfaces reserve there.
  [[nodiscard]] float bottomReach(wl_output* output) const;
  [[nodiscard]] float rightReach(wl_output* output) const;
  // The resting place of the dock on this output and its edge, whether it shows or hides just now, without what other
  // surfaces reserve there.
  struct RestPlace {
    shell::ChromeRect rect;
    DockEdge edge = DockEdge::Bottom;
  };
  [[nodiscard]] std::optional<RestPlace> restPlace(wl_output* output) const;
  void setFileOps(DesktopFileOps* ops, DirectoryWatcher* watcher);
  void setLiveActivities(const LiveActivities* activities) { m_activities = activities; }
  void setLinkProvider(std::function<LinkService*()> link) { m_link = std::move(link); }
  // The Trash for the bar's symbol, which stands in for the dock's cell while the dock lives in the panel.
  [[nodiscard]] shell::dock::TrashAccess& trashAccess() noexcept { return m_trashAccess; }

private:
  void pruneCachedToplevelHandles();
  void syncInstances();
  [[nodiscard]] bool outputAllowed(const WaylandOutput& output) const;
  void createInstance(const WaylandOutput& output);
  [[nodiscard]] shell::ChromeTransition::Hooks transitionHooks();
  // Takes the instance out of every lookup and input path, then lets the transition animate it out and destroy it.
  // True when it was destroyed at once (no motion, or nothing to animate).
  [[nodiscard]] bool retireInstance(std::unique_ptr<shell::dock::DockInstance> instance);
  // Every instance leaves; none arrives until the next syncInstances.
  void retireAllInstances();
  // The state closeAllInstances clears besides the instance list itself.
  void releaseInstanceState();
  [[nodiscard]] bool animateRetiringOut(shell::ChromeTransition::Id id, shell::ChromeTransition::Finish finish);
  void beginArrival(shell::dock::DockInstance& instance);
  // Drop any references the dock keeps to an instance (surface map, hovered, popup owner)
  // before the instance is destroyed. Safe to call multiple times.
  void detachInstanceState(shell::dock::DockInstance& inst);
  bool syncInstanceModel(shell::dock::DockInstance& instance);
  void rebuildItems(shell::dock::DockInstance& instance);
  void updateVisuals(shell::dock::DockInstance& instance);
  void updateHoverZoomPointer(shell::dock::DockInstance& instance, float sceneX, float sceneY);
  void clearHoverZoomPointer(shell::dock::DockInstance& instance);
  void activateOrLaunchItem(shell::dock::DockInstance& instance, const shell::dock::DockItemAction& action);
  void tryFulfillPendingLaunchFocus();
  void openItemMenu(shell::dock::DockInstance& instance, const shell::dock::DockItemAction& action);
  void closeItemMenu();
  void beginDrag(shell::dock::DockInstance& instance, std::size_t index, float mainPos);
  void updateDrag(shell::dock::DockInstance& instance, float mainPos);
  void endDrag(shell::dock::DockInstance& instance, bool commit);
  void reevaluateSmartAutoHide();
  void openTrash(wl_output* output);
  // Outputs whose dock lives in a panel, as `outputAllowed` last saw them.
  [[nodiscard]] std::vector<std::string> outputsInPanel() const;
  void openDockMenu(shell::dock::DockInstance& instance, bool onTrash);
  void onTrashChanged();
  void sendWindowRectangles(shell::dock::DockInstance& instance);

  CompositorPlatform* m_platform = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  const NotificationManager* m_notifications = nullptr;
  std::unordered_map<std::string, std::array<int, 4>> m_sentRects; // window identifier -> last window_icon box sent
  DockSettings m_lastDockConfig{};
  ShadowStyle m_lastShadow;
  std::vector<std::string> m_lastBarLayerStack;
  float m_lastUiScale = 1.0F;
  float m_lastCornerRadiusScale = 1.0F;
  IconResolver m_iconResolver;
  LatestRequest m_launchFocus;
  std::vector<shell::dock::LaunchObservation> m_launches;
  Timer m_launchTimer;
  void cancelLaunches();
  void scheduleLaunchDeadline();
  [[nodiscard]] bool launchOriginCurrent(const shell::dock::LaunchObservation& launch) const;

  std::unordered_map<std::string, zwlr_foreign_toplevel_handle_v1*> m_lastActiveHandleByAppIdLower;
  std::unordered_map<std::string, std::string> m_lastActiveIdentifierByAppIdLower;
  std::vector<std::unique_ptr<shell::dock::DockInstance>> m_instances;
  // Docks a reload replaced while they animate out; never searched by lookups. m_transition is declared after the list
  // it destroys from.
  shell::ChromeLeaving<shell::dock::DockInstance> m_retiring;
  shell::ChromeTransition m_transition;
  // A reload is recreating docks: the instances created meanwhile arrive with motion.
  bool m_arrivalsEnabled = false;
  std::unordered_map<wl_surface*, shell::dock::DockInstance*> m_surfaceMap;
  shell::dock::DockInstance* m_hoveredInstance = nullptr;
  shell::dock::DockInstance* m_popupOwnerInstance = nullptr; // instance that owns the current open popup
  shell::dock::DockInstance* m_previewInstance = nullptr;    // instance whose layer surface parents m_preview
  std::unique_ptr<shell::dock::DockPopup> m_itemMenu;        // right-click context menu
  // Window previews on hover (board desktop-menus.html B), shared with the taskbar.
  void onItemHover(shell::dock::DockInstance& instance, InputArea* area);
  void openItemPreview(shell::dock::DockInstance* instance, const std::string& idLower);
  void updateItemPreview(shell::dock::DockInstance& instance, const std::string& idLower);
  // A drag from any app over the dock; null when it left. Resting on an app opens it, so the drop can go in its window.
  void dragOver(shell::dock::DockInstance& instance, const DragPoint* at);
  void openHeldItem(shell::dock::DockInstance* instance, const std::string& idLower);
  void closePreviewSoon(std::chrono::milliseconds grace);
  // Closes a preview kept up under an opening item menu: at the menu's first frame or when the menu goes first.
  void finishPreviewHandoff();
  // Whether an open menu or preview of this dock keeps it on the screen.
  [[nodiscard]] bool popupHolds(const shell::dock::DockInstance& instance) const;
  // Hides an auto-hiding dock that the pointer left, now that its menu or preview is gone.
  void hideAfterPopup(shell::dock::DockInstance& instance);
  std::unique_ptr<TaskbarPreview> m_preview;
  bool m_pendingPreviewHandoff = false;
  Timer m_previewOpenTimer;
  Timer m_previewCloseTimer;
  shell::DragHold m_dragHold;
  Signal<>::ScopedConnection m_appIconColorizeConn;
  bool m_overlayDisplaySuppressed = false;
  bool m_smartAutoHideReevalQueued = false;
  shelf::Store* m_shelf = nullptr;
  std::function<void()> m_visibilityChanged;
  std::vector<std::string> m_lastInPanel;
  std::optional<std::vector<std::string>> m_focusBars;
  shell::dock::TrashAccess m_trashAccess;
  std::function<void()> m_rowsChangedCallback;
  DesktopFileOps* m_fileOps = nullptr;
  const LiveActivities* m_activities = nullptr;
  std::function<LinkService*()> m_link;
  bool m_trashFull = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
