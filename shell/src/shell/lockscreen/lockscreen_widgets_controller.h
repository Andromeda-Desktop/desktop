#pragma once

#include "config/config_types.h"
#include "platform/surface.h"
#include "shell/desktop/desktop_widget_services.h"
#include "ui/dialogs/layer_popup_host.h"
#include "wallpaper/wallpaper_depth.h"
#include "widgets/placed_widgets.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

struct wl_output;

namespace editor {
  enum class Tab : std::uint8_t;
}

class ConfigService;
class IpcService;
class LockEditor;
class LockScreen;
class LockscreenWidgetsHost;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;

using LockscreenWidgetsSnapshot = LockscreenWidgetsConfig;

struct LockscreenWidgetsControllerServices {
  DesktopWidgetServices widgets;
  LockScreen& lockScreen;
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
  // From the desktop side of the editor, whose tools stand where these come, with the same tab open.
  void enterEditFromDesktop(std::optional<editor::Tab> tab);
  // See LockEditor::setDesktopCallback.
  void setShowDesktopCallback(std::function<void(std::optional<editor::Tab>)> callback);
  void exitEdit();
  void toggleEdit();
  // The lock screen editor opened or closed.
  void setLockEditorOpenChangedCallback(std::function<void(bool)> callback);
  // See LockEditor::setDepthWallpaperCallback and LockEditor::onDepthMasksChanged.
  void setLockEditorDepthCallback(std::function<void(const std::string&)> callback);
  void onDepthMasksChanged();
  void setDepthStatus(std::function<std::optional<WallpaperDepth::Status>(const std::string& picture)> status);
  // See LockEditor.
  void setKeyboardPlace(std::function<std::optional<InputRect>(wl_output*)> place);
  void onKeyboardMoved();

  // The lock screen editor as the parent of a dialog.
  [[nodiscard]] std::optional<LayerPopupParentContext> popupParentContextForSurface(Surface* surface) const;
  [[nodiscard]] bool isEditing() const noexcept;
  bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);

private:
  void openEdit(std::optional<editor::Tab> tab, bool fromDesktop);
  void loadSnapshotFromConfig();
  void saveSnapshotToConfig();
  void applyVisibility();
  void handleConfigReload();
  static void normalizeSnapshot(LockscreenWidgetsSnapshot& snapshot, const WaylandConnection& wayland);
  // Fits the login boxes to the screens there are now; true when one the user has was moved or rebased. Every other
  // widget is placed by LockWidgetLayout, where it is drawn.
  static bool placeSnapshot(LockscreenWidgetsSnapshot& snapshot, const WaylandConnection& wayland);

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  LockScreen* m_lockScreen = nullptr;

  LockscreenWidgetsSnapshot m_snapshot;
  bool m_initialized = false;
  std::unique_ptr<LockscreenWidgetsHost> m_host;
  std::unique_ptr<LockEditor> m_lockEditor;
};
