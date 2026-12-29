#pragma once

#include "app_catalog/desktop_entry.h"
#include "compositors/compositor_platform.h"
#include "compositors/window_state.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_area.h"
#include "shell/bar/widget.h"
#include "shell/bar/widgets/dock_pill_motion.h"
#include "shell/bar/widgets/front_window.h"
#include "shell/clock_icon.h"
#include "shell/drag_hold.h"
#include "system/icon_resolver.h"
#include "tokens/bar.h"
#include "ui/controls/context_menu.h"
#include "ui/palette.h"
#include "ui/popup_parent.h"
#include "ui/style.h"

#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class AppMenuRows;
class ContextMenuPopup;
class ConfigService;
class Box;
class Flex;
class InputArea;
class Label;
class LiveActivities;
class DockMorePopup;
class Surface;
class NotificationManager;
class ProgressBar;
class TaskbarPreview;
class WindowMenuWidget;
class TaskbarWidgetTestAccess;
struct DragPoint;
struct PointerEvent;
struct wl_output;
struct wl_surface;
struct zwlr_foreign_toplevel_handle_v1;

enum class WorkspaceLabelPlacement {
  Corner,
  Centered,
  Inside,
};

enum class WorkspaceGroupContent {
  Icons,
  Count,
  Dots,
};

// Windows 11 "Combine taskbar buttons".
enum class TaskbarCombine {
  Always,
  WhenFull,
  Never,
};

struct TaskbarFit {
  // Task indices to show, in strip order.
  std::vector<std::size_t> visible;
  // True when the rest fold into one trailing "..." tile that also needs one slot of the room.
  bool overflow = false;
  std::optional<std::size_t> menuSlot;
};

// Which of `count` tiles of `pitch` (tile plus `gap`) fit in `room`. When they do not all fit, one slot goes to the
// overflow tile and the active tile (if any) takes the last visible slot.
[[nodiscard]] TaskbarFit fitTaskbarTiles(
    std::size_t count, float room, float pitch, float gap, std::optional<std::size_t> activeIndex,
    float menuWidth = 0.0F
);

// icon_scale counts from Style::baseGlyphSize; unset, an app icon draws at the bar's icon size.
[[nodiscard]] inline float taskbarBarIconScale() noexcept { return Tokens::componentBarIcon / Style::baseGlyphSize; }

struct TaskbarWidgetOptions {
  bool groupByWorkspace = false;
  bool showAllOutputs = false;
  bool onlyActiveWorkspace = false;
  bool showWorkspaceLabel = true;
  WorkspaceLabelPlacement workspaceLabelPlacement = WorkspaceLabelPlacement::Corner;
  WorkspaceGroupContent workspaceGroupContent = WorkspaceGroupContent::Icons;
  ColorSpec workspaceGroupActiveBorderColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec workspaceGroupInactiveBorderColor = colorSpecFromRole(ColorRole::Stroke);
  bool hideEmptyWorkspaces = false;
  std::vector<std::string> hiddenWorkspaces;
  bool workspaceGroupCapsule = true;
  bool focusedOutputOnly = false;
  bool minimal = false;
  bool groupSingleIconPerApp = false;
  bool showActiveIndicator = true;
  ColorSpec activeIndicatorColor = colorSpecFromRole(ColorRole::Accent);
  float activeOpacity = 1.0F;
  float inactiveOpacity = 1.0F;
  float iconScale = taskbarBarIconScale();
  bool preferSymbolicIcons = false;
  int itemSpacing = 4;
  std::vector<std::string> pinned;
  float pinnedOpacity = 0.5F;
  ColorSpec focusedColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec occupiedColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec emptyColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec urgentColor = colorSpecFromRole(ColorRole::Danger);
  bool showRunning = true;
  bool showWindowTitle = false;
  int windowTitleMaxWidth = 100;
  int taskbarMaxWidth = 8192;
  // Square cell per button in logical px; 0 = the icon plus a thin pad.
  int cellSize = 0;
  // A 16 x 3 capsule under every running button (accent on the focused one) instead of the focused dot.
  bool runningBar = false;
  // Hovering a running button for 400 ms shows its windows' previews instead of a tooltip.
  bool windowPreviews = false;
  // One button per app: it marks the app focused when any of its windows is.
  TaskbarCombine combineApps = TaskbarCombine::Never;
  // The dock as a pill of its own in an islands bar (dock_panel.h): one place per app that never moves, a mark for an app
  // open here or on another workspace, its unread count, and "+N" for the apps without room.
  bool dock = false;
  // How large the dock draws the icon under the pointer; 1: it stays as it is. The pill holds it to its own height.
  float dockMagnification = 1.0F;
};

