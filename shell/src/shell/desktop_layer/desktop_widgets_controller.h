#pragma once

#include "config/config_types.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget_services.h"
#include "shell/desktop_layer/edit/widget_edit_overlay.h"
#include "shell/desktop/wallpaper_mask.h"
#include "shell/desktop/widget_layout.h"
#include "wallpaper/wallpaper_depth.h"
#include "widgets/placed_widgets.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

namespace editor {
  enum class Tab : std::uint8_t;
}

class CompositorPlatform;
class ContextMenuPopup;
class DesktopWidgetsHost;
class IpcService;
class LayerSurface;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct DesktopWidgetMenuRequest;
struct WaylandOutput;
struct wl_output;

struct DesktopWidgetsControllerServices {
  DesktopWidgetServices widgets;
  // Ends the lock screen's layout editor if it is open: one editor at a time.
  std::function<void()> closeLockEditor;
  // A short notice with an Undo.
  std::function<void(std::string text, std::function<void()> undo)> notice;
};

class DesktopWidgetsController {
public:
  DesktopWidgetsController();
  ~DesktopWidgetsController();

  DesktopWidgetsController(const DesktopWidgetsController&) = delete;
  DesktopWidgetsController& operator=(const DesktopWidgetsController&) = delete;

  void initialize(const DesktopWidgetsControllerServices& services);

  void registerIpc(IpcService& ipc);
  void onOutputChange();
  // Puts the widgets above a surface that joined the desktop layer. The editor keeps its own order.
  void restack();
  void onSecondTick();
  // True when a visible widget renders a value that changes every second.
  [[nodiscard]] bool wantsSecondTicks() const;
  void requestUpdate();
  void requestLayout();
  void requestRedraw();
  void setWallpaperMask(std::uint64_t ownerId, const std::string& outputName, std::optional<OutputWallpaperMask> mask);
  void clearWallpaperMasks(std::uint64_t ownerId);
  // The wallpapers whose foreground may stand in front of a clock shown now.
  [[nodiscard]] std::vector<std::string> depthWallpapers() const;
  void setDepthWallpapersChanged(std::function<void()> callback);
  void onDepthMasksChanged();
  void setDepthStatus(std::function<std::optional<WallpaperDepth::Status>(const std::string& picture)> status);

  void enterEdit();
  // From the lock screen side of the editor, whose tools stand where these come, with the same tab open.
  void enterEditFromLockScreen(std::optional<editor::Tab> tab);
  void exitEdit();
  void toggleEdit();
  void setOnEnterEditCallback(std::function<void()> callback);
  void setOnExitEditCallback(std::function<void()> callback);
  // The user goes to the lock screen side; this one stays open under it.
  void setShowLockScreenCallback(std::function<void(std::optional<editor::Tab>)> callback);
  // The first frame of the editor is drawn.
  void setEditShownCallback(std::function<void()> callback);

  /// Ephemeral, IPC-driven runtime visibility override layered on top of the saved
  /// `desktop_widgets.enabled` setting (in the spirit of the bar's bar-show/bar-hide/bar-toggle, but
  /// bidirectional). The override is never persisted and resets to FollowConfig on restart, leaving
  /// the user's saved preference untouched. ForceShown reveals widgets even when the setting is
  /// disabled -- this is what lets opt-in workflows (saved default off, revealed on demand by e.g. a
  /// peek-desktop keybind) work without rewriting overrides.toml. Hiding tears down the widget
  /// instances (applyVisibility -> host->hide()), so it also stops their rendering/compute.
  enum class RuntimeVisibility : std::uint8_t { FollowConfig, ForceShown, ForceHidden };
  void setRuntimeVisibility(RuntimeVisibility visibility);
  void toggleRuntimeVisibility();
  [[nodiscard]] bool isEffectivelyVisible() const noexcept;

