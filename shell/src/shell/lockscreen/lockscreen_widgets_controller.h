#pragma once

#include "config/config_types.h"
#include "shell/desktop/desktop_widget_layout.h"
#include "shell/desktop/desktop_widget_services.h"
#include "ui/dialogs/layer_popup_host.h"
#include "widgets/placed_widgets.h"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

class Bar;
class ConfigService;
class Dock;
class DesktopWidgetsController;
class IpcService;
class LockEditor;
class LockScreen;
class DesktopWidgetsEditor;
class LockscreenWidgetsHost;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;

using LockscreenWidgetsSnapshot = LockscreenWidgetsConfig;

struct LockscreenWidgetsControllerServices {
  DesktopWidgetServices widgets;
  LockScreen& lockScreen;
  Bar& bar;
  Dock& dock;
  DesktopWidgetsController* desktopWidgets = nullptr;
};

class LockscreenWidgetsController {
public:
  LockscreenWidgetsController();
  ~LockscreenWidgetsController();

  LockscreenWidgetsController(const LockscreenWidgetsController&) = delete;
  LockscreenWidgetsController& operator=(const LockscreenWidgetsController&) = delete;

  void initialize(const LockscreenWidgetsControllerServices& services);

  // The snapshot a lock shows for this config on these outputs, as the controller loads it, without saving it.
  // Widgets off leaves an empty snapshot: the host then plays only a live wallpaper.
  [[nodiscard]] static LockscreenWidgetsSnapshot
  lockSnapshot(const LockscreenWidgetsConfig& config, const WaylandConnection& wayland);

  void registerIpc(IpcService& ipc);
  void onLockStateChanged();
  void onOutputChange();
  void onSecondTick();
  // See LockscreenWidgetsHost::setStreamsPaused.
  void setStreamsPaused(bool powerSaver, std::unordered_map<std::string, bool> outputPower);
  // True when a visible widget renders a value that changes every second.
  [[nodiscard]] bool wantsSecondTicks() const;
  void requestLayout();
  void requestRedraw();

  void enterEdit();
  void exitEdit();
  void toggleEdit();
  // The lock screen editor (v2) opened or closed.
  void setLockEditorOpenChangedCallback(std::function<void(bool)> callback);
  // See LockEditor::setDepthWallpaperCallback and LockEditor::onDepthMasksChanged.
  void setLockEditorDepthCallback(std::function<void(const std::string&)> callback);
  void onDepthMasksChanged();
  void setOnEnterEditCallback(std::function<void()> callback);
  void setOnExitEditCallback(std::function<void()> callback);

  [[nodiscard]] bool isEditing() const noexcept;
  [[nodiscard]] std::optional<LayerPopupParentContext> popupParentContextForSurface(Surface* surface) const;
  [[nodiscard]] std::optional<LayerPopupParentContext> fallbackPopupParentContext() const;
  bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);

private:
  void loadSnapshotFromConfig();
  void saveSnapshotToConfig();
  void applyVisibility();
  void handleConfigReload();
  static void normalizeSnapshot(LockscreenWidgetsSnapshot& snapshot, const WaylandConnection& wayland);
  // Fits the widgets to the screens there are now; true when one the user has was moved or rebased.
  static bool placeSnapshot(LockscreenWidgetsSnapshot& snapshot, const WaylandConnection& wayland);

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  LockScreen* m_lockScreen = nullptr;
  Bar* m_bar = nullptr;
  Dock* m_dock = nullptr;
  DesktopWidgetsController* m_desktopWidgets = nullptr;
  RenderContext* m_renderContext = nullptr;

  LockscreenWidgetsSnapshot m_snapshot;
  desktop_widgets::PlacementMapper m_placementMapper;
  bool m_initialized = false;
  std::function<void()> m_onEnterEdit;
  std::function<void()> m_onExitEdit;
  std::unique_ptr<LockscreenWidgetsHost> m_host;
  std::unique_ptr<DesktopWidgetsEditor> m_editor;
  std::unique_ptr<LockEditor> m_lockEditor;
};