struct TaskbarWidgetContext {
  std::string barPosition;
  std::string barName;
  // Config key for [widget.<name>] overrides.
  std::string widgetName;
  const LiveActivities* activities = nullptr;
  // Where the pinned apps are saved; empty: this widget's own `pinned`.
  std::vector<std::string> pinnedPath = {};
  // The unread counts on a dock's icons.
  const NotificationManager* notifications = nullptr; // the progress under an app's icon
};

class TaskbarWidget : public Widget {
public:
  TaskbarWidget(
      CompositorPlatform& platform, ConfigService& config, wl_output* output, TaskbarWidgetOptions options,
      TaskbarWidgetContext context
  );
  ~TaskbarWidget() override;

  void create() override;
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event) override;
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  [[nodiscard]] bool isDock() const noexcept { return m_configOptions.dock; }
  [[nodiscard]] bool isWholeIsland() const noexcept override { return isDock(); }
  [[nodiscard]] IslandSwell islandSwell() const noexcept override {
    return {.start = m_motion.swell().start, .end = m_motion.swell().end};
  }
  [[nodiscard]] bool noGapAroundMe() const noexcept override { return isDock(); }
  // For the dock-apps message: a line for each place, "app|state|unread|x,y".
  [[nodiscard]] std::string describeDock() const;
  // How far an icon under the pointer may stand out of the dock's pill, away from its mark.
  [[nodiscard]] static float dockIconOverhang() noexcept;
  // What a dock's pill adds to its places, both ends together.
  [[nodiscard]] float endRoom() const noexcept;
  // A drag from any app over the bar `surface`, in its coordinates; null when it left. Resting on an app opens it, so the
  // drop can go in its window.
  void dragOver(const DragPoint* at, wl_surface* surface);
  [[nodiscard]] bool vacant() const noexcept override { return isDock() && m_tasks.empty(); }
  // The app a file held at the bar's (x, y) would open with, and what a drop there does.
  [[nodiscard]] std::optional<DesktopEntry> appTakingFilesAt(float x, float y) const;
  bool openWithFiles(const DesktopEntry& entry, const std::string& uriList);
  // Steps through whatever this taskbar shows: workspace groups when grouping, else tasks.
  void cycleAdjacent(int direction);
  // Width the flat strip may take on a horizontal bar before the rest of the bar overlaps; infinity is unbounded.
  // True when it changed: lay the widget out.
  [[nodiscard]] bool setStripRoom(float room);
  void setAppMenu(std::unique_ptr<WindowMenuWidget> menu);
  [[nodiscard]] bool toggleAppMenu();
  [[nodiscard]] float minMenuRoom() const;