  [[nodiscard]] bool isEditing() const noexcept;
  // Locking ends edit mode, and it cannot be entered until the session is unlocked.
  void setSessionLocked(bool locked);
  bool onPointerEvent(const PointerEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);
  bool dropFilesAt(wl_output* output, float x, float y, const std::vector<std::filesystem::path>& paths);

private:
  void openEdit(std::optional<editor::Tab> tab, bool fromLockScreen);
  void loadFromConfig();
  // Saves the layout when it differs from what was last read or saved, or a save failed since. Without `userEdit`
  // only a layout the overrides already hold is written. False when it could not be written.
  bool saveLayout(bool userEdit, const DesktopWidgetsGridState& grid);
  void onSaveFailed();
  // Lays the widgets out again on the current screens, once, on the next main loop turn.
  void scheduleRelayout();
  void relayout();
  [[nodiscard]] std::vector<desktop_widgets::LayoutScreen> layoutScreens() const;
  // Asks for the work areas of each added output, once the surfaces reserving space on it are shown. Runs after the
  // bar and dock made theirs.
  void requestWorkAreas();
  void askWorkAreas(std::uint32_t outputName);
  // The part of the output no bar or dock takes; nullopt until the compositor has said.
  [[nodiscard]] std::optional<desktop_widgets::WidgetBox> workAreaOf(const WaylandOutput& output) const;
  [[nodiscard]] std::vector<WidgetEditOverlay::Screen> editScreens() const;
  void writeWidgetSetting(const std::string& id, const std::string& key, WidgetSettingValue value);
  // A widget on the desktop, outside edit mode.
  void moveWidget(const std::string& id, const std::string& screen, float x, float y);
  void resizeWidget(const std::string& id, desktop_widgets::WidgetSize size);
  void removeWidget(const std::string& id);
  // Writes the layout after such a change and shows it.
  void layoutEdited();
  void openWidgetMenu(const DesktopWidgetMenuRequest& request);
  void applyVisibility();
  void handleConfigReload();
  void syncWallpaperMasks();
  void pruneWallpaperMasks();
  [[nodiscard]] bool runtimeWantsVisible() const noexcept;
  [[nodiscard]] float uiScale() const;
  // What a clock or a text takes on `screen`; a clock saved without a size takes one from `box` into its settings.
  [[nodiscard]] std::optional<desktop_widgets::WidgetExtent> clockSize(
      GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box
  ) const;
  // Gives a clock or a text the size with which it fills `box`.
  void fitClock(
      GridWidgetState& widget, const desktop_widgets::LayoutScreen& screen, const desktop_widgets::WidgetBox& box
  ) const;

  // A clock takes a day of texts to measure, and a slider asks for the same one several times per step.
  struct ClockMeasured {
    desktop_clock::Settings settings;
    bool hour24 = false;
    float outputScale = 1.0F;
    float scale = 1.0F;

    bool operator==(const ClockMeasured&) const = default;
  };

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  std::function<void()> m_closeLockEditor;
  CompositorPlatform* m_platform = nullptr;
  RenderContext* m_renderContext = nullptr;

  // The last few measured; a new config may change the language of the date.
  mutable std::vector<std::pair<ClockMeasured, desktop_widgets::WidgetExtent>> m_clockSizes;
  desktop_widgets::WidgetLayout m_layout;
  // The desktop section as the config last held it, and as it was last read into the layout or handed to a save.
  DesktopWidgetsConfig m_configSeen;
  DesktopWidgetsConfig m_requested;
  // m_requested is not on disk.
  bool m_unsaved = false;
  bool m_loaded = false;
  bool m_sessionLocked = false;
  bool m_relayoutPending = false;
  float m_uiScale = 1.0F;
  // Outputs (registry names) whose work area was asked for, and those it is in for: only these are laid out.
  std::unordered_set<std::uint32_t> m_askedOutputs;
  std::unordered_set<std::uint32_t> m_answeredOutputs;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  OutputWallpaperMaskMap m_wallpaperMasks;
  bool m_initialized = false;
  RuntimeVisibility m_runtimeVisibility = RuntimeVisibility::FollowConfig;
  // Last-seen saved desktop_widgets.enabled; an explicit transition clears the runtime override.
  bool m_lastEnabled = false;
  std::function<void()> m_onEnterEdit;
  std::function<void()> m_onExitEdit;
  std::function<void(std::optional<editor::Tab>)> m_showLockScreen;
  std::function<void()> m_onEditShown;
  std::function<void(std::string, std::function<void()>)> m_notice;
  std::unique_ptr<DesktopWidgetsHost> m_host;
  // Edit mode's surfaces; it uses the layout and the host above, and goes first.
  std::unique_ptr<WidgetEditOverlay> m_overlay;
  // On a widget's surface, so it goes before them.
  std::unique_ptr<ContextMenuPopup> m_menu;
  // The surface the menu is on.
  const LayerSurface* m_menuSurface = nullptr;
};