private:
  friend class TaskbarWidgetTestAccess;

  struct TaskModel {
    std::uintptr_t handleKey = 0;
    std::uint64_t order = 0;
    std::string appId;
    std::string idLower;
    std::string startupWmClassLower;
    std::string nameLower;
    std::string appIdLower;
    std::string title;
    // Desktop entry name, shown while the title is blank. Display only; window and workspace
    // matching stay on title.
    std::string displayName;
    ResolvedIcon icon;
    std::string workspaceKey;
    std::string workspaceWindowId;
    // Authoritative compositor window identity for focus/close actions.
    // Unlike workspaceWindowId, never rewritten by workspace-placement
    // reconciliation. Empty on compositors without exact identity.
    std::string exactWindowId;
    // Desktop entry id used for pin persistence / launch (empty for unmatched windows).
    std::string desktopEntryId;
    std::uint64_t workspaceOrder = std::numeric_limits<std::uint64_t>::max();
    std::size_t instanceCount = 1;
    // A window of it is on a workspace that shows now.
    bool here = true;
    std::size_t unread = 0;
    bool active = false;
    // Pinned flat-strip slot (empty when not running). Ignored while group_by_workspace is on.
    bool pinned = false;
    bool running = true;
    zwlr_foreign_toplevel_handle_v1* firstHandle = nullptr;
    std::optional<WindowMinimizeState> minimizeState;
    std::size_t minimizedCount = 0;
  };

  struct WorkspaceModel {
    Workspace workspace;
    std::string key;
    std::string label;
    wl_output* hostOutput = nullptr;
  };

  struct PendingWorkspaceTransition {
    std::string targetWorkspaceKey;
    std::uint8_t votes = 0;
  };

  struct ModelComparison {
    bool layoutEqual = false;
    // Meaningful only when layoutEqual is true and the existing task tiles will be retained.
    bool titlesChanged = false;
    bool activesChanged = false;
    bool minimizeStatesChanged = false;
  };

  struct TaskRef {
    std::size_t index = 0;
    std::uint64_t generation = 0;
  };

  struct TaskTile {
    std::size_t taskIndex = 0;
    InputArea* area = nullptr;
    // It stands for every window of its app, not for one.
    bool wholeApp = false;
    // Flat mode with visible titles; null otherwise.
    Label* titleLabel = nullptr;
    // Present when m_showActiveIndicator; visibility tracks task.active.
    Box* activeIndicator = nullptr;
    // Running-bar mode: the fill_1 cell behind the focused app's button.
    Box* activeCell = nullptr;
    // Running-bar mode: how far the app's work is, in place of the running bar.
    ProgressBar* progress = nullptr;
    Box* hoverBox = nullptr;
    // A dock's unread count.
    Box* badge = nullptr;
    Label* badgeLabel = nullptr;
    Node* icon = nullptr;
    // Names a dock's place across rebuilds of the strip.
    std::string place = {};
  };

  // Gesture state for drag-to-reorder of pinned tiles in the flat strip. Holds no obligation to
  // restore the scene: that lives in m_dragFloatTile / m_dragSpacer, so resetting a gesture can
  // never leave a tile stranded outside the layout flow.
  struct DragState {
    bool active = false;
    bool armed = false; // hold fired; goes active on the next motion
    bool touch = false; // a finger is never still: it must travel after the hold too
    std::size_t sourceIndex = 0;
    std::size_t targetIndex = 0;
    // m_taskVersion when the drag began; a rebuild invalidates the indices above.
    std::uint64_t generation = 0;
    // Pointer position along the strip's layout axis: x when horizontal, y when vertical.
    float startMain = 0.0F;
    float currentMain = 0.0F;
    // The held tile; also the "this tile owns the gesture" marker for motion and cancel.
    InputArea* area = nullptr;
    // Resting position of the held tile, captured before it left the layout flow.
    float restMain = 0.0F;
    float restCross = 0.0F;
    std::size_t pinnedCount = 0; // pin count when the drag began; bounds the travel range
    Timer holdTimer;
  };

  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;

  void rebuild(Renderer& renderer);
  void clearChildren(Flex* flex) const;
  void buildTaskButtons(Renderer& renderer);
  void syncWorkspaceGroupingCapability();
  [[nodiscard]] static std::string toLower(const std::string& value);
  [[nodiscard]] static const std::string& displayTitle(const TaskModel& task) noexcept;
  [[nodiscard]] static std::string workspaceLabel(const Workspace& workspace, std::size_t index);
  [[nodiscard]] static ModelComparison compareModels(
      bool groupByWorkspace, const std::vector<TaskModel>& previousTasks,
      const std::vector<WorkspaceModel>& previousWorkspaces, const std::vector<TaskModel>& nextTasks,
      const std::vector<WorkspaceModel>& nextWorkspaces
  );
  void buildDesktopIconIndex();
  [[nodiscard]] ResolvedIcon resolveIcon(const std::string& appId, const std::string& iconNameOrPath);
  void openTaskContextMenu(const TaskModel& task, InputArea& area, const std::vector<TaskRef>& members = {});
  // The dock's right-click menu opens with the app's own menus: the ones of its window in front, else of the window
  // the user had last. Read from the press on (`waiting`), and from the hover on for apps that take a moment.
  void readAppMenus(const TaskModel& task, bool waiting);
  [[nodiscard]] std::optional<ToplevelInfo> menuWindowForTask(const TaskModel& task) const;
  void addLateAppMenus();
  // A finger held on a dock icon opens its menu, as a right click does; moved on from there it sorts.
  void holdTouch(TaskRef ref, InputArea& area, const InputArea::PointerData& data);
  void openOverflowMenu(InputArea& area, std::vector<TaskRef> hidden);
  // Null while the shell has no render context.
  [[nodiscard]] ContextMenuPopup* taskMenuPopup();
  void openMenuBelowTile(InputArea& area, std::vector<ContextMenuControlEntry> entries);
  // combineWhenFull: the "when full" mode combines windows per app in this pass.
  void updateModels(bool combineWhenFull = false);
  // The pointer entered or left a task button: opens, moves or closes the window previews.
  void hoverTaskPreview(TaskRef ref, InputArea& area, bool entered);
  // Over the bar the pointer is on, or over `surface`.
  void openTaskPreview(TaskRef ref, PopupAnchorRect anchor, wl_surface* surface = nullptr);
  void closePreviewSoon();
  [[nodiscard]] std::string previewKey(const TaskModel& task) const;
  [[nodiscard]] const TaskTile* tileAt(float x, float y) const;
  [[nodiscard]] static std::string placeName(const TaskTile& tile, const TaskModel& task);
  void openHeldTile(const std::string& place, wl_surface* surface);
  // Running-bar mode (board desktop-layouts.html section 1): 6 x 4 label_3 bar, focused 16 x 4 accent on a fill_1 cell.
  // The progress under each icon, from what runs now.
  void syncProgress();
  // A dock's marks, counts and lens after the model changed.
  void syncDockTiles(Renderer& renderer);
  // Tells m_motion where a dock's places are after a layout.
  void placeDockTiles();
  [[nodiscard]] static std::string dockPlace(const TaskModel& task);
  // Whether the same places stand in the same order: what else a dock's apps do shows on their tiles as they are.
  [[nodiscard]] static ModelComparison
  compareDockModels(const std::vector<TaskModel>& previous, const std::vector<TaskModel>& next);
  // The pointer is over `area`, a place of the dock; and it may have left the pill.
  // Tells m_motion where the pointer is in the pill.
  void trackDockPointer(const PointerEvent& event);
  [[nodiscard]] bool onOwnSurface(const PointerEvent& event) const;
  void moveDockTile(const InputArea* area);
  void pressDockTile(const InputArea* area, bool down);
  void markWorkspacesShown(std::vector<TaskModel>& tasks, const std::vector<WorkspaceModel>& workspaces) const;
  void keepDockOrder(std::vector<TaskModel>& tasks) const;
  void openHiddenApps(InputArea& area);
  void styleRunningBar(Box& bar, Box* cell, bool active, float tileSize) const;
  void activateAdjacentWorkspace(int direction);
  void activateAdjacentTask(int direction);
  [[nodiscard]] bool activeWorkspaceIndex(std::size_t& index) const;
  [[nodiscard]] const std::vector<WorkspaceModel>& navigationWorkspaces() const noexcept;
  [[nodiscard]] wl_output* toplevelOutputFilter() const noexcept;
  [[nodiscard]] bool useMultiOutputWorkspaceKeys() const noexcept;
  [[nodiscard]] std::string workspaceKeyPrefixForOutput(wl_output* out) const;
  [[nodiscard]] wl_output* workspaceHostOutput(const WorkspaceModel& model) const noexcept;
  [[nodiscard]] bool workspaceUsesFocusedStyle(const WorkspaceModel& model) const noexcept;
  [[nodiscard]] ColorSpec workspaceFillColor(const WorkspaceModel& model) const;
  [[nodiscard]] ColorSpec workspaceTextColor(const WorkspaceModel& model) const;
  [[nodiscard]] static ColorSpec readableColorForFill(const ColorSpec& fill);
  [[nodiscard]] static ColorRole onRoleForFill(ColorRole fill);
  [[nodiscard]] static bool taskInWorkspaceGroup(const TaskModel& task, const WorkspaceModel& ws);
  [[nodiscard]] static const TaskModel*
  resolveTask(const std::vector<TaskModel>& tasks, TaskRef ref, std::uint64_t currentGeneration);
  [[nodiscard]] static std::string_view workspaceBindingWindowId(const TaskModel& task);
  [[nodiscard]] static ToplevelInfo toplevelInfoForTask(const TaskModel& task);
  [[nodiscard]] static bool allWindowsMinimized(const TaskModel& task);
  [[nodiscard]] static std::string
  taskTooltip(const TaskModel& task, std::size_t minimizedCount, std::size_t windowCount);
  void activateTaskModel(const TaskModel& task, bool primaryClick = false);
  void closeTaskModel(const TaskModel& task);
  void applyPinnedMerge(std::vector<TaskModel>& tasks);
  static void dropUnpinnedTasks(std::vector<TaskModel>& tasks, bool showRunning);
  void activateOrLaunchPinned(const TaskModel& task, bool primaryClick = true, wl_surface* origin = nullptr);
  void launchDesktopEntry(const TaskModel& task, bool preferNewWindow, wl_surface* origin);
  [[nodiscard]] std::vector<ToplevelInfo> windowsForTask(const TaskModel& task, bool* excluded = nullptr) const;
  [[nodiscard]] bool scopeWindowActions() const noexcept;
  static void filterActiveWorkspaceTasks(std::vector<TaskModel>& tasks, const std::vector<WorkspaceModel>& workspaces);
  static void combineAppTasks(std::vector<TaskModel>& tasks);
  using VisibleTaskWindows = std::unordered_map<std::uintptr_t, std::string>;
  [[nodiscard]] static VisibleTaskWindows visibleTaskWindows(const std::vector<TaskModel>& tasks);
  static void filterTaskWindows(
      std::vector<ToplevelInfo>& windows, const VisibleTaskWindows& visible, std::string_view workspaceKey
  );
  [[nodiscard]] bool windowScopeChanged(std::uintptr_t key, const VisibleTaskWindows& next) const;
  [[nodiscard]] const std::vector<std::string>& pinnedConfigIds() const noexcept;
  [[nodiscard]] bool reorderEnabled() const;
  [[nodiscard]] float pointerMainOnStrip(const InputArea& area, float localX, float localY) const;
  [[nodiscard]] std::size_t computeDragTargetIndex() const;
  [[nodiscard]] bool commitDragReorder();
  void beginDrag();
  void updateDragTarget();
  void moveDragTile();
  void endDrag(bool commit);
  void applyDragLayout();
  void glideSpacer(Box* spacer, float from, float to, bool leaving);
  void requestDragLayout();
  [[nodiscard]] static bool taskMatchesDesktopEntry(const TaskModel& task, const DesktopEntry& entry);
  void setEntryPinned(const DesktopEntry& entry, bool pinned);
  [[nodiscard]] std::optional<DesktopEntry> desktopEntryForTask(const TaskModel& task) const;

  CompositorPlatform& m_platform;
  ConfigService& m_configService;
  const LiveActivities* m_activities = nullptr;
  wl_output* m_output = nullptr;
  TaskbarWidgetOptions m_configOptions;
  bool m_groupByWorkspace = false;
  bool m_showAllOutputs = false;
  bool m_onlyActiveWorkspace = false;
  bool m_showWorkspaceLabel = true;
  WorkspaceLabelPlacement m_workspaceLabelPlacement = WorkspaceLabelPlacement::Corner;
  WorkspaceGroupContent m_workspaceGroupContent = WorkspaceGroupContent::Icons;
  ColorSpec m_workspaceGroupActiveBorder = colorSpecFromRole(ColorRole::Accent);
  ColorSpec m_workspaceGroupInactiveBorder = colorSpecFromRole(ColorRole::Stroke);
  bool m_hideEmptyWorkspaces = false;
  bool m_workspaceGroupCapsule = true;
  bool m_focusedOutputOnly = false;
  wl_output* m_lastFocusedOutput = nullptr;
  bool m_minimal = false;
  bool m_groupSingleIconPerApp = false;
  bool m_showActiveIndicator = true;
  ColorSpec m_activeIndicatorColor = colorSpecFromRole(ColorRole::Accent);
  float m_activeOpacity = 1.0F;
  float m_inactiveOpacity = 1.0F;
  float m_pinnedOpacity = 0.5F;
  ColorSpec m_focusedColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec m_occupiedColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec m_emptyColor = colorSpecFromRole(ColorRole::Accent);
  ColorSpec m_urgentColor = colorSpecFromRole(ColorRole::Danger);
  bool m_showWindowTitle = false;
  float m_windowTitleMaxWidth = 100.0;
  float m_taskbarMaxWidth = 8192.0;
  std::string m_barPosition;
  std::string m_barName;
  std::string m_widgetName;
  DragState m_drag;
  // Drag visuals, owned by the Layout phase and outliving the gesture: the tile currently lifted
  // out of the flow, and the placeholder holding its drop gap open (the strip owns the node).
  InputArea* m_dragFloatTile = nullptr;
  Box* m_dragSpacer = nullptr;
  // Gaps closing on the move spring after the drop slot moved on; removed when they settle.
  std::vector<Box*> m_leavingSpacers;
  // The reordered pin list, written when the drop glide ends.
  std::vector<std::string> m_pendingPinned;
  // Set by a committed drop: layout must hold the tile parked in its target gap until the deferred
  // pin-list write lands, otherwise it snaps back to the pre-write order for a frame.
  bool m_dragParked = false;
  bool m_suppressTileClick = false;
  // Guards deferred callbacks: writing the pin list reloads the bar, which destroys this widget.
  std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);

  float m_tilePitchMain = 0.0F; // Main-axis distance between adjacent tiles; set while building the flat strip.
  float m_tileGap = 0.0F;
  // The built strip hides tasks behind the overflow tile, so a change of the active task moves tiles.
  bool m_stripFolded = false;
  float m_stripRoom = std::numeric_limits<float>::infinity();
  bool m_rebuildPending = true;
  bool m_vertical = false;
  float m_containerWidth = 0.0F;
  float m_containerHeight = 0.0F;
  std::uint64_t m_textMetricsGeneration = 0;

  Flex* m_root = nullptr;
  Flex* m_taskStrip = nullptr;

  std::vector<TaskModel> m_tasks;
  VisibleTaskWindows m_visibleTaskWindows;
  // Retained controls resolve task indices only while this model generation matches.
  std::uint64_t m_taskVersion = 0;
  // Non-owning; cleared before task-strip children are destroyed.
  std::vector<TaskTile> m_taskTiles;
  std::vector<shell::ClockHands> m_clocks; // non-owning, cleared with m_taskTiles
  std::unique_ptr<WindowMenuWidget> m_appMenu;
  Node* m_menuTile = nullptr;
  float m_menuTileWidth = 0.0F;
  Box* m_menuCell = nullptr;
  std::vector<WorkspaceModel> m_workspaces;
  // Full workspace list before "hide empty" filtering; used for scroll navigation.
  std::vector<WorkspaceModel> m_allWorkspaces;
  std::unordered_map<std::uintptr_t, PendingWorkspaceTransition> m_pendingWorkspaceTransitions;
  std::unordered_map<std::string, std::size_t> m_groupedAppCycleCursor;
  std::unordered_map<std::string, std::string> m_appIconsByLower;
  std::unique_ptr<ContextMenuPopup> m_contextMenuPopup;
  std::unique_ptr<TaskbarPreview> m_preview;
  std::vector<std::string> m_pinnedPath;
  const NotificationManager* m_notifications = nullptr;
  // A dock's "+N": the apps without room, and its marks for the app in use and for unread ones.
  struct MoreTile {
    InputArea* area = nullptr;
    Box* dot = nullptr;
    std::vector<std::size_t> hidden;
  };
  MoreTile m_more;
  DockPillMotion m_motion;
  FrontWindow m_front;
  std::string m_dockSays; // the marks as drawn
  std::unique_ptr<DockMorePopup> m_morePopup;
  // The bar's surface while a menu opens from the card of hidden apps, which has the pointer then.
  Surface* m_menuParent = nullptr;
  struct AppMenus {
    std::string key; // names the menus in `rows`
    std::shared_ptr<AppMenuRows> rows;
    std::vector<std::string> recentWindows; // the last one in front first
    // The rows of a menu that opened before its app had answered.
    std::vector<ContextMenuControlEntry> waiting;
    std::chrono::steady_clock::time_point waitingUntil;
  };
  AppMenus m_appMenus;
  struct TouchHold {
    InputArea* area = nullptr;
    float x = 0.0F;
    float y = 0.0F;
    Timer timer;
  };
  TouchHold m_touchHold;
  Timer m_previewOpenTimer;
  Timer m_previewCloseTimer;
  shell::DragHold m_dragHold;
  std::vector<zwlr_foreign_toplevel_handle_v1*> m_contextMenuHandles;
  zwlr_foreign_toplevel_handle_v1* m_contextMenuPrimaryHandle = nullptr;
  // Exact-identity ext-foreign-toplevel tasks close through ToplevelInfo rather
  // than a wlr foreign-toplevel handle.
  std::vector<ToplevelInfo> m_contextMenuInfoWindows;
  ToplevelInfo m_contextMenuInfoPrimary;
  std::uint64_t m_desktopEntriesVersion = 0;
  IconResolver m_iconResolver;
  Signal<>::ScopedConnection m_appIconColorizeConn;
};
