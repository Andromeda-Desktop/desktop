#include "shell/bar/widgets/taskbar_widget.h"
#include "config/app_icon_settings.h"

#include "compositors/compositor_detect.h"
#include "compositors/workspace_backend.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "system/app_launch_settings.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/animation/motion_service.h"
#include "render/core/color.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "dock/dock_drop.h"
#include "dock/dock_model.h"
#include "system/pinned_apps.h"
#include "shell/live_activity.h"
#include "shell/bar/widgets/app_menu_rows.h"
#include "shell/bar/widgets/dock_more_popup.h"
#include "shell/tooltip/taskbar_preview.h"
#include "shell/bar/widgets/window_menu_widget.h"
#include "shell/panel/panel_manager.h"
#include "shell/tooltip/tooltip_manager.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "app_catalog/internal_app_metadata.h"
#include "system/window_app.h"
#include "ui/app_icon_colorization.h"
#include "ui/builders.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/count_badge.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/progress_bar.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/drag_and_drop.h"
#include "wayland/surface.h"
#include "wayland/wayland_seat.h"
#include "compositors/wayland_toplevels.h"
#include "xdg-shell-client-protocol.h"
#include "tokens/island.h"
#include "tokens/taskbar.h"
#include "tokens/menu.h"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <linux/input-event-codes.h>
#include <memory>
#include <numeric>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <wayland-client-protocol.h>

namespace {

  // Runs `run` once, deferred, when the last copy goes.
  struct PinnedWrite {
    std::function<void()> run;
    PinnedWrite() = default;
    PinnedWrite(const PinnedWrite&) = delete;
    PinnedWrite& operator=(const PinnedWrite&) = delete;
    ~PinnedWrite() {
      if (run) {
        DeferredCall::callLater(std::move(run));
      }
    }
  };

  // The dock's pill (rulebook 9.4): a 22 icon in the middle of a 32 place, 5 more at the pill's ends, so 10 stand before
  // the first icon, between two and after the last. The marks are 2 high, on the line between the icon and the edge.
  constexpr float kDockEnds = 5.0F;
  constexpr float kDockMark = 2.0F;
  constexpr float kDockOpenMark = 8.0F;
  constexpr float kDockBadge = 13.0F;
  constexpr float kDockBadgeText = 8.0F;
  constexpr float kDockMoreDot = 6.0F;
  // An icon under the pointer grows by as much as in the dock, up to 32: past the pill's top the bar has room for no more.
  constexpr float kDockIconZoom = 32.0F / 22.0F;
  // The pill's ends move out for its grown icons by up to half of the gap to the next pill.
  constexpr float kDockSwell = 0.5F;
  constexpr const char* kDockMorePlace = "+";

  // The pane behind the app in use, and the lighter one under the pointer.
  struct DockLens {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    float radius = 0.0F;
  };
  [[nodiscard]] DockLens dockLens(float width, float height, float scale) {
    const float side = std::round(scale);
    const float top = std::round(2.0F * scale);
    return {side, top, width - 2.0F * side, height - 2.0F * top, std::round(Style::scaledRadius(Tokens::radiusR12, scale))};
  }

  constexpr auto kDragHoldDelay = std::chrono::milliseconds(300);
  constexpr auto kTouchMenuDelay = std::chrono::milliseconds(450);
  // An app that answers later than this gets its menus into the next opening: rows never move under the pointer.
  constexpr auto kLateMenus = std::chrono::milliseconds(300);
  // File, Edit and the rest (nine at most in common apps) and the icon's own rows, without scrolling.
  constexpr std::size_t kDockMenuRows = 32;

  std::vector<ContextMenuControlEntry> withAppMenus(AppMenuRows& menus, std::vector<ContextMenuControlEntry> entries) {
    auto rows = menus.rows();
    if (!rows.empty() && !entries.empty()) {
      rows.push_back({.id = -3, .enabled = false, .separator = true});
    }
    rows.insert(rows.end(), std::make_move_iterator(entries.begin()), std::make_move_iterator(entries.end()));
    return rows;
  }
  // Lifts the dragged tile above the rest of the strip while it follows the pointer.
  constexpr std::int32_t kDragTileZIndex = 200;

  // Integer centering; optional odd spare pixel on the end side (right/bottom).
  [[nodiscard]] float centeredOffset(float extent, float content, float inset = 0.0F, bool oddSpareOnEnd = true) {
    const float inner = std::max(0.0F, extent - inset * 2.0F);
    const int innerPx = static_cast<int>(std::lround(inner));
    const int contentPx = static_cast<int>(std::lround(content));
    const int spare = std::max(0, innerPx - contentPx);
    const int start = oddSpareOnEnd ? (spare / 2) : (spare / 2 + (spare % 2));
    return inset + static_cast<float>(start);
  }

  struct ExternalBadgePosition {
    float left = 0.0F;
    float top = 0.0F;
  };

  [[nodiscard]] float externalBadgeMainStartInset(WorkspaceLabelPlacement placement, float badgeMain) {
    if (placement == WorkspaceLabelPlacement::Corner) {
      return badgeMain * 0.2F;
    }
    if (placement == WorkspaceLabelPlacement::Centered) {
      return badgeMain * 0.4F;
    }
    return 0.0F;
  }

  [[nodiscard]] ExternalBadgePosition externalBadgePosition(
      WorkspaceLabelPlacement placement, bool vertical, float groupWidth, float groupHeight, float badgeWidth,
      float badgeHeight, float outlineInset
  ) {
    if (placement == WorkspaceLabelPlacement::Corner) {
      if (vertical) {
        return {centeredOffset(groupWidth, badgeWidth, outlineInset, false), std::round(outlineInset)};
      }
      return {std::round(badgeWidth * -0.2F), 0.0F};
    }
    if (vertical) {
      return {centeredOffset(groupWidth, badgeWidth, outlineInset, false), std::round(outlineInset)};
    }
    return {std::round(-badgeWidth * 0.4F), centeredOffset(groupHeight, badgeHeight, outlineInset, false)};
  }

  [[nodiscard]] float fitBadgeFontSize(
      Renderer& renderer, std::string_view label, float maxWidth, float maxHeight, float scale, const TextFont& font
  ) {
    float fontSize = std::round(Style::fontSizeMini * scale);
    const float minFontSize = std::round(8.0F * scale);
    const float maxTextWidth = maxWidth * 0.82F;
    const float maxTextHeight = maxHeight * 0.82F;
    while (fontSize >= minFontSize) {
      const auto metrics = renderer.measureText(label, fontSize, font);
      const float textWidth = std::max(0.0F, metrics.right - metrics.left);
      const float textHeight = std::max(0.0F, metrics.bottom - metrics.top);
      if (textWidth <= maxTextWidth && textHeight <= maxTextHeight) {
        return fontSize;
      }
      fontSize -= 1.0F;
    }
    return minFontSize;
  }

  struct WorkspaceDiscSize {
    float width = 0.0F;
    float height = 0.0F;
  };

  [[nodiscard]] WorkspaceDiscSize measureWorkspaceDiscSize(
      Renderer& renderer, std::string_view label, float fontSize, float minHeight, float scale, const TextFont& font
  ) {
    const auto metrics = renderer.measureText(label, fontSize, font);
    const float textW = std::max(0.0F, metrics.right - metrics.left);
    const float pad = Style::spaceXs * scale;
    WorkspaceDiscSize size{};
    size.height = minHeight;
    size.width = std::round(std::max(minHeight, textW + pad * 2.0F));
    return size;
  }

  [[nodiscard]] WorkspaceDiscSize clampWorkspaceDiscToCrossLimit(WorkspaceDiscSize disc, float maxCross) {
    if (maxCross <= 0.0F) {
      return disc;
    }
    const float limit = std::floor(maxCross);
    disc.width = std::min(disc.width, limit);
    disc.height = std::min(disc.height, limit);
    return disc;
  }

  [[nodiscard]] std::uintptr_t taskHandleKey(const ToplevelInfo& window) {
    if (window.handle != nullptr) {
      return reinterpret_cast<std::uintptr_t>(window.handle);
    }
    if (window.extHandle != nullptr) {
      return reinterpret_cast<std::uintptr_t>(window.extHandle);
    }
    if (!window.identifier.empty()) {
      const std::uintptr_t key = static_cast<std::uintptr_t>(std::hash<std::string>{}(window.identifier));
      return key == 0 ? 1 : key;
    }
    if (!window.appId.empty() || !window.title.empty()) {
      const std::uintptr_t key =
          static_cast<std::uintptr_t>(std::hash<std::string>{}(window.appId + "\n" + window.title));
      return key == 0 ? 1 : key;
    }
    return 0;
  }

  [[nodiscard]] bool isOrphanAppIdentity(
      const std::string& appId, const std::string& appIdLower, const std::string& idLower,
      const std::string& startupWmClassLower, const std::string& nameLower
  ) {
    return appId.empty() && appIdLower.empty() && idLower.empty() && startupWmClassLower.empty() && nameLower.empty();
  }

  [[nodiscard]] std::uintptr_t
  syntheticAssignmentHandleKey(const WorkspaceWindowAssignment& assignment, std::size_t index) {
    const std::string seed = assignment.windowId.empty()
        ? assignment.workspaceKey + "\n" + assignment.appId + "\n" + assignment.title + "\n" + std::to_string(index)
        : assignment.windowId;
    std::uintptr_t value = static_cast<std::uintptr_t>(std::hash<std::string>{}(seed));
    if (value == 0) {
      value = static_cast<std::uintptr_t>(index + 1);
    }
    return value;
  }

  [[nodiscard]] float barCapsuleThicknessFor(const ConfigService& config, std::string_view barName) {
    for (const auto& bar : bars(config.config())) {
      if (bar.name == barName) {
        return bar.capsuleThickness;
      }
    }
    return 0.76F;
  }

  [[nodiscard]] float taskbarShellCross(float barCross, bool barCapsuleEnabled, float capsuleThickness) {
    if (!barCapsuleEnabled || barCross <= 0.0F) {
      return barCross;
    }
    return std::max(1.0F, std::round(barCross * capsuleThickness));
  }

  // Inner cross budget for workspace group capsules nested inside a bar widget capsule.
  [[nodiscard]] float taskbarGroupedCrossBudget(
      float shellCross, bool barCapsuleEnabled, bool workspaceGroupCapsule, float barCapsuleBorderWidth, float scale
  ) {
    if (!barCapsuleEnabled || !workspaceGroupCapsule || shellCross <= 0.0F) {
      return shellCross;
    }
    const float outerBorder = barCapsuleBorderWidth * scale;
    const float innerBorder = Style::borderWidth * scale;
    const float nestGap = std::round(std::max(1.0F, Style::spaceXs * 0.25F * scale));
    return std::max(0.0F, shellCross - 2.0F * (outerBorder + innerBorder + nestGap));
  }

  // Stable order by (workspace order when asked,) order, handle. Sorts indices: a task is large, so each moves once,
  // and one small instantiation serves both orders.
  template <typename Task> void sortTasks(std::vector<Task>& tasks, bool byWorkspace) {
    std::vector<std::uint32_t> indices(tasks.size());
    std::iota(indices.begin(), indices.end(), 0U);
    std::ranges::stable_sort(indices, [&tasks, byWorkspace](std::uint32_t lhs, std::uint32_t rhs) {
      const Task& a = tasks[lhs];
      const Task& b = tasks[rhs];
      if (byWorkspace && a.workspaceOrder != b.workspaceOrder) {
        return a.workspaceOrder < b.workspaceOrder;
      }
      if (a.order != b.order) {
        return a.order < b.order;
      }
      return a.handleKey < b.handleKey;
    });
    std::vector<Task> sorted;
    sorted.reserve(tasks.size());
    for (const std::uint32_t index : indices) {
      sorted.push_back(std::move(tasks[index]));
    }
    tasks = std::move(sorted);
  }

} // namespace

TaskbarWidget::TaskbarWidget(
    CompositorPlatform& platform, ConfigService& config, wl_output* output, TaskbarWidgetOptions options,
    TaskbarWidgetContext context
)
    : m_platform(platform), m_configService(config), m_activities(context.activities), m_output(output),
      m_configOptions(std::move(options)),
      m_showAllOutputs(m_configOptions.showAllOutputs),
      m_workspaceGroupActiveBorder(m_configOptions.workspaceGroupActiveBorderColor),
      m_workspaceGroupInactiveBorder(m_configOptions.workspaceGroupInactiveBorderColor),
      m_focusedOutputOnly(m_configOptions.focusedOutputOnly), m_minimal(m_configOptions.minimal),
      m_showActiveIndicator(m_configOptions.showActiveIndicator),
      m_activeIndicatorColor(m_configOptions.activeIndicatorColor), m_activeOpacity(m_configOptions.activeOpacity),
      m_inactiveOpacity(m_configOptions.inactiveOpacity), m_pinnedOpacity(m_configOptions.pinnedOpacity),
      m_focusedColor(m_configOptions.focusedColor), m_occupiedColor(m_configOptions.occupiedColor),
      m_emptyColor(m_configOptions.emptyColor), m_urgentColor(m_configOptions.urgentColor),
      m_windowTitleMaxWidth(static_cast<float>(m_configOptions.windowTitleMaxWidth)),
      m_taskbarMaxWidth(static_cast<float>(m_configOptions.taskbarMaxWidth)),
      m_barPosition(std::move(context.barPosition)), m_barName(std::move(context.barName)),
      m_widgetName(std::move(context.widgetName)), m_pinnedPath(std::move(context.pinnedPath)),
      m_notifications(context.notifications) {
  if (m_pinnedPath.empty() && !m_widgetName.empty()) {
    m_pinnedPath = {"widget", m_widgetName, "pinned"};
  }
  syncWorkspaceGroupingCapability();
  buildDesktopIconIndex();
}

void TaskbarWidget::syncWorkspaceGroupingCapability() {
  const bool supported = m_platform.supportsTaskbarWorkspaceGrouping();
  const bool groupByWorkspace = supported && m_configOptions.groupByWorkspace;
  const bool onlyActiveWorkspace = supported && m_configOptions.onlyActiveWorkspace;
  const bool showWorkspaceLabel = !supported || m_configOptions.showWorkspaceLabel;
  const bool hideEmptyWorkspaces = supported && m_configOptions.hideEmptyWorkspaces;
  const bool workspaceGroupCapsule = !supported || m_configOptions.workspaceGroupCapsule;
  const bool groupSingleIconPerApp = supported && m_configOptions.groupSingleIconPerApp;
  const auto workspaceGroupContent = supported ? m_configOptions.workspaceGroupContent : WorkspaceGroupContent::Icons;
  const bool showWindowTitle =
      m_configOptions.showWindowTitle && m_barPosition != "left" && m_barPosition != "right" && !groupByWorkspace;

  const bool changed = groupByWorkspace != m_groupByWorkspace
      || onlyActiveWorkspace != m_onlyActiveWorkspace
      || showWorkspaceLabel != m_showWorkspaceLabel
      || m_workspaceLabelPlacement != m_configOptions.workspaceLabelPlacement
      || hideEmptyWorkspaces != m_hideEmptyWorkspaces
      || workspaceGroupCapsule != m_workspaceGroupCapsule
      || groupSingleIconPerApp != m_groupSingleIconPerApp
      || workspaceGroupContent != m_workspaceGroupContent
      || showWindowTitle != m_showWindowTitle;

  m_groupByWorkspace = groupByWorkspace;
  m_onlyActiveWorkspace = onlyActiveWorkspace;
  m_showWorkspaceLabel = showWorkspaceLabel;
  m_workspaceLabelPlacement = supported ? m_configOptions.workspaceLabelPlacement : WorkspaceLabelPlacement::Corner;
  m_hideEmptyWorkspaces = hideEmptyWorkspaces;
  m_workspaceGroupCapsule = workspaceGroupCapsule;
  m_groupSingleIconPerApp = groupSingleIconPerApp;
  m_workspaceGroupContent = workspaceGroupContent;
  m_showWindowTitle = showWindowTitle;

  if (changed) {
    m_rebuildPending = true;
    if (root() != nullptr) {
      root()->markLayoutDirty();
    }
  }
}

TaskbarWidget::~TaskbarWidget() { m_aliveGuard.reset(); }

void TaskbarWidget::styleRunningBar(Box& bar, Box* cell, bool active, float tileSize) const {
  const float w = std::round((active ? Style::spaceLg : Style::spaceXs + Tokens::spaceP2) * m_contentScale);
  const float h = std::round(Style::spaceXs * m_contentScale);
  bar.setFill(active ? m_activeIndicatorColor : colorSpecFromRole(ColorRole::Label3));
  bar.setRadius(h * 0.5F);
  bar.setSize(w, h);
  bar.setHitTestVisible(false);
  bar.setPosition(std::round((tileSize - w) * 0.5F), tileSize - h - std::round(Tokens::spaceP2 * m_contentScale));
  if (cell != nullptr) {
    cell->setVisible(active);
  }
}

void TaskbarWidget::syncProgress() {
  if (m_activities == nullptr) {
    return;
  }
  bool changed = false;
  for (const TaskTile& tile : m_taskTiles) {
    if (tile.progress == nullptr || tile.taskIndex >= m_tasks.size()) {
      continue;
    }
    const auto progress = m_activities->progressOf(m_tasks[tile.taskIndex].desktopEntryId);
    if (progress.has_value() == tile.progress->visible() && progress.value_or(0.0F) == tile.progress->progress()) {
      continue;
    }
    changed = true;
    tile.progress->setVisible(progress.has_value());
    tile.progress->setProgress(progress.value_or(0.0F));
    if (tile.activeIndicator != nullptr && !isDock()) {
      tile.activeIndicator->setVisible(!progress.has_value());
    }
    // A pinned app that is not open is faded, but not while its work runs.
    if (const TaskModel& task = m_tasks[tile.taskIndex]; tile.area != nullptr && task.pinned && !task.running) {
      tile.area->setOpacity(m_inactiveOpacity * (progress.has_value() ? 1.0F : m_pinnedOpacity));
    }
  }
  if (changed) {
    requestRedraw();
  }
}

float TaskbarWidget::dockIconOverhang() noexcept { return Tokens::spaceP8; }

std::string TaskbarWidget::dockPlace(const TaskModel& task) {
  if (!task.desktopEntryId.empty()) {
    return task.desktopEntryId;
  }
  return task.idLower.empty() ? std::format("window {}", task.handleKey) : task.idLower;
}

// Marks, count and lens follow the model in place: a tile keeps its size and its spot whatever it says.
void TaskbarWidget::syncDockTiles(Renderer& renderer) {
  std::string says;
  for (const TaskModel& task : m_tasks) {
    says += std::format("{}{}{}{},", task.active, task.here, task.running, task.unread);
  }
  for (const TaskTile& tile : m_taskTiles) {
    says += tile.progress != nullptr && tile.progress->visible() ? '%' : '.';
  }
  if (says == m_dockSays) {
    return;
  }
  m_dockSays = std::move(says);
  std::string_view front;
  for (const TaskTile& tile : m_taskTiles) {
    if (tile.taskIndex >= m_tasks.size() || tile.area == nullptr) {
      continue;
    }
    const TaskModel& task = m_tasks[tile.taskIndex];
    if (task.active && front.empty()) {
      front = tile.place;
    }
    // The progress line stands on the mark's place. A mark that goes shrinks to nothing where it is.
    const bool working = tile.progress != nullptr && tile.progress->visible();
    const float mark = std::round(kDockMark * m_contentScale);
    const float dot = std::round((kDockMark + 1.0F) * m_contentScale);
    DockPillMotion::Mark look;
    if (task.running && !working) {
      look = task.here ? DockPillMotion::Mark{std::round(kDockOpenMark * m_contentScale), mark, 1.0F}
                       : DockPillMotion::Mark{dot, dot, 1.0F};
    }
    if (tile.activeIndicator != nullptr && task.running) {
      tile.activeIndicator->setFill(colorSpecFromRole(task.here ? ColorRole::Label1 : ColorRole::Label2));
    }
    m_motion.setMark(tile.place, look);
    if (tile.badge != nullptr && tile.badgeLabel != nullptr) {
      tile.badge->setVisible(task.unread > 0);
      if (task.unread > 0) {
        const float height = std::round(kDockBadge * m_contentScale);
        const float width = count_badge::layout(renderer, *tile.badge, *tile.badgeLabel, task.unread, height, 0.75F * m_contentScale);
        tile.badge->setPosition(tile.area->width() - width, std::round(m_contentScale));
      }
    }
  }
  const auto anyHidden = [this](auto test) {
    return std::ranges::any_of(m_more.hidden, [&](std::size_t i) { return i < m_tasks.size() && test(m_tasks[i]); });
  };
  if (front.empty() && m_more.area != nullptr && anyHidden([](const TaskModel& task) { return task.active; })) {
    front = kDockMorePlace;
  }
  m_motion.setActive(front);
  if (m_more.dot != nullptr) {
    m_more.dot->setVisible(anyHidden([](const TaskModel& task) { return task.unread > 0; }));
  }
  requestRedraw();
}

void TaskbarWidget::placeDockTiles() {
  const float left = m_root->x() + m_taskStrip->x();
  std::vector<DockPillMotion::Place> places;
  places.reserve(m_taskTiles.size() + 1);
  for (const TaskTile& tile : m_taskTiles) {
    places.push_back({
        .name = tile.place,
        .tile = tile.area,
        .icon = tile.icon,
        .mark = tile.activeIndicator,
        .x = left + tile.area->x(),
    });
  }
  if (m_more.area != nullptr) {
    places.push_back({.name = kDockMorePlace, .tile = m_more.area, .x = left + m_more.area->x()});
  }
  const float size = m_tilePitchMain - m_tileGap;
  const DockLens lens = dockLens(size, size, m_contentScale);
  const bool dragged = m_drag.active || m_dragParked || m_dragSpacer != nullptr;
  m_motion.setPlaces(
      std::move(places), m_root->width(),
      {
          .place = size,
          .icon = m_taskTiles.empty() ? 0.0F : m_taskTiles.front().icon->width(),
          .lensInset = lens.x,
          .lensY = lens.y,
          .lensHeight = lens.height,
          .lensRadius = lens.radius,
          .markCentre = size - std::round(Tokens::spaceP2 * m_contentScale) - kDockMark * m_contentScale * 0.5F,
          .zoom = std::min(m_configOptions.dockMagnification, kDockIconZoom),
          .swellRoom = kDockSwell * Tokens::componentIslandGap * m_contentScale,
      },
      dragged
  );
}

void TaskbarWidget::pressDockTile(const InputArea* area, bool down) {
  const auto tile = std::ranges::find(m_taskTiles, area, [](const TaskTile& t) -> const InputArea* { return t.area; });
  if (isDock() && tile != m_taskTiles.end()) {
    m_motion.press(tile->place, down);
  }
}

// The lens goes along with the tile of the app in use while a drag moves that.
void TaskbarWidget::moveDockTile(const InputArea* area) {
  const auto tile = std::ranges::find(m_taskTiles, area, [](const TaskTile& t) -> const InputArea* { return t.area; });
  if (isDock() && tile != m_taskTiles.end()) {
    m_motion.moveTile(tile->place, m_root->x() + m_taskStrip->x() + area->x());
  }
}

void TaskbarWidget::markWorkspacesShown(
    std::vector<TaskModel>& tasks, const std::vector<WorkspaceModel>& workspaces
) const {
  for (TaskModel& task : tasks) {
    const auto on = std::ranges::find_if(workspaces, [&](const WorkspaceModel& ws) { return taskInWorkspaceGroup(task, ws); });
    task.here = on == workspaces.end() || on->workspace.active;
  }
}

// An app stays where it opened: another of its windows closing, or a move to another workspace, changes nothing.
void TaskbarWidget::keepDockOrder(std::vector<TaskModel>& tasks) const {
  const auto spot = [this](const TaskModel& task) {
    const auto it = std::ranges::find_if(m_tasks, [&](const TaskModel& before) {
      return task.idLower.empty() ? before.handleKey == task.handleKey : before.idLower == task.idLower;
    });
    return it - m_tasks.begin(); // a new one comes last
  };
  std::ranges::stable_sort(tasks, {}, spot);
  for (std::size_t i = 0; i < tasks.size(); ++i) {
    tasks[i].order = i;
    tasks[i].workspaceOrder = 0;
  }
}

std::string TaskbarWidget::describeDock() const {
  std::string out;
  // Where a place is, also while its icon still grows or glides into it.
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_taskStrip, x, y);
  const auto line = [&](std::string_view name, std::string_view state, std::size_t unread, const Node& node) {
    out += std::format(
        "{}|{}|{}|{:.0f},{:.0f}\n", name, state, unread, x + node.x() + node.width() * 0.5F, y + node.y() + node.height() * 0.5F
    );
  };
  const auto stateOf = [](const TaskModel& task) {
    return !task.running ? "closed" : task.active ? "active" : task.here ? "open" : "elsewhere";
  };
  for (const TaskTile& tile : m_taskTiles) {
    if (tile.taskIndex < m_tasks.size() && tile.area != nullptr) {
      const TaskModel& task = m_tasks[tile.taskIndex];
      line(task.idLower, stateOf(task), task.unread, *tile.area);
    }
  }
  if (m_more.area != nullptr) {
    const bool active = std::ranges::any_of(m_more.hidden, [this](std::size_t i) { return i < m_tasks.size() && m_tasks[i].active; });
    const bool unread = m_more.dot != nullptr && m_more.dot->visible();
    line(std::format("+{}", m_more.hidden.size()), active ? "active" : "open", unread ? 1 : 0, *m_more.area);
  }
  return out;
}

float TaskbarWidget::endRoom() const noexcept { return isDock() ? 2.0F * std::round(kDockEnds * m_contentScale) : 0.0F; }

const TaskbarWidget::TaskTile* TaskbarWidget::tileAt(float x, float y) const {
  for (const TaskTile& tile : m_taskTiles) {
    if (tile.area == nullptr || tile.taskIndex >= m_tasks.size()) {
      continue;
    }
    float left = 0.0F;
    float top = 0.0F;
    Node::absolutePosition(tile.area, left, top);
    if (x >= left && x < left + tile.area->width() && y >= top && y < top + tile.area->height()) {
      return &tile;
    }
  }
  return nullptr;
}

// Names a tile across rebuilds of the strip.
std::string TaskbarWidget::placeName(const TaskTile& tile, const TaskModel& task) {
  return std::format("{}|{}|{}", task.idLower, task.workspaceKey, tile.wholeApp ? 0 : task.handleKey);
}

void TaskbarWidget::dragOver(const DragPoint* at, wl_surface* surface) {
  const TaskTile* over = at != nullptr ? tileAt(at->x, at->y) : nullptr;
  // An app that is not open starts for files only: a tab or a piece of text on its way past should not start one.
  if (over != nullptr && !m_tasks[over->taskIndex].running && !std::ranges::contains(at->mimes, uri::kUriListMime)) {
    over = nullptr;
  }
  bool changed = false;
  for (const TaskTile& tile : m_taskTiles) {
    if (tile.hoverBox != nullptr && (&tile == over) != tile.hoverBox->visible()) {
      tile.hoverBox->setFill(colorSpecFromRole(ColorRole::Fill2));
      tile.hoverBox->setVisible(&tile == over);
      changed = true;
    }
  }
  if (changed) {
    requestRedraw();
  }
  if (m_preview != nullptr && m_preview->isOpen()) {
    if (over != nullptr && m_preview->key() == previewKey(m_tasks[over->taskIndex])) {
      m_previewCloseTimer.stop();
    } else if (!m_previewCloseTimer.active()) {
      closePreviewSoon();
    }
  }
  if (over == nullptr) {
    m_dragHold.end();
    return;
  }
  const TaskModel& task = m_tasks[over->taskIndex];
  const std::string place = placeName(*over, task);
  m_dragHold.over(
      place, task.running ? shell::kHoldRaise : shell::kHoldStart,
      [this, place, surface] { openHeldTile(place, surface); }
  );
}

void TaskbarWidget::openHeldTile(const std::string& place, wl_surface* surface) {
  const auto tile = std::ranges::find_if(m_taskTiles, [&](const TaskTile& t) {
    return t.area != nullptr && t.taskIndex < m_tasks.size() && placeName(t, m_tasks[t.taskIndex]) == place;
  });
  if (tile == m_taskTiles.end()) {
    return;
  }
  const TaskModel& task = m_tasks[tile->taskIndex];
  if (!tile->wholeApp) {
    activateTaskModel(task);
    return;
  }
  const std::size_t windows = windowsForTask(task).size();
  if (windows > 1) {
    openTaskPreview({.index = tile->taskIndex, .generation = m_taskVersion}, popupAnchor(*tile->area, m_barPosition), surface);
  } else if (windows == 1 || !task.running) {
    activateOrLaunchPinned(task, false, surface);
  }
}

std::optional<DesktopEntry> TaskbarWidget::appTakingFilesAt(float x, float y) const {
  const TaskTile* tile = tileAt(x, y);
  auto entry = tile != nullptr ? desktopEntryForTask(m_tasks[tile->taskIndex]) : std::nullopt;
  return entry.has_value() && shell::dock::takesFiles(*entry) ? std::move(entry) : std::nullopt;
}

bool TaskbarWidget::openWithFiles(const DesktopEntry& entry, const std::string& uriList) {
  auto lines = shell::dock::execLines(entry.exec, uriList);
  if (lines.empty()) {
    return false;
  }
  auto launch = [entry, lines = std::move(lines),
                 systemd = launchAppsAsSystemdServices(m_configService.config())](std::string token) {
    desktop_entry_launch::LaunchOptions options{.runAsSystemdService = systemd, .dbusAppId = entry.id};
    options.activationToken = std::move(token);
    (void)shell::dock::launchDropExecs(entry, lines, std::move(options));
  };
  m_platform.prepareAppLaunchOnOutput(m_output);
  if (m_platform.hasXdgActivation()) {
    m_platform.requestActivationTokenAsync(nullptr, entry.id, std::move(launch));
  } else {
    launch({});
  }
  return true;
}

void TaskbarWidget::openHiddenApps(InputArea& area) {
  auto* renderContext = PanelManager::instance().renderContext();
  wl_surface* const origin = m_platform.lastPointerSurface();
  auto* layerSurface = m_platform.layerSurfaceFor(origin);
  if (renderContext == nullptr || layerSurface == nullptr) {
    return;
  }
  if (m_morePopup == nullptr) {
    m_morePopup = std::make_unique<DockMorePopup>(m_platform, m_configService, *renderContext);
  }
  DockMorePopup::Request request{
      .parent = layerSurface,
      .output = m_output,
      .anchor = popupAnchor(area, m_barPosition),
      .barPosition = m_barPosition,
      .contentScale = m_contentScale,
  };
  for (const std::size_t index : m_more.hidden) {
    if (index >= m_tasks.size()) {
      continue;
    }
    const TaskModel& task = m_tasks[index];
    request.apps.push_back({
        .icon = task.icon,
        .name = task.displayName.empty() ? displayTitle(task) : task.displayName,
        .active = task.active,
        .open = task.running,
        .here = task.here,
        .unread = task.unread,
    });
  }
  // The strip can be built again while the card is open: an app is found by what it is, not by its place.
  const auto find = [this](std::string_view id, std::uintptr_t handle) -> const TaskModel* {
    const auto it = std::ranges::find_if(m_tasks, [&](const TaskModel& task) {
      return id.empty() ? task.handleKey == handle : task.idLower == id;
    });
    return it != m_tasks.end() ? &*it : nullptr;
  };
  std::vector<std::pair<std::string, std::uintptr_t>> ids;
  for (const std::size_t index : m_more.hidden) {
    if (index < m_tasks.size()) {
      ids.emplace_back(m_tasks[index].idLower, m_tasks[index].handleKey);
    }
  }
  request.onPress = [this, find, ids = std::move(ids), origin, parent = m_platform.wayland().pointerSurface()](std::size_t i, bool menu) {
    const TaskModel* task = i < ids.size() ? find(ids[i].first, ids[i].second) : nullptr;
    if (task == nullptr) {
      return;
    }
    if (menu) {
      if (m_more.area != nullptr) {
        m_menuParent = parent;
        openTaskContextMenu(*task, *m_more.area);
        m_menuParent = nullptr;
      }
    } else {
      activateOrLaunchPinned(*task, true, origin);
    }
  };
  // The card stands where a window's picture does.
  m_previewOpenTimer.stop();
  if (m_preview != nullptr) {
    m_preview->close();
  }
  m_morePopup->open(std::move(request));
}

void TaskbarWidget::hoverTaskPreview(TaskRef ref, InputArea& area, bool entered) {
  if (!m_configOptions.windowPreviews) {
    return;
  }
  if (!entered) {
    m_previewOpenTimer.stop();
    closePreviewSoon();
    return;
  }
  m_previewCloseTimer.stop();
  const PopupAnchorRect anchor = popupAnchor(area, m_barPosition);
  // Open after 400 ms of hover; once open, it moves to the next button at once.
  if (m_preview != nullptr && m_preview->isOpen()) {
    openTaskPreview(ref, anchor);
  } else {
    m_previewOpenTimer.start(std::chrono::milliseconds(400), [this, ref, anchor] { openTaskPreview(ref, anchor); });
  }
}

// R6: the popover stays 300 ms after the pointer leaves, so it can travel from the button onto it.
void TaskbarWidget::closePreviewSoon() {
  m_previewCloseTimer.start(std::chrono::milliseconds(300), [this] {
    if (m_preview != nullptr && !m_preview->pointerInside()) {
      m_preview->close();
    }
  });
}

std::string TaskbarWidget::previewKey(const TaskModel& task) const {
  return task.appId + "|" + task.idLower + "|" + (m_groupByWorkspace ? task.workspaceKey : "");
}

void TaskbarWidget::openTaskPreview(TaskRef ref, PopupAnchorRect anchor, wl_surface* surface) {
  const TaskModel* task = resolveTask(m_tasks, ref, m_taskVersion);
  auto* renderContext = PanelManager::instance().renderContext();
  if (task == nullptr || !task->running || renderContext == nullptr) {
    return;
  }
  // An open menu stands where the picture would: its icon is entered again once the menu is up.
  if ((m_contextMenuPopup != nullptr && m_contextMenuPopup->isOpen())
      || (m_appMenu != nullptr && m_appMenu->holdsAnchor())) {
    return;
  }
  const std::string key = previewKey(*task);
  auto windows = windowsForTask(*task);
  // An open preview of the same app is kept unless its windows changed (one opened or closed meanwhile).
  if (m_preview != nullptr && m_preview->isOpen() && m_preview->key() == key
      && std::ranges::equal(m_preview->windows(), windows, {}, &ToplevelInfo::identifier, &ToplevelInfo::identifier)) {
    return;
  }
  auto* layerSurface = m_platform.layerSurfaceFor(surface != nullptr ? surface : m_platform.lastPointerSurface());
  if (layerSurface == nullptr) {
    return;
  }
  if (m_preview == nullptr) {
    m_preview = std::make_unique<TaskbarPreview>(m_platform, m_configService, *renderContext);
    m_preview->setOnPointerLeave([this] { closePreviewSoon(); });
  }
  m_preview->open({
      .parent = layerSurface,
      .output = m_output,
      .anchor = anchor,
      .barPosition = m_barPosition,
      .key = key,
      .windows = std::move(windows),
      .icon = task->icon,
      .describeApp =
          [this](const std::string& appId) {
            const std::string appIdLower = StringUtils::toLower(appId);
            const auto owner = std::ranges::find_if(m_tasks, [&](const TaskModel& t) { return t.appIdLower == appIdLower; });
            if (owner == m_tasks.end()) {
              return std::pair<ResolvedIcon, std::string>{resolveIcon(appId, {}), appId};
            }
            return std::pair<ResolvedIcon, std::string>{owner->icon, owner->displayName.empty() ? appId : owner->displayName};
          },
      .contentScale = m_contentScale,
  });
}

bool TaskbarWidget::taskInWorkspaceGroup(const TaskModel& task, const WorkspaceModel& ws) {
  if (task.workspaceKey.empty()) {
    return false;
  }
  if (task.workspaceKey == ws.key) {
    return true;
  }
  if (!ws.workspace.id.empty() && task.workspaceKey == ws.workspace.id) {
    return true;
  }
  return !ws.workspace.name.empty() && task.workspaceKey == ws.workspace.name;
}

const TaskbarWidget::TaskModel*
TaskbarWidget::resolveTask(const std::vector<TaskModel>& tasks, TaskRef ref, std::uint64_t currentGeneration) {
  if (ref.generation != currentGeneration || ref.index >= tasks.size()) {
    return nullptr;
  }
  return &tasks[ref.index];
}

std::string_view TaskbarWidget::workspaceBindingWindowId(const TaskModel& task) {
  return !task.exactWindowId.empty() ? std::string_view(task.exactWindowId) : std::string_view(task.workspaceWindowId);
}

ToplevelInfo TaskbarWidget::toplevelInfoForTask(const TaskModel& task) {
  return ToplevelInfo{
      .title = task.title,
      .appId = task.appId,
      .identifier = !task.exactWindowId.empty() ? task.exactWindowId : task.workspaceWindowId,
      .handle = !task.exactWindowId.empty() ? nullptr : task.firstHandle,
      .exactIdentity = !task.exactWindowId.empty(),
      .minimizeState = task.minimizeState,
  };
}

bool TaskbarWidget::allWindowsMinimized(const TaskModel& task) {
  return task.running && task.instanceCount > 0 && task.minimizedCount == task.instanceCount;
}

std::string TaskbarWidget::taskTooltip(const TaskModel& task, std::size_t minimizedCount, std::size_t windowCount) {
  std::string text = displayTitle(task);
  if (minimizedCount > 0) {
    if (!text.empty()) {
      text += '\n';
    }
    text +=
        windowCount == 1 ? i18n::tr("common.minimized") : i18n::tr("common.minimized-count", "count", minimizedCount);
  }
  return text;
}

void TaskbarWidget::activateTaskModel(const TaskModel& task, bool primaryClick) {
  if (task.firstHandle != nullptr || !task.workspaceWindowId.empty()) {
    const auto window = toplevelInfoForTask(task);
    if (primaryClick) {
      m_platform.activateOrMinimizeToplevelInfo(window);
    } else {
      m_platform.activateToplevelInfo(window);
    }
    return;
  }
  if (!task.workspaceKey.empty()) {
    for (const auto& workspace : m_workspaces) {
      if (taskInWorkspaceGroup(task, workspace)) {
        m_platform.activateWorkspace(workspaceHostOutput(workspace), workspace.workspace);
        return;
      }
    }
  }
}

void TaskbarWidget::closeTaskModel(const TaskModel& task) {
  if (task.firstHandle != nullptr || !task.exactWindowId.empty()) {
    m_platform.closeToplevelInfo(
        ToplevelInfo{
            .identifier = !task.exactWindowId.empty() ? task.exactWindowId : task.workspaceWindowId,
            .handle = !task.exactWindowId.empty() ? nullptr : task.firstHandle,
            .exactIdentity = !task.exactWindowId.empty(),
        }
    );
  }
}

const std::vector<std::string>& TaskbarWidget::pinnedConfigIds() const noexcept { return m_configOptions.pinned; }

bool TaskbarWidget::reorderEnabled() const {
  if (m_groupByWorkspace || m_widgetName.empty()) {
    return false;
  }
  return pinnedConfigIds().size() >= 2;
}

float TaskbarWidget::pointerMainOnStrip(const InputArea& area, float localX, float localY) const {
  return m_vertical ? area.y() + localY : area.x() + localX;
}

std::size_t TaskbarWidget::computeDragTargetIndex() const {
  // Snapshotted at drag start so the target keeps referring to the list the drag began against,
  // even if the pin list changes underneath.
  const std::size_t pinnedCount = m_drag.pinnedCount;
  if (m_tilePitchMain <= 0.0F || pinnedCount == 0) {
    return m_drag.sourceIndex;
  }
  const float slots = (m_drag.currentMain - m_drag.startMain) / m_tilePitchMain;
  const auto shifted =
      static_cast<std::ptrdiff_t>(m_drag.sourceIndex) + static_cast<std::ptrdiff_t>(std::lround(slots));
  return static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(shifted, 0, static_cast<std::ptrdiff_t>(pinnedCount) - 1));
}

bool TaskbarWidget::commitDragReorder() {
  if (m_widgetName.empty() || m_drag.sourceIndex == m_drag.targetIndex) {
    return false;
  }
  std::vector<std::string> pinned = pinnedConfigIds();
  if (m_drag.sourceIndex >= pinned.size() || m_drag.targetIndex >= pinned.size()) {
    return false;
  }

  std::string moved = std::move(pinned[m_drag.sourceIndex]);
  pinned.erase(pinned.begin() + static_cast<std::ptrdiff_t>(m_drag.sourceIndex));
  pinned.insert(pinned.begin() + static_cast<std::ptrdiff_t>(m_drag.targetIndex), std::move(moved));

  // endDrag writes it once the dropped tile has glided into its gap.
  m_pendingPinned = std::move(pinned);
  return true;
}

void TaskbarWidget::requestDragLayout() {
  if (Node* container = root(); container != nullptr) {
    container->markLayoutDirty();
  }
  // Only requestUpdate() marks the surface as needing a layout pass; requestRedraw() would paint
  // the scene again without ever running doLayout(), leaving the drag visuals stale.
  requestUpdate();
}

void TaskbarWidget::beginDrag() {
  if (m_drag.area == nullptr) {
    return;
  }
  m_drag.active = true;
  m_motion.pointerLeft(); // a dragged icon has its rest size, as in the dock
  if (m_contextMenuPopup != nullptr && m_contextMenuPopup->isOpen()) {
    m_contextMenuPopup->close(); // the finger that opened it moves on: it sorts
  }
  // Capture the resting position before leaving the flow — afterwards Flex closes the gap and the
  // neighbours move, but this node keeps whatever position we give it.
  m_drag.restMain = m_vertical ? m_drag.area->y() : m_drag.area->x();
  m_drag.restCross = m_vertical ? m_drag.area->x() : m_drag.area->y();
  m_drag.pinnedCount = pinnedConfigIds().size();
  // The press that started this gesture has already shown the tile's tooltip; it would hang over
  // the strip for the whole drag.
  TooltipManager::instance().onHoverChange(nullptr, nullptr, OutputId::None);
  requestDragLayout();
}

void TaskbarWidget::updateDragTarget() {
  const std::size_t targetIndex = computeDragTargetIndex();
  if (targetIndex != m_drag.targetIndex) {
    m_drag.targetIndex = targetIndex;
    requestDragLayout();
  }
}

void TaskbarWidget::moveDragTile() {
  if (m_drag.area == nullptr || !m_drag.active) {
    return;
  }
  // Slot i sits at restMain + (i - sourceIndex) * pitch, so clamping travel to the first and last
  // slots keeps the tile from wandering somewhere it could never be dropped.
  const auto source = static_cast<std::ptrdiff_t>(m_drag.sourceIndex);
  const auto last = static_cast<std::ptrdiff_t>(m_drag.pinnedCount) - 1;
  const float minMain = m_drag.restMain - static_cast<float>(source) * m_tilePitchMain;
  const float maxMain = m_drag.restMain + static_cast<float>(last - source) * m_tilePitchMain;
  const float travelled = m_drag.restMain + (m_drag.currentMain - m_drag.startMain);
  const float main = (last > 0) ? std::clamp(travelled, minMain, maxMain) : travelled;
  if (m_vertical) {
    m_drag.area->setPosition(m_drag.restCross, main);
  } else {
    m_drag.area->setPosition(main, m_drag.restCross);
  }
  moveDockTile(m_drag.area);
  requestRedraw();
}

void TaskbarWidget::endDrag(bool commit) {
  m_drag.holdTimer.stop();
  const bool wasActive = m_drag.active;
  if (wasActive || m_drag.armed) {
    // A consumed gesture must not also activate or launch the app on release.
    m_suppressTileClick = true;
  }
  const bool reordered = wasActive && commit && commitDragReorder();
  InputArea* const dropped = wasActive ? m_drag.area : nullptr;
  // m_dragFloatTile and m_dragSpacer deliberately survive this reset: applyDragLayout() restores
  // the tile and drops the spacer on the next layout pass, whichever path ended the gesture.
  m_drag = {};
  if (!wasActive) {
    return;
  }
  // The tile stays parked while it glides into its gap. Restoring before the write would put it back in
  // the pre-write order for a frame. The write normally destroys this widget outright, because a
  // `widget.*` config change reloads the bar; the unpark only runs without a write, or when the write
  // failed or changed nothing. It runs once, when the glide settles or is cancelled (the last copy of
  // `write` goes), and always after this event finishes dispatching.
  m_dragParked = true;
  auto write = std::make_shared<PinnedWrite>();
  write->run = [this, alive = std::weak_ptr<void>(m_aliveGuard), config = &m_configService, path = m_pinnedPath,
                reordered, pinned = std::exchange(m_pendingPinned, {})] mutable {
    if (reordered) {
      (void)config->setOverride(path, std::move(pinned));
    }
    if (alive.expired()) {
      return;
    }
    m_dragParked = false;
    requestDragLayout();
  };
  if (m_animations == nullptr || dropped == nullptr || m_dragSpacer == nullptr) {
    return;
  }
  // The dropped tile glides into its gap on the move spring (P13); the gap may still be opening, so the target is read
  // each frame.
  const float startX = dropped->x();
  const float startY = dropped->y();
  m_animations->animateSpatial(
      0.0F, 1.0F, Style::spring(Tokens::springMove),
      [this, dropped, startX, startY, write](float p) {
        if (m_dragSpacer == nullptr) {
          return;
        }
        dropped->setPosition(
            std::round(startX + (m_dragSpacer->x() - startX) * p), std::round(startY + (m_dragSpacer->y() - startY) * p)
        );
        moveDockTile(dropped);
        requestRedraw();
      },
      [write] {}, dropped, 0.0F, Unit::Progress
  );
  requestFrameTick();
}

void TaskbarWidget::applyDragLayout() {
  if (m_taskStrip == nullptr) {
    return;
  }
  if (m_dragParked) {
    // A committed drop is holding its tile in the target gap until the write lands.
    return;
  }
  InputArea* const floatTile = (m_drag.active && m_drag.area != nullptr) ? m_drag.area : nullptr;
  if (m_dragFloatTile != nullptr && m_dragFloatTile != floatTile) {
    m_dragFloatTile->setZIndex(0);
    m_dragFloatTile->setParticipatesInLayout(true);
    m_dragFloatTile = nullptr;
  }
  if (floatTile == nullptr) {
    if (m_dragSpacer != nullptr) {
      m_taskStrip->removeChild(m_dragSpacer);
      m_dragSpacer = nullptr;
    }
    for (Box* leaving : std::exchange(m_leavingSpacers, {})) {
      m_taskStrip->removeChild(leaving);
    }
    return;
  }

  m_dragFloatTile = floatTile;
  floatTile->setParticipatesInLayout(false);
  floatTile->setZIndex(kDragTileZIndex);
  // The dragged tile is still a child at sourceIndex, just outside the flow, so a target past the
  // source needs the gap one slot further along.
  const std::size_t insertAt = m_drag.targetIndex > m_drag.sourceIndex ? m_drag.targetIndex + 1 : m_drag.targetIndex;
  if (m_dragSpacer == nullptr) {
    // The fill is not redundant: a Box copies RectNode's default style, whose fill is opaque black,
    // and only resolves a ColorSpec once one is set. Setting it also resolves the zero-width border.
    m_taskStrip->insertChildAt(
        insertAt,
        ui::box({
            .out = &m_dragSpacer,
            .fill = clearColorSpec(),
            .width = floatTile->width(),
            .height = floatTile->height(),
            .configure = [](Box& box) { box.setHitTestVisible(false); },
        })
    );
    return;
  }
  // List change (P13): the old gap closes and the new one opens on the move spring, so the neighbours glide. Slots
  // count tiles only; closing gaps sit between them until they finish.
  const auto& children = m_taskStrip->children();
  const auto isSpacer = [this](const Node* node) {
    return node == m_dragSpacer || std::ranges::find(m_leavingSpacers, node) != m_leavingSpacers.end();
  };
  std::size_t tiles = 0;
  std::size_t spacerSlot = static_cast<std::size_t>(-1);
  std::size_t at = children.size();
  for (std::size_t i = 0; i < children.size(); ++i) {
    const Node* child = children[i].get();
    if (child == m_dragSpacer) {
      spacerSlot = tiles;
    }
    if (isSpacer(child)) {
      continue;
    }
    if (tiles == insertAt && at == children.size()) {
      at = i;
    }
    ++tiles;
  }
  if (spacerSlot == insertAt) {
    return;
  }
  const float full = m_vertical ? floatTile->height() : floatTile->width();
  Box* leaving = m_dragSpacer;
  m_leavingSpacers.push_back(leaving);
  glideSpacer(leaving, full, 0.0F, true);
  m_taskStrip->insertChildAt(
      at,
      ui::box({
          .out = &m_dragSpacer,
          .fill = clearColorSpec(),
          .width = m_vertical ? floatTile->width() : 0.0F,
          .height = m_vertical ? 0.0F : floatTile->height(),
          .configure = [](Box& box) { box.setHitTestVisible(false); },
      })
  );
  glideSpacer(m_dragSpacer, 0.0F, full, false);
}

void TaskbarWidget::glideSpacer(Box* spacer, float from, float to, bool leaving) {
  const auto setMain = [this](Box* box, float v) {
    if (m_vertical) {
      box->setSize(box->width(), v);
    } else {
      box->setSize(v, box->height());
    }
  };
  const auto finish = [this, spacer, leaving, alive = std::weak_ptr<void>(m_aliveGuard)] {
    if (!leaving) {
      return;
    }
    // Not inside the tick that owns this node's spring.
    DeferredCall::callLater([this, spacer, alive] {
      if (alive.expired()) {
        return;
      }
      const auto it = std::ranges::find(m_leavingSpacers, spacer);
      if (it == m_leavingSpacers.end()) {
        return;
      }
      m_leavingSpacers.erase(it);
      if (m_taskStrip != nullptr) {
        m_taskStrip->removeChild(spacer);
      }
      requestDragLayout();
    });
  };
  if (m_animations == nullptr) {
    setMain(spacer, to);
    finish();
    return;
  }
  setMain(spacer, from);
  m_animations->animateSpatial(
      from, to, Style::spring(Tokens::springMove),
      [this, spacer, setMain](float v) {
        setMain(spacer, std::max(0.0F, v));
        requestDragLayout();
      },
      finish, spacer, 0.0F, Unit::Px
  );
  requestDragLayout();
  requestFrameTick();
}

bool TaskbarWidget::taskMatchesDesktopEntry(const TaskModel& task, const DesktopEntry& entry) {
  const std::string entryIdLower = StringUtils::toLower(entry.id);
  if (!entryIdLower.empty()
      && (task.idLower == entryIdLower || task.appIdLower == entryIdLower || task.desktopEntryId == entry.id)) {
    return true;
  }

  if (!entry.startupWmClassLower.empty()
      && (task.startupWmClassLower == entry.startupWmClassLower || task.appIdLower == entry.startupWmClassLower)) {
    return true;
  }
  if (!entry.nameLower.empty() && task.nameLower == entry.nameLower) {
    return true;
  }
  if (!task.appId.empty() && shell::dock::pinned_apps::matchesEntry(entry, task.appId)) {
    return true;
  }
  if (!task.idLower.empty() && shell::dock::pinned_apps::matchesEntry(entry, task.idLower)) {
    return true;
  }
  return !task.appIdLower.empty() && app_identity::desktopEntryMatchesLower(entry, task.appIdLower);
}

std::optional<DesktopEntry> TaskbarWidget::desktopEntryForTask(const TaskModel& task) const {
  if (!task.desktopEntryId.empty()) {
    for (const auto& entry : desktopEntries()) {
      if (entry.id == task.desktopEntryId || entry.idLower == StringUtils::toLower(task.desktopEntryId)) {
        return entry;
      }
    }
    for (const auto& entry : shell::dock::pinned_apps::resolveEntries(pinnedConfigIds())) {
      if (entry.id == task.desktopEntryId || entry.idLower == StringUtils::toLower(task.desktopEntryId)) {
        return entry;
      }
    }
  }
  for (const auto& entry : desktopEntries()) {
    if (taskMatchesDesktopEntry(task, entry)) {
      return entry;
    }
  }
  return std::nullopt;
}

void TaskbarWidget::setEntryPinned(const DesktopEntry& entry, bool pinned) {
  if (m_widgetName.empty() || entry.id.empty()) {
    return;
  }
  std::vector<std::string> pinnedList = pinnedConfigIds();
  if (!shell::dock::pinned_apps::setEntryPinned(pinnedList, entry, pinned)) {
    return;
  }

  ConfigService* config = &m_configService;
  DeferredCall::callLater([config, path = m_pinnedPath, pinnedList = std::move(pinnedList)] mutable {
    (void)config->setOverride(path, std::move(pinnedList));
  });
}

bool TaskbarWidget::scopeWindowActions() const noexcept {
  return m_groupByWorkspace || m_onlyActiveWorkspace || !m_configOptions.hiddenWorkspaces.empty();
}

std::vector<ToplevelInfo> TaskbarWidget::windowsForTask(const TaskModel& task, bool* excluded) const {
  auto lookup = [&](const std::string& id) {
    auto windows = m_platform.enrichedWindowsForApp(id, task.startupWmClassLower, toplevelOutputFilter());
    if (scopeWindowActions()) {
      const auto count = windows.size();
      filterTaskWindows(windows, m_visibleTaskWindows, m_groupByWorkspace ? task.workspaceKey : "");
      if (excluded != nullptr && windows.size() != count) {
        *excluded = true;
      }
    }
    return windows;
  };
  auto windows = lookup(task.idLower);
  if (windows.empty() && !task.appIdLower.empty() && task.appIdLower != task.idLower) {
    windows = lookup(task.appIdLower);
  }
  return windows;
}

void TaskbarWidget::launchDesktopEntry(const TaskModel& task, bool preferNewWindow, wl_surface* origin) {
  auto entry = desktopEntryForTask(task);
  if (!entry.has_value() || (entry->exec.empty() && !entry->dbusActivatable)) {
    return;
  }
  std::optional<DesktopAction> action;
  if (preferNewWindow) {
    const auto found = std::ranges::find(entry->actions, std::string_view("new-window"), &DesktopAction::id);
    if (found != entry->actions.end()) {
      action = *found;
    }
  }
  auto& platform = m_platform;
  wl_output* const launchOutput = m_output;
  wl_surface* const pointer = origin != nullptr ? origin : platform.lastPointerSurface();
  wl_surface* const launchSurface = action.has_value() && compositors::isAndromeda()
          && platform.layerSurfaceFor(pointer) != nullptr && platform.outputForSurface(pointer) == launchOutput
      ? pointer
      : nullptr;
  const std::string appId = action.has_value() ? entry->id : std::string{};
  desktop_entry_launch::LaunchOptions options{
      .runAsSystemdService = launchAppsAsSystemdServices(m_configService.config()),
      .dbusActivatable = entry->dbusActivatable,
      .dbusAppId = entry->id,
  };
  auto launch = [entry = std::move(*entry), action = std::move(action), options = std::move(options)](std::string token) mutable {
    options.activationToken = std::move(token);
    DeferredCall::callLater([entry = std::move(entry), action = std::move(action), options = std::move(options)] {
      if (action.has_value()) {
        (void)desktop_entry_launch::launchAction(*action, entry.id, entry.workingDir, entry.terminal, options);
      } else {
        (void)desktop_entry_launch::launchEntry(entry, options);
      }
    });
  };
  platform.prepareAppLaunchOnOutput(launchOutput);
  if (platform.hasXdgActivation()) {
    platform.requestActivationTokenAsync(launchSurface, appId, std::move(launch));
  } else {
    launch({});
  }
}

void TaskbarWidget::activateOrLaunchPinned(const TaskModel& task, bool primaryClick, wl_surface* origin) {
  bool excluded = false;
  auto windows = windowsForTask(task, &excluded);
  if (windows.empty()) {
    if (!excluded && toplevelOutputFilter() != nullptr) {
      const auto runningElsewhere = [&](const std::string& id) {
        return !m_platform.enrichedWindowsForApp(id, task.startupWmClassLower).empty();
      };
      excluded = runningElsewhere(task.idLower)
          || (!task.appIdLower.empty() && task.appIdLower != task.idLower && runningElsewhere(task.appIdLower));
    }
    launchDesktopEntry(task, excluded, origin);
    return;
  }
  if (windows.size() == 1) {
    if (primaryClick) {
      m_platform.activateOrMinimizeToplevelInfo(windows[0]);
    } else {
      m_platform.activateToplevelInfo(windows[0]);
    }
    return;
  }

  const std::string cycleKey = !task.desktopEntryId.empty() ? task.desktopEntryId : task.idLower;
  std::size_t& cursor = m_groupedAppCycleCursor[cycleKey];
  if (cursor >= windows.size()) {
    cursor = 0;
  }
  m_platform.activateToplevelInfo(windows[cursor]);
  cursor = (cursor + 1) % windows.size();
}

void TaskbarWidget::applyPinnedMerge(std::vector<TaskModel>& tasks) {
  const auto& pinnedIds = pinnedConfigIds();
  if (pinnedIds.empty()) {
    return;
  }

  const auto pinnedEntries = shell::dock::pinned_apps::resolveEntries(pinnedIds);
  if (pinnedEntries.empty()) {
    return;
  }

  std::vector<bool> consumed(tasks.size(), false);
  std::vector<TaskModel> merged;
  merged.reserve(pinnedEntries.size() + tasks.size());

  for (const auto& entry : pinnedEntries) {
    std::vector<std::size_t> matching;
    matching.reserve(tasks.size());
    for (std::size_t i = 0; i < tasks.size(); ++i) {
      if (!consumed[i] && taskMatchesDesktopEntry(tasks[i], entry)) {
        matching.push_back(i);
      }
    }

    TaskModel tile{};
    tile.pinned = true;
    tile.desktopEntryId = entry.id;
    tile.idLower = !entry.idLower.empty() ? entry.idLower : StringUtils::toLower(entry.id);
    tile.startupWmClassLower = entry.startupWmClassLower;
    tile.nameLower = entry.nameLower;
    tile.appId = entry.id;
    tile.appIdLower = tile.idLower;
    tile.icon = resolveIcon(entry.id, entry.icon);
    tile.title = entry.name;

    if (matching.empty()) {
      tile.running = false;
      tile.active = false;
      tile.firstHandle = nullptr;
      tile.handleKey = 0;
      tile.instanceCount = 0;
      merged.push_back(std::move(tile));
      continue;
    }

    std::size_t rep = matching.front();
    for (const std::size_t index : matching) {
      if (tasks[index].active) {
        rep = index;
        break;
      }
    }

    tile = tasks[rep];
    tile.pinned = true;
    tile.running = true;
    tile.desktopEntryId = entry.id;
    tile.instanceCount = 0;
    tile.minimizedCount = 0;
    tile.here = false;
    for (const std::size_t index : matching) {
      tile.here = tile.here || tasks[index].here;
      tile.instanceCount += tasks[index].instanceCount;
      tile.minimizedCount += tasks[index].minimizedCount;
    }
    if (tile.idLower.empty()) {
      tile.idLower = entry.idLower;
    }
    if (tile.startupWmClassLower.empty()) {
      tile.startupWmClassLower = entry.startupWmClassLower;
    }
    if (tile.icon.path.empty()) {
      tile.icon = resolveIcon(entry.id, entry.icon);
    }
    merged.push_back(std::move(tile));
    for (const std::size_t index : matching) {
      consumed[index] = true;
    }
  }

  for (std::size_t i = 0; i < tasks.size(); ++i) {
    if (!consumed[i]) {
      merged.push_back(std::move(tasks[i]));
    }
  }
  tasks = std::move(merged);
}

void TaskbarWidget::filterActiveWorkspaceTasks(
    std::vector<TaskModel>& tasks, const std::vector<WorkspaceModel>& workspaces
) {
  std::unordered_set<std::string> activeKeys;
  for (const auto& model : workspaces) {
    if (model.workspace.active) {
      activeKeys.insert(model.key);
      if (!model.workspace.id.empty()) {
        activeKeys.insert(model.workspace.id);
      }
      if (!model.workspace.name.empty()) {
        activeKeys.insert(model.workspace.name);
      }
    }
  }
  if (!activeKeys.empty()) {
    std::erase_if(tasks, [&](const TaskModel& task) {
      return !task.workspaceKey.empty() && !activeKeys.contains(task.workspaceKey);
    });
  }
}

TaskbarWidget::VisibleTaskWindows TaskbarWidget::visibleTaskWindows(const std::vector<TaskModel>& tasks) {
  VisibleTaskWindows visible;
  visible.reserve(tasks.size());
  for (const TaskModel& task : tasks) {
    visible.emplace(task.handleKey, task.workspaceKey);
  }
  return visible;
}

bool TaskbarWidget::windowScopeChanged(std::uintptr_t key, const VisibleTaskWindows& next) const {
  const auto before = m_visibleTaskWindows.find(key);
  const auto after = next.find(key);
  if (before == m_visibleTaskWindows.end() || after == next.end()) {
    return (before == m_visibleTaskWindows.end()) != (after == next.end());
  }
  return before->second != after->second;
}

void TaskbarWidget::filterTaskWindows(
    std::vector<ToplevelInfo>& windows, const VisibleTaskWindows& visible, std::string_view workspaceKey
) {
  std::erase_if(windows, [&](const ToplevelInfo& window) {
    const auto it = visible.find(taskHandleKey(window));
    return it == visible.end() || (!workspaceKey.empty() && it->second != workspaceKey);
  });
}

void TaskbarWidget::combineAppTasks(std::vector<TaskModel>& tasks) {
  std::unordered_map<std::string, std::size_t> appTasks;
  std::vector<TaskModel> combined;
  combined.reserve(tasks.size());
  for (auto& task : tasks) {
    if (!task.idLower.empty()) {
      const auto [it, inserted] = appTasks.try_emplace(task.idLower, combined.size());
      if (!inserted) {
        TaskModel& representative = combined[it->second];
        const auto count = representative.instanceCount + task.instanceCount;
        const auto minimized = representative.minimizedCount + task.minimizedCount;
        const bool here = representative.here || task.here;
        if (task.active && !representative.active) {
          const auto handleKey = representative.handleKey;
          const auto order = representative.order;
          const auto workspaceOrder = representative.workspaceOrder;
          representative = std::move(task);
          representative.handleKey = handleKey;
          representative.order = order;
          representative.workspaceOrder = workspaceOrder;
        }
        representative.instanceCount = count;
        representative.here = here;
        representative.minimizedCount = minimized;
        continue;
      }
    }
    combined.push_back(std::move(task));
  }
  tasks = std::move(combined);
}

void TaskbarWidget::dropUnpinnedTasks(std::vector<TaskModel>& tasks, bool showRunning) {
  if (!showRunning) {
    std::erase_if(tasks, [](const TaskModel& task) { return !task.pinned; });
  }
}

void TaskbarWidget::setAppMenu(std::unique_ptr<WindowMenuWidget> menu) {
  m_appMenu = std::move(menu);
  m_appMenu->setUpdateCallback([this] { requestUpdate(); });
  m_appMenu->setRedrawCallback([this] { requestRedraw(); });
}

bool TaskbarWidget::toggleAppMenu() {
  if (m_appMenu == nullptr || (m_menuTile == nullptr && !isDock()) || m_drag.active || m_dragParked) {
    return false;
  }
  m_previewOpenTimer.stop();
  if (m_preview != nullptr) {
    m_preview->close();
  }
  return m_appMenu->toggleAppMenu(true);
}

float TaskbarWidget::minMenuRoom() const {
  if (!m_appMenu || !m_appMenu->root() || !m_appMenu->root()->visible()) {
    return 0.0F;
  }
  return m_appMenu->width() + 2.0F * m_tilePitchMain - m_tileGap;
}

void TaskbarWidget::create() {
  auto container = ui::inputArea({});

  auto root = ui::row({
      .out = &m_root,
      .align = FlexAlign::Center,
      .gap = Style::spaceSm,
  });

  root->addChild(
      ui::row({
          .out = &m_taskStrip,
          .align = FlexAlign::Center,
          .gap = Style::spaceSm,
      })
  );

  container->addChild(std::move(root));
  if (isDock()) {
    m_motion.attach(
        *container, m_animations, [this] { resizeLaidOut(m_motion.width(), this->root()->height()); },
        [this] { requestRedraw(); }
    );
  }
  if (m_appMenu) {
    m_rebuildPending = true;
    m_menuTile = nullptr;
    m_appMenu->create();
    container->addChild(m_appMenu->releaseRoot());
  }
  setRoot(std::move(container));

  m_appIconColorizeConn = shellAppIconColorizationChanged().connect([this] {
    m_rebuildPending = true;
    requestUpdate();
  });
}

void TaskbarWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  if (m_root == nullptr || m_taskStrip == nullptr) {
    return;
  }

  const bool wasVertical = m_vertical;
  m_vertical = containerHeight > containerWidth;
  if (m_vertical != wasVertical) {
    m_rebuildPending = true;
  }
  m_containerWidth = containerWidth;
  m_containerHeight = containerHeight;
  const std::uint64_t textMetricsGeneration = renderer.textMetricsGeneration();
  if (m_textMetricsGeneration != textMetricsGeneration) {
    m_textMetricsGeneration = textMetricsGeneration;
    m_rebuildPending = true;
  }

  m_root->setDirection(m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal);
  m_root->setAlign(FlexAlign::Center);
  m_root->setGap(Style::spaceSm * m_contentScale);

  m_taskStrip->setDirection(m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal);
  m_taskStrip->setAlign(FlexAlign::Center);
  if (!m_groupByWorkspace) {
    m_taskStrip->setGap(static_cast<float>(m_configOptions.itemSpacing) * m_contentScale);
  }

  if (m_appMenu) {
    m_appMenu->layout(renderer, containerWidth, containerHeight);
  }
  const bool rebuilt = std::exchange(m_rebuildPending, false);
  if (rebuilt) {
    rebuild(renderer);
  }

  const bool showArrow = m_menuTile != nullptr && !m_drag.active && !m_dragParked;
  if (m_menuTile != nullptr) {
    const float width = m_menuTileWidth + (showArrow ? m_appMenu->width() : 0.0F);
    m_menuTile->setFrameSize(width, m_menuTile->height());
    if (m_menuCell) {
      m_menuCell->setSize(width, m_menuCell->height());
    }
    // Keep the strip centred while a drag temporarily restores equal task pitch.
    m_taskStrip->setPadding(0.0F, showArrow ? 0.0F : m_appMenu->width(), 0.0F, 0.0F);
  }
  applyDragLayout();
  m_root->layout(renderer);
  if (m_appMenu && isDock()) {
    // No arrow in the pill: the menu opens from the app's icon, or from "+N" while the app is behind that.
    auto* target = m_appMenu->outerNode();
    const InputArea* from = m_more.area;
    for (const TaskTile& tile : m_taskTiles) {
      if (tile.taskIndex < m_tasks.size() && m_tasks[tile.taskIndex].active) {
        from = tile.area;
      }
    }
    target->setVisible(from != nullptr);
    target->setOpacity(0.0F);
    target->setHitTestVisible(false);
    if (from != nullptr) {
      target->setPosition(
          std::round(m_root->x() + m_taskStrip->x() + from->x() + (from->width() - target->width()) * 0.5F),
          std::round((m_root->height() - target->height()) * 0.5F)
      );
    }
  } else if (m_appMenu) {
    auto* target = m_appMenu->outerNode();
    target->setVisible(showArrow);
    if (showArrow) {
      const float pad = std::max(0.0F, (m_menuTile->height() - target->height()) * 0.5F);
      target->setHitTestOutset({.top = pad, .bottom = pad});
      m_appMenu->root()->setHitTestOutset({.top = pad, .bottom = pad});
      target->setPosition(m_root->x() + m_taskStrip->x() + m_menuTile->x() + m_menuTileWidth,
                          std::round((m_root->height() - target->height()) * 0.5F));
    }
  }
  if (Node* container = root(); container != nullptr && container != m_root) {
    container->setFrameSize(m_root->width(), m_root->height());
    if (isDock()) {
      // The places are known now: what is new opens in them, what moved glides, and the pill grows or shrinks to them.
      placeDockTiles();
      if (rebuilt) {
        syncDockTiles(renderer);
      }
      container->setFrameSize(m_motion.width(), m_root->height());
      container->setClipChildren(m_motion.resizing());
      container->setClipOutset(dockIconOverhang(), dockIconOverhang(), 0.0F, dockIconOverhang());
      container->setVisible(!m_tasks.empty());
      container->setParticipatesInLayout(!m_tasks.empty());
    }
  }
}

void TaskbarWidget::doUpdate(Renderer& renderer) {
  if (m_appMenu) {
    const bool visible = m_appMenu->root()->visible();
    m_appMenu->update(renderer);
    if (m_appMenu->holdsAnchor()) {
      return;
    }
    if (visible != m_appMenu->root()->visible()) {
      m_rebuildPending = m_rebuildPending || !isDock(); // no arrow in the pill, so no icon makes room
      root()->markLayoutDirty();
    }
  }
  updateModels();
  syncProgress();
  for (const auto& clock : m_clocks) {
    shell::syncClockHands(clock);
  }
  if (isDock() && !m_rebuildPending) {
    syncDockTiles(renderer);
  }
  if (m_focusedOutputOnly) {
    // Focus moving between two other outputs changes which workspace is styled as focused.
    wl_output* focusedOutput = m_platform.preferredInteractiveOutput();
    if (focusedOutput != m_lastFocusedOutput) {
      m_lastFocusedOutput = focusedOutput;
      m_rebuildPending = true;
      if (root() != nullptr) {
        root()->markLayoutDirty();
      }
    }
  }
}

void TaskbarWidget::rebuild(Renderer& renderer) {
  if (m_taskStrip == nullptr) {
    return;
  }
  m_menuTile = nullptr;
  m_menuCell = nullptr;
  m_clocks.clear();
  // The strip's children are about to be destroyed; drop the gesture and its visuals so nothing
  // outlives the nodes they point at.
  m_drag = {};
  m_touchHold = {};
  m_dragFloatTile = nullptr;
  m_dragSpacer = nullptr;
  m_leavingSpacers.clear();
  m_dragParked = false;
  m_more = {};
  m_dockSays.clear();
  // What a dock showed until now: a place that is gone fades out where it stood.
  struct Shown {
    std::string place;
    std::unique_ptr<Node> tile;
  };
  std::vector<Shown> before;
  if (isDock()) {
    for (const TaskTile& tile : std::exchange(m_taskTiles, {})) {
      before.push_back({.place = tile.place, .tile = m_taskStrip->removeChild(tile.area)});
    }
  }
  m_taskTiles.clear();
  m_taskTiles.reserve(m_tasks.size());
  clearChildren(m_taskStrip);
  buildTaskButtons(renderer);
  syncProgress();
  for (Shown& shown : before) {
    if (shown.tile != nullptr && !std::ranges::contains(m_taskTiles, shown.place, &TaskTile::place)) {
      const float x = m_root->x() + m_taskStrip->x() + shown.tile->x() + shown.tile->translationX();
      const float y = m_root->y() + m_taskStrip->y() + shown.tile->y();
      m_motion.takeLeaving(std::move(shown.tile), x, y);
    }
  }
}

void TaskbarWidget::clearChildren(Flex* flex) const {
  while (flex != nullptr && !flex->children().empty()) {
    flex->removeChild(flex->children().back().get());
  }
}

void TaskbarWidget::buildTaskButtons(Renderer& renderer) {
  if (m_taskStrip == nullptr) {
    return;
  }
  const float effectiveIconScale =
      m_groupByWorkspace && m_workspaceGroupContent != WorkspaceGroupContent::Icons ? taskbarBarIconScale()
                                                                                    : m_configOptions.iconScale;
  float iconSize = std::round(Style::baseGlyphSize * effectiveIconScale * m_contentScale);
  float tilePadding = Style::spaceXs * 0.35F * m_contentScale;
  float tileSize = std::round(iconSize + tilePadding * 2.0F);
  if (m_configOptions.cellSize > 0) {
    tileSize = std::max(iconSize, std::round(static_cast<float>(m_configOptions.cellSize) * m_contentScale));
    tilePadding = std::floor((tileSize - iconSize) * 0.5F);
  }
  const float barCross = m_vertical ? m_containerWidth : m_containerHeight;
  const float capsuleThickness = barCapsuleThicknessFor(m_configService, m_barName);
  const bool barCapsule = barCapsuleSpec().enabled;
  const float shellCross = taskbarShellCross(barCross, barCapsule, capsuleThickness);
  const float crossExtent = taskbarGroupedCrossBudget(
      shellCross, barCapsule, m_groupByWorkspace && m_workspaceGroupCapsule,
      barCapsuleSpec().border.has_value() ? barCapsuleSpec().borderWidth : 0.0F, m_contentScale
  );
  const float groupBorderInset = Style::borderWidth * m_contentScale;
  const float groupOutlineInset = m_workspaceGroupCapsule ? groupBorderInset : 0.0F;
  const float groupedCrossInner = crossExtent > 0.0F && m_groupByWorkspace && m_workspaceGroupCapsule
      ? std::max(0.0F, crossExtent - groupBorderInset * 2.0F)
      : crossExtent;
  const float groupedMinPad = std::round(std::max(1.0F, Style::spaceXs * 0.35F * m_contentScale));
  const float tileCrossLimit = m_groupByWorkspace && m_workspaceGroupCapsule
      ? std::max(0.0F, groupedCrossInner - groupedMinPad * 2.0F)
      : crossExtent;
  if (crossExtent > 0.0F && tileSize > tileCrossLimit + 0.5F) {
    const float maxTile = std::max(0.0F, tileCrossLimit);
    const float padCap = std::floor(std::max(0.0F, (maxTile - iconSize) * 0.5F));
    tilePadding = std::min(tilePadding, padCap);
    tileSize = std::round(iconSize + tilePadding * 2.0F);
    if (tileSize > maxTile + 0.5F) {
      iconSize = std::floor(std::max(0.0F, maxTile - tilePadding * 2.0F));
      tileSize = std::round(iconSize + tilePadding * 2.0F);
    }
  }
  const float tileGap = static_cast<float>(m_configOptions.itemSpacing) * m_contentScale;

  const FontWeight fontWeight = labelFontWeight();
  const std::string fontFamily = labelFontFamily();
  const TextFont labelFont{fontWeight, fontFamily};

  const float maxTileWidth = m_tasks.empty()
      ? m_taskbarMaxWidth * m_contentScale
      : std::floor(
            (m_taskbarMaxWidth * m_contentScale - tileGap * static_cast<float>(m_tasks.size() - 1))
            / static_cast<float>(m_tasks.size())
        );
  // If the title text is too narrow, all it shows is "..." which isn't useful, so we hide it instead.
  const auto metric = renderer.measureText("...", Style::fontSizeCaption * fontScale(), labelFont);
  const float minWindowTitleWidth = (metric.right - metric.left) * 2;
  const float windowTitleGap = Style::spaceXs * m_contentScale;
  const float windowTitleWidth =
      std::min(m_windowTitleMaxWidth * m_contentScale, std::max(0.0F, maxTileWidth - tileSize - windowTitleGap));
  const bool showWindowTitle = m_showWindowTitle && windowTitleWidth > minWindowTitleWidth;
  const float tileWidthWithTitle = tileSize + (showWindowTitle ? windowTitleWidth + windowTitleGap : 0.0F);

  // An icon that grows under the pointer says enough: a patch behind it would stay where the icon leaves.
  auto attachHover = [this](InputArea& area, float width, float height, std::function<void(bool)> onHover = nullptr,
                            bool grows = false) {
    // Running-bar mode (board 1) lights its cells with fill_2, as the buttons beside them.
    const bool cells = m_configOptions.runningBar;
    const DockLens lens = dockLens(width, height, m_contentScale);
    auto hoverBox = ui::box({
        .radius = isDock() ? lens.radius : resolvedBarCapsuleRadius(width, height),
        .width = isDock() ? lens.width : width,
        .height = isDock() ? lens.height : height,
        .configure = [&](Box& box) {
          box.setZIndex(-1);
          if (isDock()) {
            box.setPosition(lens.x, lens.y);
          }
        },
    });
    hoverBox->setHitTestVisible(false);
    hoverBox->setVisible(false);
    auto* hoverBoxPtr = static_cast<Box*>(area.addChild(std::move(hoverBox)));

    auto progress = std::make_shared<float>(0.0F);
    area.setOnEnter([this, hoverBoxPtr, progress, onHover, cells, grows](const InputArea::PointerData&) {
      if (onHover) {
        onHover(true);
      }
      if (m_animations == nullptr || (grows && !MotionService::instance().reduced()))
        return;
      m_animations->cancelForOwner(hoverBoxPtr);
      const ColorSpec fill = cells ? colorSpecFromRole(ColorRole::Fill2) : widgetForegroundOr(colorSpecFromRole(ColorRole::Label1));
      m_animations->animateSpring(
          *progress, 1.0F, Style::spring(Tokens::springFadeOut),
          [this, hoverBoxPtr, fill, progress, cells](float p) {
            *progress = p;
            hoverBoxPtr->setVisible(p > 0.001F);
            ColorSpec c = fill;
            c.alpha = (cells ? 1.0F : 0.1F) * p;
            hoverBoxPtr->setFill(c);
            requestRedraw();
          },
          {}, hoverBoxPtr
      );
      requestFrameTick();
    });
    area.setOnLeave([this, hoverBoxPtr, progress, onHover, cells] {
      if (onHover) {
        onHover(false);
      }
      if (m_animations == nullptr)
        return;
      m_animations->cancelForOwner(hoverBoxPtr);
      const ColorSpec fill = cells ? colorSpecFromRole(ColorRole::Fill2) : widgetForegroundOr(colorSpecFromRole(ColorRole::Label1));
      m_animations->animateSpring(
          *progress, 0.0F, Style::spring(Tokens::springFade),
          [this, hoverBoxPtr, fill, progress, cells](float p) {
            *progress = p;
            hoverBoxPtr->setVisible(p > 0.001F);
            ColorSpec c = fill;
            c.alpha = (cells ? 1.0F : 0.1F) * p;
            hoverBoxPtr->setFill(c);
            requestRedraw();
          },
          {}, hoverBoxPtr
      );
      requestFrameTick();
    });
    return hoverBoxPtr;
  };

  // Only elements of m_tasks have a meaningful position; any other TaskModel would yield a
  // garbage index that the generation check cannot catch.
  const auto taskRefFor = [this](const TaskModel& task) {
    assert(&task >= m_tasks.data() && &task < m_tasks.data() + m_tasks.size());
    return TaskRef{
        .index = static_cast<std::size_t>(&task - m_tasks.data()),
        .generation = m_taskVersion,
    };
  };

  const float tilePitch = (m_vertical ? tileSize : tileWidthWithTitle) + tileGap;
  std::optional<std::size_t> activeTask;
  for (std::size_t i = 0; i < m_tasks.size() && !activeTask.has_value(); ++i) {
    if (m_tasks[i].active) {
      activeTask = i;
    }
  }
  const bool boundedStrip = !m_groupByWorkspace && !m_vertical;
  if (isDock()) {
    activeTask.reset(); // the last place is not given away: an icon keeps its own
  }
  const TaskbarFit fit = fitTaskbarTiles(
      m_tasks.size(), boundedStrip ? m_stripRoom : std::numeric_limits<float>::infinity(), tilePitch, tileGap, activeTask,
      boundedStrip && m_appMenu && m_appMenu->root()->visible() ? m_appMenu->width() : 0.0F
  );
  m_stripFolded = fit.overflow;
  const std::size_t draggableTileCount = reorderEnabled() && !fit.overflow ? pinnedConfigIds().size() : 0;
  auto createTaskTile = [&](TaskRef taskRef, std::vector<TaskRef> cycleCandidates = {}, std::string cycleKey = {},
                            std::size_t badgeCount = 1) {
    // Unreachable at build time: every ref is built from a live m_tasks element at the current
    // generation. Kept as a release-safe guard so a stale ref cannot deref null.
    const TaskModel* taskModel = resolveTask(m_tasks, taskRef, m_taskVersion);
    assert(taskModel != nullptr);
    if (taskModel == nullptr) {
      return ui::inputArea({});
    }
    const TaskModel& task = *taskModel;
    const auto tooltipCandidates = cycleCandidates;
    auto area = ui::inputArea({});
    area->setFrameSize(tileWidthWithTitle, tileSize);
    float tileOpacity = task.active ? m_activeOpacity : m_inactiveOpacity;
    // Pinned-but-not-running tiles are launchers, dim them so they don't read as open apps.
    if (task.pinned && !task.running) {
      tileOpacity *= m_pinnedOpacity;
    }
    area->setOpacity(tileOpacity);
    area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT, BTN_MIDDLE}));
    auto* dragArea = area.get();
    const bool tileDraggable = taskRef.index < draggableTileCount;
    // Running-bar cells darken to fill_3 while the left button is down (board 1).
    auto pressBox = std::make_shared<Box*>(nullptr);
    area->setOnPress([this, dragArea, taskRef, tileDraggable, pressBox](const InputArea::PointerData& data) {
      if (*pressBox != nullptr && data.button == BTN_LEFT) {
        (*pressBox)->setFill(colorSpecFromRole(data.pressed ? ColorRole::Fill3 : ColorRole::Fill2));
        requestRedraw();
      }
      if (isDock() && data.button == BTN_LEFT) {
        pressDockTile(dragArea, data.pressed);
      }
      // m_drag.area is set on press and cleared when the gesture ends, so pointer identity alone
      // says whether this tile owns the live gesture.
      const bool ownsGesture = m_drag.area == dragArea;
      if (!data.pressed) {
        if (data.button == BTN_LEFT) {
          m_touchHold = {};
        }
        if (data.button != BTN_LEFT || !ownsGesture) {
          return;
        }
        // Only commit against the pin list the drag was measured on.
        endDrag(m_drag.generation == m_taskVersion);
        return;
      }
      if (isDock()) {
        if (const TaskModel* pressed = resolveTask(m_tasks, taskRef, m_taskVersion)) {
          readAppMenus(*pressed, true);
        }
      }
      if (data.button != BTN_LEFT) {
        // A second button during a live gesture must not clear its click suppression, otherwise the
        // release opens a context menu on top of the drag.
        if (!m_drag.active && !m_drag.armed) {
          m_suppressTileClick = false;
        }
        return;
      }
      // A left press always starts fresh: abandon a tile still held from a lost release or grab,
      // then drop suppression left over from a gesture that ended outside its tile.
      endDrag(false);
      m_suppressTileClick = false;
      const bool touch = isDock() && m_platform.wayland().lastInputSource() == InputSource::Touch;
      if (touch) {
        holdTouch(taskRef, *dragArea, data);
      }
      // While the last drop is parked, applyDragLayout() holds the strip as it is, so a new drag could not float
      // its tile and would glide into the old drop's gap; this press stays a plain click.
      if (!tileDraggable || m_dragParked) {
        return;
      }
      m_drag.generation = m_taskVersion;
      m_drag.sourceIndex = taskRef.index;
      m_drag.targetIndex = taskRef.index;
      m_drag.startMain = pointerMainOnStrip(*dragArea, data.localX, data.localY);
      m_drag.currentMain = m_drag.startMain;
      m_drag.area = dragArea;
      m_drag.touch = touch;
      if (touch) {
        return; // holdTouch() arms it
      }
      m_drag.holdTimer.start(kDragHoldDelay, [this, dragArea] {
        if (m_drag.area == dragArea && !m_drag.active) {
          m_drag.armed = true;
        }
      });
    });
    if (tileDraggable || isDock()) {
      area->setOnMotion([this, dragArea](const InputArea::PointerData& data) {
        if (m_touchHold.area == dragArea
            && std::hypot(data.localX - m_touchHold.x, data.localY - m_touchHold.y)
                >= Style::dragStartThreshold * m_contentScale) {
          m_touchHold = {};
        }
        // Without the ownership check a plain hover would satisfy the distance check below and
        // start a drag on a tile nobody is holding.
        if (m_drag.area != dragArea) {
          return;
        }
        if (m_drag.generation != m_taskVersion) {
          endDrag(false);
          return;
        }
        const float main = pointerMainOnStrip(*dragArea, data.localX, data.localY);
        if (!m_drag.active) {
          const bool travelled = std::abs(main - m_drag.startMain) >= Style::dragStartThreshold * m_contentScale;
          if ((!m_drag.armed || m_drag.touch) && !travelled) {
            return;
          }
          m_drag.holdTimer.stop();
          m_drag.armed = true;
          beginDrag();
        }
        m_drag.currentMain = main;
        updateDragTarget();
        moveDragTile();
      });
      area->setOnCancel([this, dragArea] {
        if (m_touchHold.area == dragArea) {
          m_touchHold = {};
        }
        pressDockTile(dragArea, false);
        if (m_drag.area != dragArea) {
          return;
        }
        // Pointer capture is gone (leave or compositor grab), so no release will arrive: tear the
        // whole gesture down, hold timer included.
        endDrag(false);
      });
    }

    const WorkspaceModel* taskWorkspace = nullptr;
    if (m_groupByWorkspace && !task.workspaceKey.empty()) {
      for (const auto& workspace : m_workspaces) {
        if (taskInWorkspaceGroup(task, workspace)) {
          taskWorkspace = &workspace;
          break;
        }
      }
    }
    if (task.firstHandle != nullptr
        || !task.workspaceWindowId.empty()
        || taskWorkspace != nullptr
        || !cycleCandidates.empty()
        || task.pinned
        || isDock()) {
      auto* areaPtr = area.get();
      area->setOnClick([this, taskRef, areaPtr, cycleCandidates = std::move(cycleCandidates),
                        cycleKey = std::move(cycleKey)](const InputArea::PointerData& data) {
        if (m_drag.active || m_drag.armed) {
          // A click arriving mid-gesture is a second button pressed during a drag: it must neither
          // activate the app nor open a context menu over the moving tile.
          return;
        }
        if (m_suppressTileClick) {
          m_suppressTileClick = false;
          return;
        }
        const TaskModel* current = resolveTask(m_tasks, taskRef, m_taskVersion);
        if (current == nullptr) {
          return;
        }

        if (current->pinned || isDock()) {
          if (data.button == BTN_MIDDLE) {
            if (current->running) {
              closeTaskModel(*current);
            }
            return;
          }
          if (data.button == BTN_LEFT) {
            activateOrLaunchPinned(*current);
            return;
          }
          if (data.button == BTN_RIGHT && areaPtr != nullptr) {
            openTaskContextMenu(*current, *areaPtr);
          }
          return;
        }
        if (data.button == BTN_MIDDLE) {
          if (!cycleCandidates.empty()) {
            for (const TaskRef candidate : cycleCandidates) {
              const TaskModel* currentCandidate = resolveTask(m_tasks, candidate, m_taskVersion);
              if (currentCandidate != nullptr && currentCandidate->active) {
                closeTaskModel(*currentCandidate);
                return;
              }
            }
          }
          closeTaskModel(*current);
          return;
        }
        if (data.button == BTN_LEFT) {
          if (!cycleCandidates.empty()) {
            std::size_t& cursor = m_groupedAppCycleCursor[cycleKey];
            if (cursor >= cycleCandidates.size()) {
              cursor = 0;
            }
            const TaskModel* target = resolveTask(m_tasks, cycleCandidates[cursor], m_taskVersion);
            cursor = (cursor + 1) % cycleCandidates.size();
            if (target != nullptr) {
              activateTaskModel(*target);
            }
            return;
          }
          activateTaskModel(*current, true);
          return;
        }
        if (data.button == BTN_RIGHT
            && areaPtr != nullptr
            && (current->firstHandle != nullptr || !current->exactWindowId.empty())) {
          openTaskContextMenu(*current, *areaPtr, cycleCandidates);
        }
      });
    } else {
      area->setEnabled(false);
    }

    auto content = ui::flex(
        m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
        {
            .align = FlexAlign::Center,
            .justify = showWindowTitle ? FlexJustify::Start : FlexJustify::Center,
            .gap = showWindowTitle ? windowTitleGap : tilePadding,
            .width = tileWidthWithTitle,
            .height = tileSize,
        }
    );

    auto iconHost = ui::box({.fill = clearColorSpec(), .width = iconSize, .height = iconSize});
    if (!task.icon.path.empty()) {
      auto image = ui::image({
          .fit = ImageFit::Contain,
          .width = iconSize,
          .height = iconSize,
      });
      if (task.icon.symbolic) {
        image->setForegroundTint(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
      } else {
        image->setAppIconColorization(effectiveAppIconTint(m_configService.config()));
      }
      // A task change rebuilds every tile: the shared cache decodes each icon once, off the main thread.
      // A failed decode rebuilds the tiles, which then take the glyph.
      Image* raw = image.get();
      image->setAsyncReadyCallback([this, raw] {
        if (raw->asyncFailed()) {
          m_rebuildPending = true;
          requestUpdate();
        } else {
          requestRedraw();
        }
      });
      const std::string clockFace = task.icon.symbolic ? std::string() : shell::clockFacePath(task.icon.path);
      // An icon that grows is decoded at twice its size: its half-size mip level is then the icon at rest, pixel for pixel.
      const int decodeSize = static_cast<int>(std::round(iconSize)) * (isDock() && kDockIconZoom > 1.0F ? 2 : 1);
      const bool shown =
          image->load(
              renderer, clockFace.empty() ? task.icon.path : clockFace, {.targetSize = decodeSize, .mipmap = true}
          )
          != ImageLoad::Failed;
      if (shown) {
        if (!clockFace.empty()) {
          m_clocks.push_back(shell::addClockHands(
              renderer, *image, iconSize, decodeSize,
              effectiveAppIconTint(m_configService.config()), [this] { requestRedraw(); }
          ));
        }
        iconHost->addChild(std::move(image));
      } else {
        auto glyph = ui::glyph({
            .glyph = "app-window",
            .glyphSize = iconSize,
        });
        glyph->measure(renderer);
        iconHost->addChild(std::move(glyph));
      }
    } else {
      auto glyph = ui::glyph({
          .glyph = "apps",
          .glyphSize = iconSize,
      });
      glyph->measure(renderer);
      iconHost->addChild(std::move(glyph));
    }

    Node* iconPtr = content->addChild(std::move(iconHost));

    Label* titleLabelPtr = nullptr;
    if (showWindowTitle) {
      auto label = ui::label({
          .text = displayTitle(task),
          .fontSize = Style::fontSizeCaption * fontScale(),
          .fontWeight = fontWeight,
          .fontFamily = fontFamily,
          .maxWidth = windowTitleWidth,
          .maxLines = 1,
      });
      titleLabelPtr = label.get();
      label->measure(renderer);
      content->addChild(std::move(label));
    }

    area->addChild(std::move(content));

    if (badgeCount > 1 && isDock()) {
      // Its windows show when the pointer rests on it.
    } else if (badgeCount > 1 && !m_groupByWorkspace) {
      // Stacked plate (board desktop-layouts v2, Windows taskbar): a fill_3 card behind the icon, offset 3 right and
      // 1 up on a 24 px icon.
      const float unit = iconSize / 24.0F;
      auto plate = ui::box({
          .fill = colorSpecFromRole(ColorRole::Fill3),
          .radius = std::round(Style::scaledRadius(Tokens::componentTaskbarStackPlateRadius, unit)),
          .width = iconSize,
          .height = iconSize,
      });
      plate->setHitTestVisible(false);
      plate->setZIndex(-1);
      const float iconLeft = showWindowTitle ? 0.0F : centeredOffset(tileSize, iconSize);
      plate->setPosition(
          std::round(iconLeft + 3.0F * unit), std::round(centeredOffset(tileSize, iconSize) - 1.0F * unit)
      );
      area->addChild(std::move(plate));
    } else if (badgeCount > 1) {
      const std::size_t dotCount = badgeCount >= 4 ? 3U : (badgeCount == 3 ? 2U : 1U);
      const float dotSize = std::round(std::max(2.0F, Style::baseGlyphSize * 0.16F * m_contentScale));
      const float dotGap = std::round(std::max(1.0F, dotSize * 0.55F));
      const float runHeight =
          dotSize * static_cast<float>(dotCount) + dotGap * static_cast<float>(dotCount > 0 ? dotCount - 1 : 0);
      const float iconRightInset = std::round(std::max(1.0F, iconSize * 0.08F));
      const float dotX = std::round(centeredOffset(tileSize, iconSize) + iconSize - dotSize - iconRightInset);
      const float startY = std::round(centeredOffset(tileSize, iconSize) + (iconSize - runHeight) * 0.5F);
      const ColorSpec dotColor = colorSpecFromRole(ColorRole::Accent, 0.9F);

      for (std::size_t i = 0; i < dotCount; ++i) {
        auto dot = ui::box({
            .fill = dotColor,
            .radius = resolvedBarCapsuleRadius(dotSize, dotSize),
            .width = dotSize,
            .height = dotSize,
        });
        dot->setPosition(dotX, std::round(startY + static_cast<float>(i) * (dotSize + dotGap)));
        area->addChild(std::move(dot));
      }
    }

    Box* indicatorPtr = nullptr;
    Box* activeCellPtr = nullptr;
    if (isDock()) {
      // Its mark; the lens behind the app in use belongs to the pill (m_motion).
      indicatorPtr = static_cast<Box*>(area->addChild(ui::box({.visible = false})));
      indicatorPtr->setHitTestVisible(false);
    } else if (m_configOptions.runningBar && task.running) {
      auto cell = ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = Style::spaceSm * m_contentScale,
                           .width = tileSize, .height = tileSize});
      cell->setHitTestVisible(false);
      cell->setZIndex(-2);
      activeCellPtr = static_cast<Box*>(area->addChild(std::move(cell)));
      indicatorPtr = static_cast<Box*>(area->addChild(ui::box({})));
      indicatorPtr->setHitTestVisible(false);
      styleRunningBar(*indicatorPtr, activeCellPtr, task.active, tileSize);
    }
    ProgressBar* progressPtr = nullptr;
    if (m_configOptions.runningBar && m_activities != nullptr) {
      // As wide as the icon, on the line of the running bar; a pinned app shows it too while its work runs elsewhere.
      const float h = std::round((isDock() ? kDockMark : Style::spaceXs) * m_contentScale);
      auto bar = std::make_unique<ProgressBar>();
      bar->setSize(iconSize, h);
      bar->setRadius(h * 0.5F);
      bar->setPosition(
          std::round((tileSize - iconSize) * 0.5F), tileSize - h - std::round(Tokens::spaceP2 * m_contentScale)
      );
      bar->setHitTestVisible(false);
      bar->setVisible(false);
      progressPtr = static_cast<ProgressBar*>(area->addChild(std::move(bar)));
    }
    Box* badgePtr = nullptr;
    Label* badgeLabelPtr = nullptr;
    if (isDock()) {
      auto badge = ui::box({.out = &badgePtr, .fill = colorSpecFromRole(ColorRole::Danger), .visible = false});
      badge->setHitTestVisible(false);
      badge->setZIndex(1);
      badge->addChild(ui::label({
          .out = &badgeLabelPtr,
          .fontSize = kDockBadgeText * m_contentScale,
          .fontWeight = FontWeight::Bold,
          .color = fixedColorSpec(Color{.r = 1.0F, .g = 1.0F, .b = 1.0F}),
      }));
      area->addChild(std::move(badge));
    }
    if (m_showActiveIndicator && !m_configOptions.runningBar) {
      const float d = std::max(4.0F, std::round(Style::baseGlyphSize * 0.32F * m_contentScale));
      const float groupedCapsuleInset =
          (m_groupByWorkspace && m_workspaceGroupCapsule ? Style::borderWidth : 0.0F) * m_contentScale;
      const float bottomInset = 0.25F * m_contentScale + groupedCapsuleInset;
      if (showWindowTitle) {
        const float lineThickness = d * 0.5F;
        auto indicator = ui::box({
            .fill = m_activeIndicatorColor,
            .radius = lineThickness * 0.5F,
            .width = tileWidthWithTitle - tilePadding * 2,
            .height = lineThickness,
        });
        indicatorPtr = indicator.get();
        indicator->setVisible(task.active);
        indicator->setPosition(tilePadding, std::round(tileSize));
        area->addChild(std::move(indicator));
      } else {
        auto indicator = ui::box({
            .fill = m_activeIndicatorColor,
            .radius = resolvedBarCapsuleRadius(d, d),
            .width = d,
            .height = d,
        });
        indicatorPtr = indicator.get();
        indicator->setVisible(task.active);
        indicator->setPosition(std::round((tileSize - d) * 0.5F), std::round(tileSize - d - bottomInset));
        area->addChild(std::move(indicator));
      }
    }
    // Installed even for a currently empty title: a title arriving later must surface without a
    // rebuild. Empty content measures to nothing, so the popup never shows.
    area->setTooltipProvider([this, taskRef, tooltipCandidates] -> TooltipContent {
      const TaskModel* current = resolveTask(m_tasks, taskRef, m_taskVersion);
      // A running button shows its window previews instead.
      if (current == nullptr || (m_configOptions.windowPreviews && current->running)) {
        return TooltipContent{std::monostate{}};
      }
      std::size_t minimized = current->minimizedCount;
      if (!tooltipCandidates.empty()) {
        minimized = 0;
        for (const TaskRef candidate : tooltipCandidates) {
          const TaskModel* member = resolveTask(m_tasks, candidate, m_taskVersion);
          if (member != nullptr) {
            minimized += member->minimizedCount;
          }
        }
      }
      const std::size_t count = tooltipCandidates.empty() ? current->instanceCount : tooltipCandidates.size();
      const std::string text = taskTooltip(*current, minimized, count);
      return !text.empty() ? TooltipContent{text} : TooltipContent{std::monostate{}};
    });
    std::string place = isDock() ? dockPlace(task) : std::string();
    while (isDock() && std::ranges::contains(m_taskTiles, place, &TaskTile::place)) {
      place += '\''; // an app the desktop entries know under two names
    }
    m_taskTiles.push_back({
        .taskIndex = taskRef.index,
        .area = area.get(),
        .wholeApp = task.pinned || isDock() || !tooltipCandidates.empty() || task.instanceCount > 1,
        .titleLabel = titleLabelPtr,
        .activeIndicator = indicatorPtr,
        .activeCell = activeCellPtr,
        .progress = progressPtr,
        .badge = badgePtr,
        .badgeLabel = badgeLabelPtr,
        .icon = iconPtr,
        .place = place,
    });
    InputArea* hoverArea = area.get();
    Box* hoverBox = attachHover(*area, tileWidthWithTitle, tileSize, [this, taskRef, hoverArea](bool entered) {
      hoverTaskPreview(taskRef, *hoverArea, entered);
      if (const TaskModel* near = entered && isDock() ? resolveTask(m_tasks, taskRef, m_taskVersion) : nullptr) {
        readAppMenus(*near, false);
      }
    }, isDock() && m_configOptions.dockMagnification > 1.0F);
    m_taskTiles.back().hoverBox = hoverBox;
    if (m_configOptions.runningBar) {
      *pressBox = hoverBox;
    }
    return area;
  };

  if (m_groupByWorkspace && !m_workspaces.empty()) {
    const float groupGap = Style::spaceXs * m_contentScale;
    const float groupPad = Style::spaceXs * m_contentScale;

    const bool inlineBadge = m_showWorkspaceLabel && m_workspaceLabelPlacement == WorkspaceLabelPlacement::Inside;
    const bool externalBadge = m_showWorkspaceLabel && !inlineBadge;
    const float badgeBase = std::round(std::max(11.0F, Style::baseGlyphSize * 0.72F) * m_contentScale);
    const float externalBadgeFontSize = std::round(Style::fontSizeCaption * 0.72F * fontScale());

    const float externalBadgeCrossLimit = m_vertical && crossExtent > 0.0F
        ? std::max(0.0F, (m_workspaceGroupCapsule ? groupedCrossInner : crossExtent) - 2.0F * groupOutlineInset)
        : 0.0F;

    float stripGap = groupGap;
    float stripPaddingMainStart = 0.0F;
    float stripPaddingCrossStart = 0.0F;
    if (externalBadge) {
      const float badgeGap = std::round(std::max(1.0F, Style::spaceXs * 0.5F * m_contentScale));
      float maxMainStart = 0.0F;
      for (const auto& wsm : m_workspaces) {
        auto measuredDisc =
            measureWorkspaceDiscSize(renderer, wsm.label, externalBadgeFontSize, badgeBase, m_contentScale, labelFont);
        if (m_vertical) {
          measuredDisc = clampWorkspaceDiscToCrossLimit(measuredDisc, externalBadgeCrossLimit);
        }
        const float badgeMain = m_vertical ? measuredDisc.height : measuredDisc.width;
        maxMainStart = std::max(maxMainStart, externalBadgeMainStartInset(m_workspaceLabelPlacement, badgeMain));
      }
      stripPaddingMainStart = std::round(maxMainStart);
      if (m_vertical) {
        stripPaddingMainStart = 0.0F;
        stripPaddingCrossStart = 0.0F;
        stripGap = groupGap;
      } else {
        stripGap = std::max(stripGap, stripPaddingMainStart + badgeGap);
      }
    }
    m_taskStrip->setGap(stripGap);
    if (m_vertical) {
      m_taskStrip->setPadding(stripPaddingMainStart, 0.0F, 0.0F, stripPaddingCrossStart);
    } else {
      m_taskStrip->setPadding(stripPaddingCrossStart, 0.0F, 0.0F, stripPaddingMainStart);
    }

    auto createWorkspaceBadge = [&](const WorkspaceModel& ws, const WorkspaceDiscSize& disc, bool hover) {
      Button::ButtonPalette badgePalette{};
      const ColorSpec fill = m_minimal ? clearColorSpec() : workspaceFillColor(ws);
      const ColorSpec text = workspaceTextColor(ws);
      badgePalette.normal = Button::ButtonStateColors{fill, clearColorSpec(), text};
      badgePalette.hover = badgePalette.normal;
      badgePalette.pressed = badgePalette.normal;
      badgePalette.disabled = badgePalette.normal;
      badgePalette.borderWidth = 0.0F;

      const float badgeFontSize = fitBadgeFontSize(renderer, ws.label, disc.width, disc.height, fontScale(), labelFont);

      auto badge = ui::button({
          .text = ws.label,
          .fontSize = badgeFontSize,
          .customPalette = badgePalette,
          .minWidth = disc.width,
          .minHeight = disc.height,
          .maxWidth = disc.width,
          .maxHeight = disc.height,
          .padding = 0.0F,
          .radius = resolvedBarCapsuleRadius(disc.width, disc.height),
          .width = disc.width,
          .height = disc.height,
          .configure = [fontWeight, fontFamily](Button& b) {
            if (b.label() != nullptr) {
              b.label()->setFontWeight(fontWeight);
              b.label()->setFontFamily(fontFamily);
              b.label()->setTextAlign(TextAlign::Center);
            }
          },
      });

      auto wsCopy = ws.workspace;
      wl_output* const wsHost = workspaceHostOutput(ws);
      badge->setOnClick([this, wsCopy, wsHost] { m_platform.activateWorkspace(wsHost, wsCopy); });

      if (hover) {
        attachHover(*badge->inputArea(), disc.width, disc.height);
      }
      return badge;
    };

    auto createWorkspaceWindowSummary = [&](const WorkspaceModel& ws, const std::vector<const TaskModel*>& tasks) {
      const bool anyActive =
          std::ranges::any_of(tasks, [](const TaskModel* task) { return task != nullptr && task->active; });
      const float summaryOpacity = anyActive ? m_activeOpacity : m_inactiveOpacity;

      auto area = ui::inputArea({});
      area->setOpacity(summaryOpacity);
      area->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
      auto wsCopy = ws.workspace;
      wl_output* const wsHost = workspaceHostOutput(ws);
      area->setOnClick([this, wsCopy, wsHost](const InputArea::PointerData& data) {
        if (data.button == BTN_LEFT) {
          m_platform.activateWorkspace(wsHost, wsCopy);
        }
      });
      std::size_t minimizedCount = 0;
      for (const TaskModel* task : tasks) {
        if (task != nullptr) {
          minimizedCount += task->minimizedCount;
        }
      }
      if (minimizedCount > 0) {
        area->setTooltip(ws.label + "\n" + i18n::tr("common.minimized-count", "count", minimizedCount));
      }

      if (m_workspaceGroupContent == WorkspaceGroupContent::Count) {
        const std::string countText = std::to_string(tasks.size());
        const float countFontSize = std::round(Style::fontSizeCaption * fontScale());
        auto content = ui::flex(
            FlexDirection::Horizontal,
            {
                .align = FlexAlign::Center,
                .justify = FlexJustify::Center,
                .width = tileSize,
                .height = tileSize,
            }
        );
        auto label = ui::label({
            .text = countText,
            .fontSize = countFontSize,
            .fontWeight = fontWeight,
            .fontFamily = fontFamily,
            .color = colorSpecFromRole(ColorRole::Label1),
        });
        label->measure(renderer);
        content->addChild(std::move(label));
        area->setFrameSize(tileSize, tileSize);
        area->addChild(std::move(content));
        attachHover(*area, tileSize, tileSize);
        return area;
      }

      // Dots: one per window along the bar main axis. Cap visible dots and show +N for the rest.
      constexpr std::size_t kMaxVisibleDots = 5;
      std::vector<const TaskModel*> visibleDots;
      visibleDots.reserve(std::min(tasks.size(), kMaxVisibleDots));
      const std::size_t overflow = tasks.size() > kMaxVisibleDots ? tasks.size() - kMaxVisibleDots : 0;
      if (overflow == 0) {
        visibleDots = tasks;
      } else {
        const TaskModel* activeTask = nullptr;
        for (const TaskModel* task : tasks) {
          if (task != nullptr && task->active) {
            activeTask = task;
            break;
          }
        }
        if (activeTask != nullptr) {
          visibleDots.push_back(activeTask);
        }
        for (const TaskModel* task : tasks) {
          if (visibleDots.size() >= kMaxVisibleDots) {
            break;
          }
          if (task == activeTask) {
            continue;
          }
          visibleDots.push_back(task);
        }
      }

      const float dotSize = std::round(std::max(4.0F, Style::baseGlyphSize * 0.28F * m_contentScale));
      const float dotGap = std::round(std::max(2.0F, Style::spaceXs * 0.5F * m_contentScale));
      const float overflowFontSize = std::round(Style::fontSizeCaption * 0.85F * fontScale());
      float overflowLabelWidth = 0.0F;
      float overflowLabelHeight = 0.0F;
      std::string overflowText;
      if (overflow > 0) {
        overflowText = "+" + std::to_string(overflow);
        const TextMetrics tm = renderer.measureText(overflowText, overflowFontSize, labelFont);
        overflowLabelWidth = std::max(tm.right - tm.left, tm.inkRight - tm.inkLeft);
        overflowLabelHeight = tm.bottom - tm.top;
      }

      const std::size_t visibleCount = visibleDots.size();
      const float dotsRun = visibleCount == 0
          ? 0.0F
          : (dotSize * static_cast<float>(visibleCount)
             + dotGap * static_cast<float>(visibleCount > 1 ? visibleCount - 1 : 0));
      const float overflowRun = overflow > 0 ? (dotGap + overflowLabelWidth) : 0.0F;
      const float run = dotsRun + overflowRun;
      const float mainExtent = std::max(tileSize, run + Style::spaceXs * m_contentScale);
      area->setFrameSize(m_vertical ? tileSize : mainExtent, m_vertical ? mainExtent : tileSize);

      auto content = ui::flex(
          m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
          {
              .align = FlexAlign::Center,
              .justify = FlexJustify::Center,
              .gap = dotGap,
              .width = m_vertical ? tileSize : mainExtent,
              .height = m_vertical ? mainExtent : tileSize,
          }
      );
      ColorSpec activeDotFill = m_activeIndicatorColor;
      activeDotFill.alpha = 0.95F;
      for (const TaskModel* task : visibleDots) {
        const bool highlight = task != nullptr && task->active && m_showActiveIndicator;
        const ColorSpec fill =
            highlight ? activeDotFill : colorSpecFromRole(ColorRole::Label1, anyActive ? 0.55F : 0.35F);
        const bool minimized = task != nullptr && allWindowsMinimized(*task);
        auto dot = ui::box({
            .fill = minimized ? clearColorSpec() : fill,
            .radius = resolvedBarCapsuleRadius(dotSize, dotSize),
            .width = dotSize,
            .height = dotSize,
        });
        if (minimized) {
          dot->setBorder(fill, std::max(1.0F, m_contentScale));
        }
        content->addChild(std::move(dot));
      }
      if (overflow > 0) {
        auto overflowLabel = ui::label({
            .text = overflowText,
            .fontSize = overflowFontSize,
            .fontWeight = fontWeight,
            .fontFamily = fontFamily,
            .color = colorSpecFromRole(ColorRole::Label1, anyActive ? 0.7F : 0.5F),
            .width = overflowLabelWidth,
            .height = std::max(dotSize, overflowLabelHeight),
        });
        overflowLabel->measure(renderer);
        content->addChild(std::move(overflowLabel));
      }
      area->addChild(std::move(content));
      attachHover(*area, m_vertical ? tileSize : mainExtent, m_vertical ? mainExtent : tileSize);
      return area;
    };

    std::unordered_set<std::string> cycleKeysThisFrame;
    for (const auto& ws : m_workspaces) {
      std::vector<const TaskModel*> tasks;
      for (const auto& task : m_tasks) {
        if (taskInWorkspaceGroup(task, ws)) {
          tasks.push_back(&task);
        }
      }
      std::ranges::stable_sort(tasks, [](const TaskModel* lhs, const TaskModel* rhs) {
        if (lhs->workspaceOrder != rhs->workspaceOrder) {
          return lhs->workspaceOrder < rhs->workspaceOrder;
        }
        if (lhs->order != rhs->order) {
          return lhs->order < rhs->order;
        }
        return lhs->handleKey < rhs->handleKey;
      });

      std::vector<const TaskModel*> renderedTasks = tasks;
      std::unordered_map<std::uintptr_t, std::vector<TaskRef>> cycleCandidatesByHandle;
      std::unordered_map<std::uintptr_t, std::string> cycleKeyByHandle;
      std::unordered_map<std::uintptr_t, std::size_t> badgeCountByHandle;
      if (m_workspaceGroupContent == WorkspaceGroupContent::Icons && m_groupSingleIconPerApp && !tasks.empty()) {
        struct GroupedTaskItem {
          const TaskModel* representative = nullptr;
          std::string cycleKey;
          std::vector<TaskRef> candidates;
        };
        std::vector<GroupedTaskItem> groupedItems;
        std::unordered_map<std::string, std::size_t> groupedIndexByKey;
        groupedItems.reserve(tasks.size());
        groupedIndexByKey.reserve(tasks.size());

        const std::string cyclePrefix = ws.key + '\n';
        for (const TaskModel* task : tasks) {
          std::string appKey =
              !task->appIdLower.empty() ? task->appIdLower : (!task->idLower.empty() ? task->idLower : task->nameLower);
          if (appKey.empty()) {
            appKey = std::to_string(task->handleKey);
          }
          const std::string groupedKey = cyclePrefix + appKey;
          const auto [it, inserted] = groupedIndexByKey.emplace(groupedKey, groupedItems.size());
          if (inserted) {
            groupedItems.push_back(
                GroupedTaskItem{
                    .representative = task,
                    .cycleKey = groupedKey,
                    .candidates = {taskRefFor(*task)},
                }
            );
          } else {
            auto& grouped = groupedItems[it->second];
            grouped.candidates.push_back(taskRefFor(*task));
            if (!grouped.representative->active && task->active) {
              grouped.representative = task;
            }
          }
        }

        renderedTasks.clear();
        renderedTasks.reserve(groupedItems.size());
        for (auto& grouped : groupedItems) {
          if (grouped.representative == nullptr) {
            continue;
          }
          renderedTasks.push_back(grouped.representative);
          badgeCountByHandle[grouped.representative->handleKey] = grouped.candidates.size();
          if (grouped.candidates.size() > 1) {
            cycleCandidatesByHandle[grouped.representative->handleKey] = std::move(grouped.candidates);
            cycleKeyByHandle[grouped.representative->handleKey] = grouped.cycleKey;
            cycleKeysThisFrame.insert(grouped.cycleKey);
          }
        }
      }

      const bool emptyWorkspace = tasks.empty();
      const bool focusedWorkspace = workspaceUsesFocusedStyle(ws);

      const auto surfaceFill = colorSpecFromRole(ColorRole::Fill2, focusedWorkspace ? 0.52F : 0.18F);

      const auto borderColor = focusedWorkspace ? m_workspaceGroupActiveBorder : m_workspaceGroupInactiveBorder;

      const float crossSize = std::round(tileSize + groupPad * 2.0F);

      float groupPadTop = groupPad;
      float groupPadRight = groupPad;
      float groupPadBottom = groupPad;
      float groupPadLeft = groupPad;
      std::optional<WorkspaceDiscSize> externalBadgeDisc;
      if (externalBadge) {
        externalBadgeDisc =
            measureWorkspaceDiscSize(renderer, ws.label, externalBadgeFontSize, badgeBase, m_contentScale, labelFont);
        if (m_vertical) {
          *externalBadgeDisc = clampWorkspaceDiscToCrossLimit(*externalBadgeDisc, externalBadgeCrossLimit);
        }
        if (!tasks.empty() || m_vertical) {
          const float half =
              std::round(m_vertical ? externalBadgeDisc->height * 0.6F : externalBadgeDisc->width * 0.6F);
          if (m_vertical) {
            groupPadTop += half;
          } else {
            groupPadLeft += half;
          }
        }
      }
      if (groupedCrossInner > 0.0F) {
        if (m_vertical) {
          const float maxCrossPad = std::max(0.0F, (groupedCrossInner - tileWidthWithTitle) * 0.5F);
          groupPadLeft = std::min(groupPadLeft, maxCrossPad);
          groupPadRight = std::min(groupPadRight, maxCrossPad);
        } else {
          const float maxCrossPad = std::max(0.0F, (groupedCrossInner - tileSize) * 0.5F);
          groupPadTop = std::min(groupPadTop, maxCrossPad);
          groupPadBottom = std::min(groupPadBottom, maxCrossPad);
        }
      }

      auto group = ui::flex(
          m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
          {
              .align = FlexAlign::Center,
              .justify = FlexJustify::Center,
              .gap = groupGap,
              .fill = m_workspaceGroupCapsule ? surfaceFill : clearColorSpec(),
              .radius = m_workspaceGroupCapsule ? resolvedBarCapsuleRadius(crossSize, crossSize) : 0.0F,
              .border = m_workspaceGroupCapsule ? borderColor : clearColorSpec(),
              .borderWidth = m_workspaceGroupCapsule ? Style::borderWidth * m_contentScale : 0.0F,
          }
      );
      group->setPadding(groupPadTop, groupPadRight, groupPadBottom, groupPadLeft);

      if (inlineBadge && m_showWorkspaceLabel) {
        const float inlineBadgeFontSize = std::round(Style::fontSizeCaption * 0.85F * fontScale());
        const float inlineBadgeHeight = std::round(std::max(10.0F, iconSize - (Style::spaceXs * m_contentScale)));
        WorkspaceDiscSize disc = measureWorkspaceDiscSize(
            renderer, ws.label, inlineBadgeFontSize, inlineBadgeHeight, m_contentScale, labelFont
        );
        disc.height = inlineBadgeHeight;
        disc.width = std::round(std::max(inlineBadgeHeight, disc.width));
        if (m_vertical) {
          disc = clampWorkspaceDiscToCrossLimit(disc, externalBadgeCrossLimit);
        }
        group->addChild(createWorkspaceBadge(ws, disc, true));
      }

      if (emptyWorkspace) {
        if (!inlineBadge || !m_showWorkspaceLabel) {
          auto switcher = ui::inputArea({});
          switcher->setFrameSize(tileSize, tileSize);
          switcher->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
          auto wsCopy = ws.workspace;
          wl_output* const wsHost = workspaceHostOutput(ws);
          switcher->setOnClick([this, wsCopy, wsHost](const InputArea::PointerData& data) {
            if (data.button == BTN_LEFT) {
              m_platform.activateWorkspace(wsHost, wsCopy);
            }
          });
          group->addChild(std::move(switcher));
        } else {
          // Inline badge is clickable; reserve tile cross extent so empty groups match occupied ones.
          if (m_vertical) {
            group->setMinWidth(groupPadLeft + tileSize + groupPadRight);
          } else {
            group->setMinHeight(groupPadTop + tileSize + groupPadBottom);
          }
        }
      } else if (m_workspaceGroupContent == WorkspaceGroupContent::Icons) {
        for (const auto* task : renderedTasks) {
          const auto cycleIt = cycleCandidatesByHandle.find(task->handleKey);
          const auto cycleKeyIt = cycleKeyByHandle.find(task->handleKey);
          const std::size_t badgeCount =
              badgeCountByHandle.contains(task->handleKey) ? badgeCountByHandle[task->handleKey] : 1;
          group->addChild(createTaskTile(
              taskRefFor(*task), cycleIt != cycleCandidatesByHandle.end() ? cycleIt->second : std::vector<TaskRef>{},
              cycleKeyIt != cycleKeyByHandle.end() ? cycleKeyIt->second : std::string{}, badgeCount
          ));
        }
      } else {
        group->addChild(createWorkspaceWindowSummary(ws, tasks));
      }

      if (externalBadge) {
        // The group already has its content laid out; measure its real box (which
        // includes groupPad padding and the capsule border) so the badge is
        // centered against the actual group extent, not the tileSize approximation.
        const auto groupSize = group->measure(renderer, {});
        const WorkspaceDiscSize disc = *externalBadgeDisc;
        const auto badgePos = externalBadgePosition(
            m_workspaceLabelPlacement, m_vertical, groupSize.width, groupSize.height, disc.width, disc.height,
            groupOutlineInset
        );
        auto badge = createWorkspaceBadge(ws, disc, !emptyWorkspace);
        badge->setParticipatesInLayout(false);
        badge->setPosition(badgePos.left, badgePos.top);
        badge->layout(renderer);
        group->addChild(std::move(badge));
      }

      m_taskStrip->addChild(std::move(group));
    }
    std::erase_if(m_groupedAppCycleCursor, [&](const auto& item) { return !cycleKeysThisFrame.contains(item.first); });
    return;
  }
  const float ends = isDock() ? std::round(kDockEnds * m_contentScale) : 0.0F;
  m_taskStrip->setPadding(0.0F, ends, 0.0F, ends);
  m_taskStrip->setGap(tileGap);
  const bool fitInputsChanged = m_tilePitchMain != tilePitch || m_tileGap != tileGap;
  m_tilePitchMain = tilePitch;
  m_tileGap = tileGap;
  if (fitInputsChanged && m_configOptions.combineApps == TaskbarCombine::WhenFull) {
    requestUpdate();
  }
  std::unordered_set<std::string> pinnedCycleKeysThisFrame;
  std::vector<bool> shown(m_tasks.size(), false);
  for (const std::size_t i : fit.visible) {
    shown[i] = true;
    const auto& task = m_tasks[i];
    if (task.pinned && task.running && task.instanceCount > 1) {
      pinnedCycleKeysThisFrame.insert(!task.desktopEntryId.empty() ? task.desktopEntryId : task.idLower);
    }
    const std::size_t badgeCount = std::max<std::size_t>(1, task.instanceCount);
    m_taskStrip->addChild(createTaskTile(TaskRef{.index = i, .generation = m_taskVersion}, {}, {}, badgeCount));
  }
  if (fit.overflow) {
    std::vector<TaskRef> hidden;
    for (std::size_t i = 0; i < m_tasks.size(); ++i) {
      if (!shown[i]) {
        hidden.push_back(TaskRef{.index = i, .generation = m_taskVersion});
      }
    }
    const std::size_t hiddenCount = hidden.size();
    auto overflow = ui::inputArea({});
    overflow->setFrameSize(tileSize, tileSize);
    overflow->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT}));
    InputArea* overflowPtr = overflow.get();
    if (isDock()) {
      m_more.area = overflowPtr;
      for (const TaskRef& ref : hidden) {
        m_more.hidden.push_back(ref.index);
      }
      const float dot = std::round(kDockMoreDot * m_contentScale);
      overflow->addChild(ui::box({
          .out = &m_more.dot, .fill = colorSpecFromRole(ColorRole::Danger), .radius = dot * 0.5F, .width = dot, .height = dot,
          .visible = false,
          .configure = [this, tileSize, dot](Box& box) {
            const float inset = std::round(3.0F * m_contentScale);
            box.setPosition(tileSize - dot - inset, inset);
            box.setHitTestVisible(false);
            box.setZIndex(1);
          },
      }));
    }
    overflow->setOnClick([this, overflowPtr, hidden = std::move(hidden)](const InputArea::PointerData& data) {
      if (data.button == BTN_LEFT && isDock()) {
        openHiddenApps(*overflowPtr);
      } else if (data.button == BTN_LEFT) {
        openOverflowMenu(*overflowPtr, hidden);
      }
    });
    auto content = ui::flex(
        FlexDirection::Horizontal,
        {.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = tileSize, .height = tileSize}
    );
    if (isDock()) {
      auto count = ui::label({
          .text = "+" + std::to_string(hiddenCount),
          .fontSize = Style::fontSizeCaption * fontScale(),
          .fontWeight = FontWeight::SemiBold,
          .fontFamily = fontFamily,
          .color = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)),
      });
      count->measure(renderer);
      content->addChild(std::move(count));
    } else {
      auto glyph = ui::glyph({
          .glyph = "dots",
          .glyphSize = std::round(iconSize * 20.0F / 24.0F),
          .color = colorSpecFromRole(ColorRole::Label2),
      });
      glyph->measure(renderer);
      content->addChild(std::move(glyph));
    }
    overflow->addChild(std::move(content));
    if (isDock()) {
      // Its number says it, and a tooltip would lie over the card it opens.
      overflow->accessibleState().name = i18n::tr("bar.widgets.dock.more", "count", std::to_string(hiddenCount));
    } else {
      overflow->setTooltipProvider([hiddenCount] -> TooltipContent {
        return TooltipContent{i18n::tr("bar.widgets.taskbar.overflow", "count", std::to_string(hiddenCount))};
      });
    }
    attachHover(*overflow, tileSize, tileSize);
    m_taskStrip->addChild(std::move(overflow));
  }
  if (fit.menuSlot) {
    m_menuTile = m_taskStrip->children().at(*fit.menuSlot).get();
    m_menuTileWidth = m_menuTile->width();
    if (*fit.menuSlot < m_taskTiles.size()) {
      m_menuCell = m_taskTiles[*fit.menuSlot].activeCell;
    }
  }
  std::erase_if(m_groupedAppCycleCursor, [&](const auto& item) {
    return !pinnedCycleKeysThisFrame.contains(item.first);
  });
}

void TaskbarWidget::updateModels(bool combineWhenFull) {
  const bool combine = m_configOptions.combineApps == TaskbarCombine::Always
      || (m_configOptions.combineApps == TaskbarCombine::WhenFull && combineWhenFull);

  syncWorkspaceGroupingCapability();

  const auto desktopVersion = desktopEntriesVersion();
  if (desktopVersion != m_desktopEntriesVersion) {
    buildDesktopIconIndex();
  }

  if (isDock()) {
    if (auto front = m_platform.focusedCompositorWindowId(); front.has_value() && !front->empty()) {
      constexpr std::size_t kRemembered = 32;
      auto& recent = m_appMenus.recentWindows;
      std::erase(recent, *front);
      recent.insert(recent.begin(), std::move(*front));
      recent.resize(std::min(recent.size(), kRemembered));
    }
  }

  // The dock keeps its lens while a panel or the launcher has the keyboard, as the app's name does.
  const auto front = isDock() ? m_front.update(m_platform)
                              : FrontWindow::Front{m_platform.activeToplevel(), m_platform.focusedCompositorWindowId()};
  const auto* activeHandle = front.toplevel.has_value() ? front.toplevel->handle : nullptr;
  const auto& focusedCompositorWindowId = front.windowId;

  wl_output* const topFilter = toplevelOutputFilter();
  const auto assignmentMode = m_platform.taskbarAssignmentMode();
  std::vector<WorkspaceModel> nextWorkspaces;
  std::unordered_map<std::string, std::vector<std::string>> runningByWorkspace;
  std::vector<WorkspaceWindowAssignment> workspaceAssignments;

  {
    // Always load compositor workspace layout so flat-strip tile order can track window moves.
    nextWorkspaces.reserve(32);
    std::unordered_map<wl_output*, int> monitorOrdinal;
    int nextOrdinal = 1;
    for (const auto& wo : m_platform.outputs()) {
      if (wo.output == nullptr) {
        continue;
      }
      if (!m_showAllOutputs && wo.output != m_output) {
        continue;
      }
      monitorOrdinal.emplace(wo.output, nextOrdinal++);
    }

    for (const auto& wo : m_platform.outputs()) {
      if (wo.output == nullptr) {
        continue;
      }
      if (!m_showAllOutputs && wo.output != m_output) {
        continue;
      }
      const auto workspaces = m_platform.workspaces(wo.output);
      const auto displayKeys = m_platform.workspaceDisplayKeys(wo.output);
      const std::string keyPrefix = workspaceKeyPrefixForOutput(wo.output);
      nextWorkspaces.reserve(nextWorkspaces.size() + workspaces.size());
      for (std::size_t i = 0; i < workspaces.size(); ++i) {
        WorkspaceModel item{};
        item.workspace = workspaces[i];
        item.hostOutput = wo.output;
        const std::string fallbackLabel = workspaceLabel(item.workspace, i);
        const std::string label =
            i < displayKeys.size() && !displayKeys[i].empty() ? displayKeys[i] : fallbackLabel;
        const std::string& baseKey = label;
        item.key = keyPrefix + baseKey;
        if (useMultiOutputWorkspaceKeys()) {
          const auto ordIt = monitorOrdinal.find(wo.output);
          if (ordIt != monitorOrdinal.end()) {
            item.label = label + "\u00B7" + std::to_string(ordIt->second);
          } else {
            item.label = label;
          }
        } else {
          item.label = label;
        }
        nextWorkspaces.push_back(std::move(item));
      }
    }

    if (m_showAllOutputs) {
      for (const auto& wo : m_platform.outputs()) {
        if (wo.output == nullptr) {
          continue;
        }
        const std::string prefix = workspaceKeyPrefixForOutput(wo.output);
        const auto perApps = m_platform.appIdsByWorkspace(wo.output);
        for (const auto& [wsKey, apps] : perApps) {
          auto& bucket = runningByWorkspace[prefix + wsKey];
          bucket.insert(bucket.end(), apps.begin(), apps.end());
        }
        auto perAssign = m_platform.workspaceWindowAssignments(wo.output);
        for (auto& row : perAssign) {
          row.workspaceKey = prefix + row.workspaceKey;
          workspaceAssignments.push_back(std::move(row));
        }
      }
    } else {
      runningByWorkspace = m_platform.appIdsByWorkspace(m_output);
      workspaceAssignments = m_platform.workspaceWindowAssignments(m_output);
    }

    std::unordered_map<std::string, std::size_t> workspaceKeyToOrder;
    for (std::size_t i = 0; i < nextWorkspaces.size(); ++i) {
      workspaceKeyToOrder[nextWorkspaces[i].key] = i;
    }

    std::ranges::stable_sort(workspaceAssignments, [&](const auto& a, const auto& b) {
      if (a.workspaceKey != b.workspaceKey) {
        const auto itA = workspaceKeyToOrder.find(a.workspaceKey);
        const auto itB = workspaceKeyToOrder.find(b.workspaceKey);
        if (itA != workspaceKeyToOrder.end() && itB != workspaceKeyToOrder.end()) {
          return itA->second < itB->second;
        }
        return a.workspaceKey < b.workspaceKey;
      }
      if (a.x != b.x) {
        return a.x < b.x;
      }
      if (a.y != b.y) {
        return a.y < b.y;
      }
      return a.windowId < b.windowId;
    });
  }

  std::vector<std::string> running = m_platform.runningAppIds(topFilter);
  const auto resolvedRunning = app_identity::resolveRunningApps(running, windowDesktopEntries());

  std::vector<TaskModel> nextTasks;
  std::unordered_set<std::uintptr_t> processedHandles;
  for (const auto& run : resolvedRunning) {
    const std::string idLower = run.runningLower;
    const std::string startupLower =
        !run.entry.startupWmClass.empty() ? toLower(run.entry.startupWmClass) : run.runningLower;
    const std::string nameLower = !run.entry.nameLower.empty() ? run.entry.nameLower : run.runningLower;

    const auto windows = m_platform.enrichedWindowsForApp(idLower, startupLower, topFilter);
    for (const auto& window : windows) {
      const auto handleKey = taskHandleKey(window);
      if (handleKey == 0 || !processedHandles.insert(handleKey).second) {
        continue;
      }
      TaskModel task{};
      task.handleKey = handleKey;
      task.order = window.order;
      task.appId = !window.appId.empty() ? window.appId : run.runningAppId;
      task.idLower = idLower;
      task.startupWmClassLower = startupLower;
      task.nameLower = nameLower;
      task.appIdLower = toLower(task.appId);
      task.title = window.title;
      task.displayName = run.entry.name;
      task.active = (window.exactIdentity && focusedCompositorWindowId == window.identifier)
          || (activeHandle != nullptr && activeHandle == window.handle);
      task.firstHandle = window.handle;
      if (window.exactIdentity && !window.identifier.empty()) {
        task.workspaceWindowId = window.identifier;
        task.exactWindowId = window.identifier;
      } else if (!window.exactIdentity && !window.identifier.empty()) {
        task.workspaceWindowId = window.identifier;
      }
      task.icon = resolveIcon(run.runningAppId, run.entry.icon);
      task.workspaceKey = {};
      nextTasks.push_back(std::move(task));
    }
  }

  // Windows with no app id still get a task keyed by toplevel handle / window id.
  for (const auto& window : m_platform.enrichedWindowsWithoutAppId(topFilter)) {
    // Skip anonymous XWayland menu popups (no app id and no title to show).
    if (window.title.empty()) {
      continue;
    }
    const auto handleKey = taskHandleKey(window);
    if (handleKey == 0 || !processedHandles.insert(handleKey).second) {
      continue;
    }

    TaskModel task{};
    task.handleKey = handleKey;
    task.order = window.order;
    task.title = window.title;
    task.active = activeHandle != nullptr && activeHandle == window.handle;
    task.firstHandle = window.handle;
    if (window.exactIdentity && !window.identifier.empty()) {
      task.workspaceWindowId = window.identifier;
      task.exactWindowId = window.identifier;
    }
    task.icon = resolveIcon({}, {});
    nextTasks.push_back(std::move(task));
  }

  sortTasks(nextTasks, false);

  if (!workspaceAssignments.empty()) {
    if (assignmentMode == TaskbarAssignmentMode::WorkspaceOccurrenceTitle) {
      std::vector<TaskbarWindowCandidate> candidates;
      candidates.reserve(nextTasks.size());
      for (const auto& task : nextTasks) {
        TaskbarWindowCandidate candidate{};
        candidate.handleKey = task.handleKey;
        candidate.title = task.title;
        auto append = [&](const std::string& value) {
          if (value.empty()) {
            return;
          }
          if (!std::ranges::contains(candidate.appIds, value)) {
            candidate.appIds.push_back(value);
          }
        };
        append(task.appIdLower);
        append(task.idLower);
        append(task.startupWmClassLower);
        append(task.nameLower);
        candidates.push_back(std::move(candidate));
      }

      std::unordered_map<std::uintptr_t, WorkspaceWindow> assignedByHandle;
      if (m_showAllOutputs) {
        for (const auto& wo : m_platform.outputs()) {
          if (wo.output == nullptr) {
            continue;
          }
          const auto part = m_platform.assignTaskbarWindows(candidates, wo.output);
          const std::string prefix = workspaceKeyPrefixForOutput(wo.output);
          for (const auto& [handleKey, assigned] : part) {
            WorkspaceWindow copy = assigned;
            if (!prefix.empty()) {
              copy.workspaceKey = prefix + copy.workspaceKey;
            }
            assignedByHandle[handleKey] = std::move(copy);
          }
        }
      } else {
        assignedByHandle = m_platform.assignTaskbarWindows(candidates, m_output);
      }
      std::vector<bool> representedAssignments(workspaceAssignments.size(), false);

      for (auto& task : nextTasks) {
        const auto assignedIt = assignedByHandle.find(task.handleKey);
        if (assignedIt == assignedByHandle.end()) {
          continue;
        }

        const auto& assigned = assignedIt->second;
        task.workspaceKey = assigned.workspaceKey;
        task.workspaceWindowId = assigned.windowId;

        for (std::size_t assignmentIndex = 0; assignmentIndex < workspaceAssignments.size(); ++assignmentIndex) {
          if (representedAssignments[assignmentIndex]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[assignmentIndex];
          if (assignment.workspaceKey != assigned.workspaceKey) {
            continue;
          }
          if (!assigned.windowId.empty() && assignment.windowId != assigned.windowId) {
            continue;
          }
          if (toLower(assignment.appId) != task.appIdLower
              && toLower(assignment.appId) != task.idLower
              && toLower(assignment.appId) != task.startupWmClassLower
              && toLower(assignment.appId) != task.nameLower
              && (!assignment.appId.empty()
                  || !isOrphanAppIdentity(
                      task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
                  ))) {
            continue;
          }

          if (!assigned.title.empty() && !assignment.title.empty() && assignment.title != assigned.title) {
            continue;
          }
          if (assignment.appId.empty()
              && !assignment.title.empty()
              && !task.title.empty()
              && assignment.title != task.title) {
            continue;
          }
          task.workspaceOrder = assignmentIndex;
          representedAssignments[assignmentIndex] = true;
          break;
        }
      }

      auto syntheticTaskKey = [](const WorkspaceWindowAssignment& assignment, std::size_t index) {
        return syntheticAssignmentHandleKey(assignment, index);
      };

      if (m_groupByWorkspace) {
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (representedAssignments[i]) {
            continue;
          }

          const auto& assignment = workspaceAssignments[i];
          if (assignment.workspaceKey.empty()) {
            continue;
          }
          if (assignment.appId.empty() && assignment.windowId.empty()) {
            continue;
          }

          TaskModel task{};
          task.handleKey = syntheticTaskKey(assignment, i);
          task.order = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + i;
          task.appId = assignment.appId;
          task.idLower = toLower(task.appId);
          task.startupWmClassLower = task.idLower;
          task.nameLower = task.idLower;
          task.appIdLower = task.idLower;
          task.title = assignment.title;
          task.icon = resolveIcon(task.appId, {});
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceWindowId = assignment.windowId;
          task.workspaceOrder = i;
          nextTasks.push_back(std::move(task));
        }
      }
    } else {
      std::unordered_map<std::uintptr_t, std::string> previousWorkspaceByHandle;
      std::unordered_map<std::uintptr_t, std::string> previousWorkspaceWindowByHandle;
      previousWorkspaceByHandle.reserve(m_tasks.size());
      previousWorkspaceWindowByHandle.reserve(m_tasks.size());
      for (const auto& task : m_tasks) {
        if (!task.workspaceKey.empty()) {
          previousWorkspaceByHandle[task.handleKey] = task.workspaceKey;
        }
        if (!task.workspaceWindowId.empty()) {
          previousWorkspaceWindowByHandle[task.handleKey] = task.workspaceWindowId;
        }
      }
      for (auto& task : nextTasks) {
        if (task.workspaceWindowId.empty()) {
          const auto previousWindow = previousWorkspaceWindowByHandle.find(task.handleKey);
          if (previousWindow != previousWorkspaceWindowByHandle.end()) {
            task.workspaceWindowId = previousWindow->second;
          }
        }
      }
      std::unordered_map<std::string, const WorkspaceModel*> workspaceByAnyKey;
      workspaceByAnyKey.reserve(std::max<std::size_t>(m_workspaces.size(), nextWorkspaces.size()) * 3);
      for (const auto& ws : nextWorkspaces) {
        workspaceByAnyKey.emplace(ws.key, &ws);
        if (!ws.workspace.id.empty()) {
          workspaceByAnyKey.emplace(ws.workspace.id, &ws);
        }
        if (!ws.workspace.name.empty()) {
          workspaceByAnyKey.emplace(ws.workspace.name, &ws);
        }
      }
      auto isTransientWorkspace = [&](const std::string& workspaceKey) {
        const auto it = workspaceByAnyKey.find(workspaceKey);
        if (it == workspaceByAnyKey.end() || it->second == nullptr) {
          return false;
        }
        const auto& workspace = it->second->workspace;
        return !workspace.active && !workspace.occupied;
      };

      std::vector<bool> used(workspaceAssignments.size(), false);
      auto windowIdsMatch = [](std::string_view lhs, std::string_view rhs) { return !lhs.empty() && lhs == rhs; };
      auto assignmentIndexForWindowId = [&](std::string_view windowId) -> std::optional<std::size_t> {
        if (windowId.empty()) {
          return std::nullopt;
        }
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (windowIdsMatch(workspaceAssignments[i].windowId, windowId)) {
            return i;
          }
        }
        return std::nullopt;
      };
      auto matchesApp = [&](const TaskModel& task, const WorkspaceWindowAssignment& assignment) {
        if (assignment.appId.empty()) {
          return isOrphanAppIdentity(
              task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
          );
        }
        if (isOrphanAppIdentity(task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower)) {
          return false;
        }
        const std::string assignmentAppLower = toLower(assignment.appId);
        return assignmentAppLower == task.appIdLower
            || assignmentAppLower == task.idLower
            || assignmentAppLower == task.startupWmClassLower
            || assignmentAppLower == task.nameLower;
      };

      // Prefer compositor window ids that actually appear in the assignment list.
      // Unrelated identifiers (e.g. ext-toplevel tokens)
      // must not block later title matching or icons disappear from workspace groups.
      for (auto& task : nextTasks) {
        const std::string_view bindingWindowId = workspaceBindingWindowId(task);
        if (bindingWindowId.empty() || !task.workspaceKey.empty()) {
          continue;
        }
        const auto index = assignmentIndexForWindowId(bindingWindowId);
        if (!index.has_value() || used[*index]) {
          continue;
        }
        const auto& assignment = workspaceAssignments[*index];
        task.workspaceKey = assignment.workspaceKey;
        task.workspaceWindowId = assignment.windowId;
        task.workspaceOrder = *index;
        used[*index] = true;
      }

      // Bind focused compositor window id to the active toplevel before title match.
      if (focusedCompositorWindowId.has_value()) {
        if (const auto index = assignmentIndexForWindowId(*focusedCompositorWindowId);
            index.has_value() && !used[*index]) {
          TaskModel* activeTask = nullptr;
          for (auto& task : nextTasks) {
            if (task.active) {
              activeTask = &task;
              break;
            }
          }
          if (activeTask != nullptr && matchesApp(*activeTask, workspaceAssignments[*index])) {
            const auto& assignment = workspaceAssignments[*index];
            activeTask->workspaceKey = assignment.workspaceKey;
            activeTask->workspaceWindowId = assignment.windowId;
            activeTask->workspaceOrder = *index;
            used[*index] = true;
          }
        }
      }

      auto assignMatch = [&](TaskModel& task, bool requireTitle,
                             const std::function<bool(const WorkspaceWindowAssignment&)>& extraPredicate) -> bool {
        if (!task.exactWindowId.empty()) {
          return false;
        }
        if (const auto existing = assignmentIndexForWindowId(task.workspaceWindowId); existing.has_value()) {
          if (!used[*existing] && extraPredicate(workspaceAssignments[*existing])) {
            const auto& assignment = workspaceAssignments[*existing];
            task.workspaceKey = assignment.workspaceKey;
            task.workspaceWindowId = assignment.windowId;
            task.workspaceOrder = *existing;
            used[*existing] = true;
            return true;
          }
          // This id is a real compositor window — do not rebind via title to another one.
          return false;
        }
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          if (!matchesApp(task, assignment)) {
            continue;
          }
          if (requireTitle && assignment.title.empty()) {
            continue;
          }
          if (requireTitle && assignment.title != task.title) {
            continue;
          }
          const auto previous = previousWorkspaceByHandle.find(task.handleKey);
          if (previous != previousWorkspaceByHandle.end()
              && assignment.workspaceKey != previous->second
              && isTransientWorkspace(assignment.workspaceKey)) {
            continue;
          }
          if (!extraPredicate(assignment)) {
            continue;
          }
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceWindowId = assignment.windowId;
          task.workspaceOrder = i;
          used[i] = true;
          return true;
        }
        return false;
      };

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        const auto previous = previousWorkspaceWindowByHandle.find(task.handleKey);
        if (previous == previousWorkspaceWindowByHandle.end()) {
          continue;
        }
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          if (!windowIdsMatch(assignment.windowId, previous->second) || !matchesApp(task, assignment)) {
            continue;
          }
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceWindowId = assignment.windowId;
          task.workspaceOrder = i;
          used[i] = true;
          break;
        }
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        const auto previous = previousWorkspaceByHandle.find(task.handleKey);
        if (previous == previousWorkspaceByHandle.end()) {
          continue;
        }
        (void)assignMatch(task, true, [&](const WorkspaceWindowAssignment& assignment) {
          return assignment.workspaceKey == previous->second;
        });
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        const auto previous = previousWorkspaceByHandle.find(task.handleKey);
        if (previous == previousWorkspaceByHandle.end()) {
          continue;
        }
        (void)assignMatch(task, false, [&](const WorkspaceWindowAssignment& assignment) {
          return assignment.workspaceKey == previous->second;
        });
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty()) {
          continue;
        }
        (void)assignMatch(task, true, [](const WorkspaceWindowAssignment&) { return true; });
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        // Real compositor window id already present in assignments — leave it alone.
        if (assignmentIndexForWindowId(task.workspaceWindowId).has_value()) {
          continue;
        }

        std::optional<std::size_t> matchIndex;
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          if (!matchesApp(task, assignment)) {
            continue;
          }
          const auto previous = previousWorkspaceByHandle.find(task.handleKey);
          if (previous != previousWorkspaceByHandle.end()
              && assignment.workspaceKey != previous->second
              && isTransientWorkspace(assignment.workspaceKey)) {
            continue;
          }
          if (matchIndex.has_value()) {
            matchIndex = std::nullopt;
            break;
          }
          matchIndex = i;
        }

        if (matchIndex.has_value()) {
          task.workspaceKey = workspaceAssignments[*matchIndex].workspaceKey;
          task.workspaceWindowId = workspaceAssignments[*matchIndex].windowId;
          task.workspaceOrder = *matchIndex;
          used[*matchIndex] = true;
        }
      }

      for (auto& task : nextTasks) {
        if (!task.exactWindowId.empty()
            || task.workspaceKey.empty()
            || task.workspaceOrder != std::numeric_limits<std::uint64_t>::max()) {
          continue;
        }

        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          const std::string assignmentAppLower = toLower(assignment.appId);
          if (assignment.appId.empty()) {
            if (!isOrphanAppIdentity(
                    task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
                )) {
              continue;
            }
          } else if (
              assignmentAppLower != task.appIdLower
              && assignmentAppLower != task.idLower
              && assignmentAppLower != task.startupWmClassLower
              && assignmentAppLower != task.nameLower
          ) {
            continue;
          }
          if (assignment.workspaceKey != task.workspaceKey) {
            continue;
          }

          task.workspaceOrder = i;
          task.workspaceWindowId = assignment.windowId;
          used[i] = true;
          break;
        }
      }

      // Active indicator follows the focused compositor window id when bound.
      if (focusedCompositorWindowId.has_value()) {
        TaskModel* focusedTask = nullptr;
        for (auto& task : nextTasks) {
          const std::string_view activationWindowId = !task.exactWindowId.empty()
              ? std::string_view(task.exactWindowId)
              : std::string_view(task.workspaceWindowId);
          if (!activationWindowId.empty() && windowIdsMatch(activationWindowId, *focusedCompositorWindowId)) {
            focusedTask = &task;
            break;
          }
        }
        if (focusedTask != nullptr) {
          for (auto& task : nextTasks) {
            task.active = (&task == focusedTask);
          }
        }
      }

      // Rebuild workspaceOrder from assignment stream order every frame so
      // left/right reorders are reflected even when toplevel `order` is static.
      std::unordered_set<std::string> currentAssignmentWindowIds;
      currentAssignmentWindowIds.reserve(workspaceAssignments.size());
      for (const auto& assignment : workspaceAssignments) {
        if (!assignment.windowId.empty()) {
          currentAssignmentWindowIds.insert(assignment.windowId);
        }
      }
      for (auto& task : nextTasks) {
        task.workspaceOrder = std::numeric_limits<std::uint64_t>::max();
      }
      std::vector<bool> orderClaimed(nextTasks.size(), false);
      std::unordered_set<std::string> claimedWindowIds;
      for (std::size_t taskIndex = 0; taskIndex < nextTasks.size(); ++taskIndex) {
        auto& task = nextTasks[taskIndex];
        const std::string_view bindingWindowId = workspaceBindingWindowId(task);
        if (bindingWindowId.empty()) {
          continue;
        }
        for (std::size_t assignmentIndex = 0; assignmentIndex < workspaceAssignments.size(); ++assignmentIndex) {
          const auto& assignment = workspaceAssignments[assignmentIndex];
          if (assignment.windowId != bindingWindowId || (task.exactWindowId.empty() && !matchesApp(task, assignment))) {
            continue;
          }
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceOrder = assignmentIndex;
          orderClaimed[taskIndex] = true;
          claimedWindowIds.insert(assignment.windowId);
          break;
        }
      }
      for (std::size_t assignmentIndex = 0; assignmentIndex < workspaceAssignments.size(); ++assignmentIndex) {
        const auto& assignment = workspaceAssignments[assignmentIndex];
        if (!assignment.windowId.empty() && claimedWindowIds.contains(assignment.windowId)) {
          continue;
        }
        const std::string assignmentAppLower = toLower(assignment.appId);

        auto appMatches = [&](const TaskModel& task) {
          if (assignment.appId.empty()) {
            return isOrphanAppIdentity(
                task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
            );
          }
          if (isOrphanAppIdentity(
                  task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
              )) {
            return false;
          }
          return assignmentAppLower == task.appIdLower
              || assignmentAppLower == task.idLower
              || assignmentAppLower == task.startupWmClassLower
              || assignmentAppLower == task.nameLower;
        };

        auto tryClaim = [&](bool requireWorkspace, bool requireTitle) -> bool {
          for (std::size_t i = 0; i < nextTasks.size(); ++i) {
            auto& task = nextTasks[i];
            if (orderClaimed[i] || !task.exactWindowId.empty() || !appMatches(task)) {
              continue;
            }
            if (!task.workspaceWindowId.empty() && !currentAssignmentWindowIds.contains(task.workspaceWindowId)) {
              continue;
            }
            if (requireWorkspace && task.workspaceKey != assignment.workspaceKey) {
              continue;
            }
            if (requireTitle && !assignment.title.empty() && assignment.title != task.title) {
              continue;
            }
            if (task.workspaceKey.empty()) {
              task.workspaceKey = assignment.workspaceKey;
            }
            task.workspaceWindowId = assignment.windowId;
            task.workspaceOrder = assignmentIndex;
            orderClaimed[i] = true;
            if (!assignment.windowId.empty()) {
              claimedWindowIds.insert(assignment.windowId);
            }
            return true;
          }
          return false;
        };

        if (tryClaim(true, true)) {
          continue;
        }
        if (tryClaim(true, false)) {
          continue;
        }
        if (tryClaim(false, true)) {
          continue;
        }
        (void)tryClaim(false, false);
      }
    }

    // Compositor-agnostic: workspace windows with no app id become their own tasks.
    {
      std::unordered_set<std::string> representedWindowIds;
      representedWindowIds.reserve(nextTasks.size());
      std::unordered_set<std::uintptr_t> representedHandles;
      representedHandles.reserve(nextTasks.size());
      for (const auto& task : nextTasks) {
        if (!task.workspaceWindowId.empty()) {
          representedWindowIds.insert(task.workspaceWindowId);
        }
        representedHandles.insert(task.handleKey);
      }

      for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
        const auto& assignment = workspaceAssignments[i];
        if (!assignment.appId.empty() || assignment.windowId.empty()) {
          continue;
        }
        // Same empty-title skip as the foreign-toplevel orphan path above.
        if (assignment.title.empty()) {
          continue;
        }
        if (representedWindowIds.contains(assignment.windowId)) {
          continue;
        }

        const std::uintptr_t handleKey = syntheticAssignmentHandleKey(assignment, i);
        if (!representedHandles.insert(handleKey).second) {
          continue;
        }

        TaskModel task{};
        task.handleKey = handleKey;
        task.order = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + i;
        task.title = assignment.title;
        task.icon = resolveIcon({}, {});
        task.workspaceKey = assignment.workspaceKey;
        task.workspaceWindowId = assignment.windowId;
        if (m_platform.hasExactWindowIdentity()) {
          task.exactWindowId = assignment.windowId;
          task.active = focusedCompositorWindowId.has_value() && assignment.windowId == *focusedCompositorWindowId;
        }
        task.workspaceOrder = i;
        nextTasks.push_back(std::move(task));
        representedWindowIds.insert(assignment.windowId);
      }
    }
  }

  if (workspaceAssignments.empty() && !runningByWorkspace.empty()) {
    std::unordered_map<std::uintptr_t, std::string> workspaceByHandle;
    std::unordered_map<std::string, std::size_t> appOccurrence;
    for (const auto& ws : nextWorkspaces) {
      const auto byKey = runningByWorkspace.find(ws.key);
      const auto byName = runningByWorkspace.find(ws.workspace.name);
      const auto byId = runningByWorkspace.find(ws.workspace.id);
      const auto* list = byKey != runningByWorkspace.end()
          ? &byKey->second
          : (byName != runningByWorkspace.end() ? &byName->second
                                                : (byId != runningByWorkspace.end() ? &byId->second : nullptr));
      if (list == nullptr) {
        continue;
      }
      for (const auto& appId : *list) {
        const std::string appLower = toLower(appId);
        const std::string startupWmClassLower = toLower(appId);
        const auto windows = m_platform.enrichedWindowsForApp(appLower, startupWmClassLower, topFilter);
        if (windows.empty()) {
          continue;
        }
        const std::size_t index = appOccurrence[appLower]++;
        if (index < windows.size()) {
          workspaceByHandle[reinterpret_cast<std::uintptr_t>(windows[index].handle)] = ws.key;
        }
      }
    }
    for (auto& task : nextTasks) {
      if (const auto it = workspaceByHandle.find(task.handleKey);
          task.workspaceKey.empty() && it != workspaceByHandle.end()) {
        task.workspaceKey = it->second;
      }
    }
  }

  std::unordered_map<std::uintptr_t, std::string> previousWorkspaceByHandle;
  previousWorkspaceByHandle.reserve(m_tasks.size());
  for (const auto& task : m_tasks) {
    if (!task.workspaceKey.empty()) {
      previousWorkspaceByHandle[task.handleKey] = task.workspaceKey;
    }
  }
  const bool hasStableWorkspaceWindowAssignments =
      std::ranges::any_of(workspaceAssignments, [](const WorkspaceWindowAssignment& assignment) {
        return !assignment.windowId.empty();
      });
  if (assignmentMode != TaskbarAssignmentMode::WorkspaceOccurrenceTitle && !hasStableWorkspaceWindowAssignments) {
    std::unordered_set<std::uintptr_t> seenHandles;
    seenHandles.reserve(nextTasks.size());
    for (auto& task : nextTasks) {
      seenHandles.insert(task.handleKey);
      const auto previous = previousWorkspaceByHandle.find(task.handleKey);
      if (previous == previousWorkspaceByHandle.end() || previous->second.empty() || task.workspaceKey.empty()) {
        m_pendingWorkspaceTransitions.erase(task.handleKey);
        continue;
      }
      if (task.workspaceKey == previous->second) {
        m_pendingWorkspaceTransitions.erase(task.handleKey);
        continue;
      }

      auto& pending = m_pendingWorkspaceTransitions[task.handleKey];
      if (pending.targetWorkspaceKey != task.workspaceKey) {
        pending.targetWorkspaceKey = task.workspaceKey;
        pending.votes = 1;
      } else if (pending.votes < 255) {
        ++pending.votes;
      }

      if (pending.votes < 2) {
        task.workspaceKey = previous->second;
      } else {
        m_pendingWorkspaceTransitions.erase(task.handleKey);
      }
    }

    for (auto it = m_pendingWorkspaceTransitions.begin(); it != m_pendingWorkspaceTransitions.end();) {
      if (!seenHandles.contains(it->first)) {
        it = m_pendingWorkspaceTransitions.erase(it);
      } else {
        ++it;
      }
    }
  } else {
    m_pendingWorkspaceTransitions.clear();
    for (auto& task : nextTasks) {
      if (!task.workspaceKey.empty()) {
        continue;
      }
      const auto previous = previousWorkspaceByHandle.find(task.handleKey);
      if (previous != previousWorkspaceByHandle.end() && !previous->second.empty()) {
        task.workspaceKey = previous->second;
      }
    }
  }

  if (!m_configOptions.hiddenWorkspaces.empty() && !nextWorkspaces.empty()) {
    const auto& hiddenNames = m_configOptions.hiddenWorkspaces;
    // Hidden workspaces still show while active, so switching to one keeps its windows visible.
    const auto isHidden = [&hiddenNames](const WorkspaceModel& wsm) {
      return !wsm.workspace.active
          && !wsm.workspace.name.empty()
          && std::ranges::find(hiddenNames, wsm.workspace.name) != hiddenNames.end();
    };
    std::erase_if(nextTasks, [&](const TaskModel& t) {
      return std::ranges::any_of(nextWorkspaces, [&](const WorkspaceModel& wsm) {
        return isHidden(wsm) && taskInWorkspaceGroup(t, wsm);
      });
    });
    std::erase_if(nextWorkspaces, isHidden);
  }

  if (m_onlyActiveWorkspace && !nextWorkspaces.empty()) {
    filterActiveWorkspaceTasks(nextTasks, nextWorkspaces);
    if (m_groupByWorkspace && std::ranges::any_of(nextWorkspaces, [](const WorkspaceModel& wsm) {
          return wsm.workspace.active;
        })) {
      std::erase_if(nextWorkspaces, [](const WorkspaceModel& wsm) { return !wsm.workspace.active; });
    }
  }

  if (m_groupByWorkspace && m_hideEmptyWorkspaces && !nextWorkspaces.empty()) {
    m_allWorkspaces = nextWorkspaces;
    const auto workspaceHasTask = [](const WorkspaceModel& wsm, const std::vector<TaskModel>& tasks) {
      return std::ranges::any_of(tasks, [&](const auto& t) { return taskInWorkspaceGroup(t, wsm); });
    };
    std::erase_if(nextWorkspaces, [&](const WorkspaceModel& wsm) {
      return !wsm.workspace.active && !workspaceHasTask(wsm, nextTasks);
    });
  } else {
    m_allWorkspaces.clear();
  }

  for (auto& task : nextTasks) {
    task.minimizeState = m_platform.windowMinimizeState(toplevelInfoForTask(task));
    task.minimizedCount = task.minimizeState.has_value() && task.minimizeState->minimized ? 1U : 0U;
    if (task.minimizedCount > 0) {
      task.active = false;
    }
  }

  auto visible = scopeWindowActions() ? visibleTaskWindows(nextTasks) : VisibleTaskWindows{};
  if (m_visibleTaskWindows != visible) {
    if (m_preview != nullptr) {
      m_preview->dropClosedWindows();
    }
    // A popup opened before a workspace change must not keep offering old targets; other windows changing leave it open.
    if (m_preview != nullptr && m_preview->isOpen()
        && std::ranges::any_of(m_preview->windows(), [&](const ToplevelInfo& window) {
             return windowScopeChanged(taskHandleKey(window), visible);
           })) {
      m_preview->closeNow();
    }
    if (m_contextMenuPopup != nullptr && m_contextMenuPopup->isOpen()
        && (std::ranges::any_of(m_contextMenuHandles, [&](zwlr_foreign_toplevel_handle_v1* handle) {
              return windowScopeChanged(reinterpret_cast<std::uintptr_t>(handle), visible);
            })
            || std::ranges::any_of(m_contextMenuInfoWindows, [&](const ToplevelInfo& window) {
                 return windowScopeChanged(taskHandleKey(window), visible);
               }))) {
      m_contextMenuPopup->close();
    }
    m_visibleTaskWindows = std::move(visible);
  }

  if (isDock()) {
    markWorkspacesShown(nextTasks, nextWorkspaces);
  }
  if (!m_groupByWorkspace) {
    nextWorkspaces.clear();
    m_allWorkspaces.clear();
    if (combine) {
      combineAppTasks(nextTasks);
    }
    sortTasks(nextTasks, !isDock());
    if (isDock()) {
      keepDockOrder(nextTasks);
    }
    applyPinnedMerge(nextTasks);
    dropUnpinnedTasks(nextTasks, m_configOptions.showRunning);
    if (isDock() && m_notifications != nullptr) {
      for (TaskModel& task : nextTasks) {
        task.unread = shell::dock::unreadCount(
            *m_notifications, task.desktopEntryId.empty() ? task.idLower : toLower(task.desktopEntryId),
            task.startupWmClassLower
        );
      }
    }
    if (m_configOptions.combineApps == TaskbarCombine::WhenFull && !combineWhenFull && !m_vertical
        && fitTaskbarTiles(nextTasks.size(), m_stripRoom, m_tilePitchMain, m_tileGap, std::nullopt).overflow) {
      updateModels(true);
      return;
    }
  }

  const ModelComparison comparison = isDock()
      ? compareDockModels(m_tasks, nextTasks)
      : compareModels(m_groupByWorkspace, m_tasks, m_workspaces, nextTasks, nextWorkspaces);
  const bool withArrow = m_appMenu && m_appMenu->root() && m_appMenu->root()->visible();
  const bool movesActive = !isDock() && (m_stripFolded || withArrow);
  if (isDock() && withArrow && comparison.activesChanged && root() != nullptr) {
    root()->markLayoutDirty(); // the menu hangs from the app in use
  }
  if (comparison.layoutEqual && !(movesActive && comparison.activesChanged)) {
    m_tasks = std::move(nextTasks);
    m_workspaces = std::move(nextWorkspaces);
    if (comparison.titlesChanged || comparison.activesChanged || comparison.minimizeStatesChanged) {
      bool textChanged = false;
      for (const TaskTile& tile : m_taskTiles) {
        if (tile.taskIndex >= m_tasks.size()) {
          continue;
        }
        const TaskModel& task = m_tasks[tile.taskIndex];
        if (comparison.titlesChanged) {
          if (tile.titleLabel != nullptr && tile.titleLabel->setText(displayTitle(task))) {
            textChanged = true;
          }
        }
        if ((comparison.titlesChanged || comparison.minimizeStatesChanged) && tile.area != nullptr) {
          tile.area->requestTooltipRefresh();
        }
        if (comparison.activesChanged) {
          if (tile.area != nullptr) {
            float opacity = task.active ? m_activeOpacity : m_inactiveOpacity;
            if (task.pinned && !task.running) {
              opacity *= m_pinnedOpacity;
            }
            tile.area->setOpacity(opacity);
          }
          if (isDock()) {
            continue; // syncDockTiles
          }
          if (tile.activeIndicator != nullptr && m_configOptions.runningBar) {
            styleRunningBar(*tile.activeIndicator, tile.activeCell, task.active, tile.activeIndicator->parent() != nullptr ? tile.activeIndicator->parent()->width() : 0.0F);
          } else if (tile.activeIndicator != nullptr) {
            tile.activeIndicator->setVisible(task.active);
          }
        }
      }
      if (textChanged && root() != nullptr) {
        root()->markLayoutDirty();
      }
      if (comparison.activesChanged) {
        requestRedraw();
      }
    }
    return;
  }
  ++m_taskVersion;
  m_tasks = std::move(nextTasks);
  m_workspaces = std::move(nextWorkspaces);
  m_rebuildPending = true;
  if (root() != nullptr) {
    root()->markLayoutDirty();
  }
}

// The bar passes on events of other surfaces too, for its widgets' popups.
bool TaskbarWidget::onOwnSurface(const PointerEvent& event) const {
  const Node* top = root();
  while (top->parent() != nullptr) {
    top = top->parent();
  }
  return event.surface != nullptr && event.surface->sceneRoot() == top;
}

// The pill looks at the pointer itself and not through its icons: those move aside for it, and one that is built anew
// under it is never told that it leaves. From an icon that is grown out of the pill to the screen's edge the pointer is
// still on the pill, as on the dock.
void TaskbarWidget::trackDockPointer(const PointerEvent& event) {
  if (!isDock() || root() == nullptr || !root()->visible()) {
    return;
  }
  const bool moves = event.type == PointerEvent::Type::Enter || event.type == PointerEvent::Type::Motion;
  if (!moves && event.type != PointerEvent::Type::Leave) {
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  // Also outside the pill, where mapFromScene answers false.
  (void)Node::mapFromScene(root(), static_cast<float>(event.sx), static_cast<float>(event.sy), x, y);
  const bool over = moves && onOwnSurface(event) && x >= 0.0F && x < root()->width()
      && y >= (m_motion.pointed() ? -dockIconOverhang() : 0.0F) && (m_motion.pointed() || y < root()->height());
  if (over && !m_drag.active) {
    m_motion.pointAt(x);
  } else {
    m_motion.pointerLeft();
  }
}

bool TaskbarWidget::onPointerEvent(const PointerEvent& event) {
  trackDockPointer(event);
  if (m_appMenu && event.type == PointerEvent::Type::Button && event.pressed) {
    m_previewOpenTimer.stop();
  }
  if (m_appMenu && m_appMenu->onPointerEvent(event)) {
    return true;
  }
  if (m_preview != nullptr && m_preview->isOpen()) {
    if (m_preview->onPointerEvent(event)) {
      m_previewCloseTimer.stop();
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_previewOpenTimer.stop();
      m_preview->close();
    }
  }
  if (m_morePopup != nullptr && m_morePopup->isOpen()) {
    if (m_morePopup->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_morePopup->close();
      return true;
    }
  }
  if (m_contextMenuPopup == nullptr || !m_contextMenuPopup->isOpen()) {
    return false;
  }
  const bool consumed = m_contextMenuPopup->onPointerEvent(event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    m_contextMenuPopup->close();
    return true;
  }
  return consumed;
}

std::optional<ToplevelInfo> TaskbarWidget::menuWindowForTask(const TaskModel& task) const {
  const auto windows = windowsForTask(task);
  if (windows.empty()) {
    return std::nullopt;
  }
  const auto idOf = [this](const ToplevelInfo& window) {
    return m_platform.compositorWindowIdForToplevelInfo(window).value_or("");
  };
  for (const std::string& recent : m_appMenus.recentWindows) {
    if (const auto it = std::ranges::find(windows, recent, idOf); it != windows.end()) {
      return *it;
    }
  }
  return windows.front();
}

void TaskbarWidget::readAppMenus(const TaskModel& task, bool waiting) {
  if (!isDock() || m_appMenu == nullptr
      || (!waiting && m_contextMenuPopup != nullptr && m_contextMenuPopup->isOpen())) {
    return;
  }
  const auto window = task.running ? menuWindowForTask(task) : std::nullopt;
  const auto id = window.has_value() ? m_platform.compositorWindowIdForToplevelInfo(*window) : std::nullopt;
  (void)m_appMenu->readMenus(
      id.value_or(""), m_appMenus.key, m_appMenus.rows, waiting,
      [this, alive = std::weak_ptr<void>(m_aliveGuard)] {
        if (!alive.expired()) {
          addLateAppMenus();
        }
      }
  );
}

void TaskbarWidget::addLateAppMenus() {
  if (m_appMenus.waiting.empty() || m_appMenus.rows == nullptr || !m_appMenus.rows->loaded()) {
    return;
  }
  auto entries = std::exchange(m_appMenus.waiting, {});
  if (m_contextMenuPopup != nullptr && m_contextMenuPopup->isOpen()
      && std::chrono::steady_clock::now() < m_appMenus.waitingUntil) {
    m_contextMenuPopup->updateEntries(withAppMenus(*m_appMenus.rows, std::move(entries)));
  }
}

void TaskbarWidget::holdTouch(TaskRef ref, InputArea& area, const InputArea::PointerData& data) {
  m_touchHold = {.area = &area, .x = data.localX, .y = data.localY, .timer = {}};
  m_touchHold.timer.start(kTouchMenuDelay, [this, ref] {
    InputArea* const held = std::exchange(m_touchHold.area, nullptr);
    const TaskModel* task = resolveTask(m_tasks, ref, m_taskVersion);
    if (held == nullptr || task == nullptr || m_drag.active) {
      return;
    }
    m_drag.armed = m_drag.area == held;
    m_suppressTileClick = true; // lifting the finger is no tap
    openTaskContextMenu(*task, *held);
  });
}

void TaskbarWidget::openTaskContextMenu(const TaskModel& task, InputArea& area, const std::vector<TaskRef>& members) {
  auto* renderContext = PanelManager::instance().renderContext();
  if (renderContext == nullptr) {
    return;
  }

  Surface* pointerSurface = m_menuParent != nullptr ? m_menuParent : m_platform.wayland().pointerSurface();
  if (m_platform.layerSurfaceFor(WaylandSurface::wlOf(pointerSurface)) == nullptr) {
    return;
  }

  // The menu stands where a window's picture does.
  m_previewOpenTimer.stop();
  if (m_preview != nullptr) {
    m_preview->close();
  }

  const auto windows = windowsForTask(task);
  m_contextMenuHandles.clear();
  m_contextMenuInfoWindows.clear();
  m_contextMenuPrimaryHandle = task.firstHandle;
  m_contextMenuInfoPrimary = {};

  const bool infoClose = !task.exactWindowId.empty();
  if (infoClose) {
    m_contextMenuInfoWindows = windows;
    m_contextMenuInfoPrimary = ToplevelInfo{
        .title = task.title,
        .appId = task.appId,
        .identifier = !task.exactWindowId.empty() ? task.exactWindowId : task.workspaceWindowId,
        .handle = !task.exactWindowId.empty() ? nullptr : task.firstHandle,
        .exactIdentity = !task.exactWindowId.empty(),
    };
    for (const auto& window : m_contextMenuInfoWindows) {
      if (!m_contextMenuInfoPrimary.identifier.empty() && window.identifier == m_contextMenuInfoPrimary.identifier) {
        m_contextMenuInfoPrimary = window;
        break;
      }
      if (task.firstHandle != nullptr && window.handle == task.firstHandle) {
        m_contextMenuInfoPrimary = window;
        break;
      }
    }
  } else {
    m_contextMenuHandles.reserve(windows.size());
    for (const auto& window : windows) {
      if (window.handle != nullptr) {
        m_contextMenuHandles.push_back(window.handle);
      }
    }
  }

  std::vector<DesktopAction> entryActions;
  std::string entryAppName = task.idLower.empty() ? task.appId : task.idLower;
  std::string entryWorkingDir;
  bool entryTerminal = false;
  std::optional<DesktopEntry> menuEntry = desktopEntryForTask(task);
  if (menuEntry.has_value()) {
    entryActions = menuEntry->actions;
    entryAppName = menuEntry->id.empty() ? menuEntry->name : menuEntry->id;
    entryWorkingDir = menuEntry->workingDir;
    entryTerminal = menuEntry->terminal;
  } else {
    const auto& entriesIndex = windowDesktopEntries();
    for (const auto& entry : entriesIndex) {
      if (entry.idLower == task.idLower
          || entry.idLower == task.appIdLower
          || entry.startupWmClassLower == task.idLower
          || entry.startupWmClassLower == task.startupWmClassLower
          || entry.nameLower == task.nameLower) {
        entryActions = entry.actions;
        entryAppName = entry.id.empty() ? entry.name : entry.id;
        entryWorkingDir = entry.workingDir;
        entryTerminal = entry.terminal;
        menuEntry = entry;
        break;
      }
    }
  }

  const auto infoCanClose = [](const ToplevelInfo& window) {
    return !window.identifier.empty() || !window.title.empty() || !window.appId.empty();
  };
  const bool showClose = task.running
      && (infoClose ? (infoCanClose(m_contextMenuInfoPrimary) || !m_contextMenuInfoWindows.empty())
                    : !m_contextMenuHandles.empty());
  const bool closePrimaryEnabled =
      infoClose ? infoCanClose(m_contextMenuInfoPrimary) : m_contextMenuPrimaryHandle != nullptr;
  const std::size_t closeAllCount = infoClose
      ? (m_contextMenuInfoWindows.empty() ? (closePrimaryEnabled ? 1U : 0U) : m_contextMenuInfoWindows.size())
      : m_contextMenuHandles.size();

  const bool pinAvailable = !m_groupByWorkspace && menuEntry.has_value() && !menuEntry->id.empty();
  const bool isPinned = pinAvailable && shell::dock::pinned_apps::containsEntry(pinnedConfigIds(), *menuEntry);

  std::vector<ToplevelInfo> minimizeTargets;
  if (task.pinned) {
    minimizeTargets = windows;
  } else if (!members.empty()) {
    minimizeTargets.reserve(members.size());
    for (const TaskRef member : members) {
      if (const TaskModel* candidate = resolveTask(m_tasks, member, m_taskVersion); candidate != nullptr) {
        minimizeTargets.push_back(toplevelInfoForTask(*candidate));
      }
    }
  } else if (task.running) {
    minimizeTargets.push_back(toplevelInfoForTask(task));
  }
  struct MinimizeMenuAction {
    ToplevelInfo window;
    bool minimized = false;
  };
  std::unordered_map<std::int32_t, MinimizeMenuAction> minimizeActions;

  // IDs 0..N-1 => desktop actions, -1 => close single, -2 => close all, -4 => pin toggle, -6 => the dock's settings,
  // -7 and -8 => the graphics card, from AppMenuRows::kFirstId => the app's own menus.
  std::vector<ContextMenuControlEntry> entries;
  entries.reserve(entryActions.size() + 8);
  if (pinAvailable) {
    entries.push_back(
        ContextMenuControlEntry{
            .id = -4,
            .label = i18n::tr(isPinned ? "tray.menu.unpin" : "tray.menu.pin"),
            .enabled = true,
            .separator = false,
            .hasSubmenu = false,
        }
    );
  }
  // On a computer with two graphics cards.
  const auto alwaysFast =
      menuEntry.has_value() ? desktop_entry_launch::startsOnFastGraphics(*menuEntry) : std::optional<bool>();
  if (alwaysFast.has_value()) {
    entries.push_back({.id = -8, .label = i18n::tr("app-graphics.always-fast"), .checkmark = true,
                       .toggleState = *alwaysFast ? 1 : 0});
  }
  for (std::int32_t i = 0; i < static_cast<std::int32_t>(entryActions.size()); ++i) {
    entries.push_back(
        ContextMenuControlEntry{
            .id = i,
            .label = entryActions[static_cast<std::size_t>(i)].name,
            .enabled = true,
            .separator = false,
            .hasSubmenu = false,
        }
    );
  }
  if (alwaysFast == false && !task.running) { // an app that is already open stays on its card
    entries.push_back({.id = -7, .label = i18n::tr("app-graphics.open-fast")});
  }
  std::int32_t minimizeId = -100;
  for (const auto& window : minimizeTargets) {
    const auto state = m_platform.windowMinimizeState(window);
    if (!state.has_value() || (!state->minimized && !state->minimizable)) {
      continue;
    }
    std::string label = i18n::tr(state->minimized ? "common.restore" : "common.minimize");
    if (minimizeTargets.size() > 1) {
      label += ": " + (window.title.empty() ? window.appId : window.title);
    }
    entries.push_back(ContextMenuControlEntry{.id = minimizeId, .label = std::move(label)});
    minimizeActions.emplace(minimizeId, MinimizeMenuAction{.window = window, .minimized = state->minimized});
    --minimizeId;
  }
  if (showClose) {
    if (!entries.empty()) {
      entries.push_back(
          ContextMenuControlEntry{.id = -3, .label = {}, .enabled = false, .separator = true, .hasSubmenu = false}
      );
    }
    entries.push_back(
        ContextMenuControlEntry{
            .id = -1,
            .label = i18n::tr("dock.actions.close"),
            .enabled = closePrimaryEnabled,
            .separator = false,
            .hasSubmenu = false,
        }
    );
    if (closeAllCount > 1) {
      entries.push_back(
          ContextMenuControlEntry{
              .id = -2,
              .label = i18n::tr("dock.actions.close-all"),
              .enabled = true,
              .separator = false,
              .hasSubmenu = false,
          }
      );
    }
  }

  if (isDock()) {
    if (!entries.empty()) {
      entries.push_back(ContextMenuControlEntry{.id = -3, .enabled = false, .separator = true});
    }
    entries.push_back(ContextMenuControlEntry{.id = -6, .label = i18n::tr("dock.settings")});
  }

  if (entries.empty()) {
    return;
  }

  if (taskMenuPopup() == nullptr) {
    return;
  }
  std::optional<ToplevelInfo> appWindow;
  std::optional<std::string> frontWindow;
  std::shared_ptr<AppMenuRows> appRows;
  if (isDock() && task.running) {
    readAppMenus(task, true);
    appWindow = menuWindowForTask(task);
    frontWindow = m_platform.focusedCompositorWindowId();
    appRows = m_appMenus.rows;
  }
  if (appRows != nullptr) {
    if (appRows->loadsSubmenus()) {
      m_contextMenuPopup->setSubmenuLoader(
          [appRows](std::int32_t row, ContextMenuPopup::SubmenuReady ready) { appRows->loadSubmenu(row, std::move(ready)); },
          [appRows](std::int32_t row) { appRows->closed(row); }
      );
    }
    m_appMenus.waiting = entries;
    m_appMenus.waitingUntil = std::chrono::steady_clock::now() + kLateMenus;
    if (appRows->loaded()) {
      entries = withAppMenus(*appRows, std::exchange(m_appMenus.waiting, {}));
    }
  }
  m_contextMenuPopup->setOnActivate([this, entryActions, entryAppName, entryWorkingDir, entryTerminal, menuEntry,
                                     isPinned, infoClose, minimizeActions, appRows, appWindow,
                                     frontWindow](const ContextMenuControlEntry& entry) {
    if (const auto action = minimizeActions.find(entry.id); action != minimizeActions.end()) {
      const auto state = m_platform.windowMinimizeState(action->second.window);
      if (state.has_value()) {
        if (action->second.minimized) {
          m_platform.activateToplevelInfo(action->second.window);
        } else if (!state->minimized && state->minimizable) {
          (void)m_platform.minimizeToplevelInfo(action->second.window);
        }
      }
      return;
    }
    if (AppMenuRows::owns(entry.id)) {
      // The window comes to the front first: what the user picked happens where they see it.
      if (appRows != nullptr && appWindow.has_value()) {
        if (m_platform.compositorWindowIdForToplevelInfo(*appWindow) != frontWindow) {
          m_platform.activateToplevelInfo(*appWindow);
        }
        appRows->activate(entry.id);
      }
      return;
    }
    if (entry.id == -6) {
      DeferredCall::callLater([] { PanelManager::instance().openSettingsWindow("dock", true); });
      return;
    }
    if (entry.id == -8) {
      desktop_entry_launch::setStartsOnFastGraphics(*menuEntry, entry.toggleState != 1);
      return;
    }
    if (entry.id == -7) {
      DeferredCall::callLater([app = *menuEntry, &platform = m_platform, &configService = m_configService,
                               output = m_output] {
        auto launch = [app, options = desktop_entry_launch::LaunchOptions{
                                .runAsSystemdService = launchAppsAsSystemdServices(configService.config()),
                                .dbusActivatable = app.dbusActivatable,
                                .dbusAppId = app.id,
                                .fastGraphics = true,
                            }](std::string token) mutable {
          options.activationToken = std::move(token);
          (void)desktop_entry_launch::launchEntry(app, options);
        };
        platform.prepareAppLaunchOnOutput(output);
        if (platform.hasXdgActivation()) {
          platform.requestActivationTokenAsync(nullptr, app.id, std::move(launch));
        } else {
          launch({});
        }
      });
      return;
    }
    if (entry.id == -4) {
      if (menuEntry.has_value()) {
        setEntryPinned(*menuEntry, !isPinned);
      }
      return;
    }
    if (entry.id >= 0) {
      const auto idx = static_cast<std::size_t>(entry.id);
      if (idx < entryActions.size()) {
        const auto& action = entryActions[idx];
        auto& platform = m_platform;
        auto& configService = m_configService;
        const bool dbusActivatable = menuEntry.has_value() && menuEntry->dbusActivatable;
        DeferredCall::callLater([action, appName = entryAppName, workingDir = entryWorkingDir, terminal = entryTerminal,
                                 dbusActivatable, &platform, &configService] {
          auto launch = [action, appName, workingDir, terminal,
                         options = desktop_entry_launch::LaunchOptions{
                             .runAsSystemdService = launchAppsAsSystemdServices(configService.config()),
                             .dbusActivatable = dbusActivatable,
                             .dbusAppId = appName,
                         }](std::string token) mutable {
            options.activationToken = std::move(token);
            (void)desktop_entry_launch::launchAction(action, appName, workingDir, terminal, options);
          };
          if (platform.hasXdgActivation()) {
            platform.requestActivationTokenAsync(nullptr, {}, std::move(launch));
          } else {
            launch({});
          }
        });
      }
      return;
    }
    if (entry.id == -1) {
      if (infoClose) {
        m_platform.closeToplevelInfo(m_contextMenuInfoPrimary);
      } else if (m_contextMenuPrimaryHandle != nullptr) {
        m_platform.closeToplevel(m_contextMenuPrimaryHandle);
      }
      return;
    }
    if (entry.id == -2) {
      if (infoClose) {
        if (!m_contextMenuInfoWindows.empty()) {
          for (const auto& window : m_contextMenuInfoWindows) {
            m_platform.closeToplevelInfo(window);
          }
        } else {
          m_platform.closeToplevelInfo(m_contextMenuInfoPrimary);
        }
      } else {
        for (auto* handle : m_contextMenuHandles) {
          if (handle != nullptr) {
            m_platform.closeToplevel(handle);
          }
        }
      }
    }
  });

  openMenuBelowTile(area, std::move(entries));
}

ContextMenuPopup* TaskbarWidget::taskMenuPopup() {
  auto* renderContext = PanelManager::instance().renderContext();
  if (renderContext == nullptr) {
    return nullptr;
  }
  if (m_contextMenuPopup == nullptr) {
    m_contextMenuPopup = std::make_unique<ContextMenuPopup>(m_platform.wayland(), *renderContext);
  }
  m_contextMenuPopup->setShadowConfig(shadowSettings(m_configService.config()));
  m_contextMenuPopup->setSubmenuLoader({}, {});
  m_appMenus.waiting.clear();
  return m_contextMenuPopup.get();
}

void TaskbarWidget::openMenuBelowTile(InputArea& area, std::vector<ContextMenuControlEntry> entries) {
  constexpr float kTaskMenuWidth = 240.0F;
  ContextMenuPopupRequest request{
      .entries = std::move(entries),
      .minMenuWidth = kTaskMenuWidth * m_contentScale,
      .maxMenuWidth = Tokens::componentMenuMaxWidth * m_contentScale,
      .maxVisible = isDock() ? kDockMenuRows : 12,
      .parent = PopupParent{
          .surface = m_menuParent != nullptr ? m_menuParent : m_platform.wayland().pointerSurface(),
          .output = m_platform.wayland().outputId(m_output)
      },
  };
  placeMenu(request, area, m_barPosition);
  m_contextMenuPopup->open(std::move(request));
}

TaskbarFit fitTaskbarTiles(
    std::size_t count, float room, float pitch, float gap, std::optional<std::size_t> activeIndex,
    float menuWidth
) {
  TaskbarFit fit;
  const bool withMenu = menuWidth > 0.0F && activeIndex && *activeIndex < count && pitch > 0.0F;
  if (withMenu) {
    room -= menuWidth;
    fit.menuSlot = *activeIndex;
  }
  fit.visible.reserve(count);
  const auto stripWidth = [&](std::size_t tiles) { return static_cast<float>(tiles) * pitch - gap; };
  if (!(pitch > 0.0F) || count == 0 || stripWidth(count) <= room) {
    for (std::size_t i = 0; i < count; ++i) {
      fit.visible.push_back(i);
    }
    return fit;
  }
  fit.overflow = true;
  const auto slots = static_cast<std::size_t>(std::max(0.0F, std::floor((room + gap) / pitch)));
  const std::size_t shown = std::min(count, slots > 0 ? slots - 1 : 0);
  if (withMenu) {
    fit.menuSlot = shown == 0 ? 0U : std::min(*activeIndex, shown - 1);
  }
  const bool swapActive = shown > 0 && activeIndex.has_value() && *activeIndex >= shown;
  for (std::size_t i = 0; i < shown - (swapActive ? 1 : 0); ++i) {
    fit.visible.push_back(i);
  }
  if (swapActive) {
    fit.visible.push_back(*activeIndex);
  }
  return fit;
}

TaskbarWidget::ModelComparison
TaskbarWidget::compareDockModels(const std::vector<TaskModel>& previous, const std::vector<TaskModel>& next) {
  const bool same = std::ranges::equal(previous, next, [](const TaskModel& a, const TaskModel& b) {
    return dockPlace(a) == dockPlace(b) && a.pinned == b.pinned && a.icon == b.icon;
  });
  if (!same) {
    return {};
  }
  const auto changed = [&](auto test) { return !std::ranges::equal(previous, next, test); };
  return {
      .layoutEqual = true,
      .titlesChanged = changed([](const TaskModel& a, const TaskModel& b) {
        return a.title == b.title && a.displayName == b.displayName && a.running == b.running
            && a.instanceCount == b.instanceCount;
      }),
      .activesChanged = changed([](const TaskModel& a, const TaskModel& b) {
        return a.active == b.active && a.running == b.running;
      }),
      .minimizeStatesChanged = changed([](const TaskModel& a, const TaskModel& b) {
        return a.minimizeState == b.minimizeState && a.minimizedCount == b.minimizedCount;
      }),
  };
}

bool TaskbarWidget::setStripRoom(float room) {
  if (room == m_stripRoom) {
    return false;
  }
  m_stripRoom = room;
  m_rebuildPending = true;
  if (m_configOptions.combineApps == TaskbarCombine::WhenFull) {
    requestUpdate();
  }
  if (root() != nullptr) {
    root()->markLayoutDirty();
  }
  return true;
}

void TaskbarWidget::openOverflowMenu(InputArea& area, std::vector<TaskRef> hidden) {
  if (taskMenuPopup() == nullptr) {
    return;
  }
  std::vector<ContextMenuControlEntry> entries;
  entries.reserve(hidden.size());
  for (std::size_t i = 0; i < hidden.size(); ++i) {
    const TaskModel* task = resolveTask(m_tasks, hidden[i], m_taskVersion);
    if (task == nullptr) {
      continue;
    }
    const std::string& title = displayTitle(*task);
    const std::string& name = !task->displayName.empty() ? task->displayName : title;
    entries.push_back(
        ContextMenuControlEntry{.id = static_cast<std::int32_t>(i), .label = name == title ? name : name + " — " + title}
    );
  }
  if (entries.empty()) {
    return;
  }
  m_contextMenuHandles.clear();
  m_contextMenuInfoWindows.clear();
  wl_surface* const origin = m_platform.lastPointerSurface();
  m_contextMenuPopup->setOnActivate([this, hidden = std::move(hidden), origin](const ContextMenuControlEntry& entry) {
    if (entry.id < 0 || static_cast<std::size_t>(entry.id) >= hidden.size()) {
      return;
    }
    const TaskModel* task = resolveTask(m_tasks, hidden[static_cast<std::size_t>(entry.id)], m_taskVersion);
    if (task == nullptr) {
      return;
    }
    if (task->pinned) {
      activateOrLaunchPinned(*task, true, origin);
    } else {
      activateTaskModel(*task, true);
    }
  });
  openMenuBelowTile(area, std::move(entries));
}

std::string TaskbarWidget::toLower(const std::string& value) { return StringUtils::toLower(value); }

const std::string& TaskbarWidget::displayTitle(const TaskModel& task) noexcept {
  if (!StringUtils::trimLeftView(task.title).empty()) {
    return task.title;
  }
  if (!task.displayName.empty()) {
    return task.displayName;
  }
  return task.appId;
}

std::string TaskbarWidget::workspaceLabel(const Workspace& workspace, std::size_t index) {
  const auto parseLeadingNumber = [](const std::string& value) -> std::optional<std::size_t> {
    if (value.empty() || !std::isdigit(static_cast<unsigned char>(value.front()))) {
      return std::nullopt;
    }
    std::size_t parsed = 0;
    std::size_t i = 0;
    while (i < value.size() && std::isdigit(static_cast<unsigned char>(value[i]))) {
      parsed = parsed * 10 + static_cast<std::size_t>(value[i] - '0');
      ++i;
    }
    return parsed > 0 ? std::optional<std::size_t>(parsed) : std::nullopt;
  };

  if (const auto id = parseLeadingNumber(workspace.id); id.has_value()) {
    return std::to_string(*id);
  }
  if (const auto name = parseLeadingNumber(workspace.name); name.has_value()) {
    return std::to_string(*name);
  }
  if (!workspace.name.empty()) {
    return workspace.name;
  }
  if (!workspace.id.empty()) {
    return workspace.id;
  }
  if (!workspace.coordinates.empty()) {
    return std::to_string(static_cast<std::size_t>(workspace.coordinates.front()) + 1U);
  }
  return std::to_string(index + 1);
}

TaskbarWidget::ModelComparison TaskbarWidget::compareModels(
    bool groupByWorkspace, const std::vector<TaskModel>& previousTasks,
    const std::vector<WorkspaceModel>& previousWorkspaces, const std::vector<TaskModel>& nextTasks,
    const std::vector<WorkspaceModel>& nextWorkspaces
) {
  if (nextTasks.size() != previousTasks.size() || nextWorkspaces.size() != previousWorkspaces.size()) {
    return {};
  }
  bool titlesChanged = false;
  bool activesChanged = false;
  bool minimizeStatesChanged = false;
  for (std::size_t i = 0; i < nextTasks.size(); ++i) {
    const bool titleChanged =
        nextTasks[i].title != previousTasks[i].title || nextTasks[i].displayName != previousTasks[i].displayName;
    const bool activeChanged = nextTasks[i].active != previousTasks[i].active;
    const bool minimizeStateChanged = nextTasks[i].minimizeState != previousTasks[i].minimizeState
        || nextTasks[i].minimizedCount != previousTasks[i].minimizedCount;
    titlesChanged = titlesChanged || titleChanged;
    activesChanged = activesChanged || activeChanged;
    minimizeStatesChanged = minimizeStatesChanged || minimizeStateChanged;
    if (nextTasks[i].appId != previousTasks[i].appId
        || nextTasks[i].icon != previousTasks[i].icon
        || nextTasks[i].firstHandle != previousTasks[i].firstHandle
        || (groupByWorkspace
            && (activeChanged
                || minimizeStateChanged
                || nextTasks[i].workspaceKey != previousTasks[i].workspaceKey
                || nextTasks[i].workspaceWindowId != previousTasks[i].workspaceWindowId
                || nextTasks[i].exactWindowId != previousTasks[i].exactWindowId))
        || nextTasks[i].order != previousTasks[i].order
        || nextTasks[i].workspaceOrder != previousTasks[i].workspaceOrder
        || nextTasks[i].handleKey != previousTasks[i].handleKey
        || nextTasks[i].pinned != previousTasks[i].pinned
        || nextTasks[i].running != previousTasks[i].running
        || nextTasks[i].instanceCount != previousTasks[i].instanceCount
        || nextTasks[i].desktopEntryId != previousTasks[i].desktopEntryId) {
      return {};
    }
  }
  for (std::size_t i = 0; i < nextWorkspaces.size(); ++i) {
    const auto& a = nextWorkspaces[i].workspace;
    const auto& b = previousWorkspaces[i].workspace;
    if (a.id != b.id
        || a.name != b.name
        || a.active != b.active
        || a.urgent != b.urgent
        || a.occupied != b.occupied
        || nextWorkspaces[i].key != previousWorkspaces[i].key
        || nextWorkspaces[i].label != previousWorkspaces[i].label
        || nextWorkspaces[i].hostOutput != previousWorkspaces[i].hostOutput) {
      return {};
    }
  }
  return {
      .layoutEqual = true,
      .titlesChanged = titlesChanged,
      .activesChanged = activesChanged,
      .minimizeStatesChanged = minimizeStatesChanged,
  };
}

void TaskbarWidget::buildDesktopIconIndex() {
  m_appIconsByLower.clear();
  const auto& entries = windowDesktopEntries();
  for (const auto& entry : entries) {
    if (entry.icon.empty()) {
      continue;
    }
    if (!entry.id.empty()) {
      m_appIconsByLower[toLower(entry.id)] = entry.icon;
    }
    if (!entry.startupWmClass.empty()) {
      m_appIconsByLower[toLower(entry.startupWmClass)] = entry.icon;
    }
    if (!entry.nameLower.empty()) {
      m_appIconsByLower[entry.nameLower] = entry.icon;
    }
  }
  m_desktopEntriesVersion = desktopEntriesVersion();
}

ResolvedIcon TaskbarWidget::resolveIcon(const std::string& appId, const std::string& iconNameOrPath) {
  const int iconTargetSize =
      std::max(1, static_cast<int>(std::round(Style::baseGlyphSize * m_configOptions.iconScale * m_contentScale)));

  auto resolveIconName = [this, iconTargetSize](const std::string& name) -> ResolvedIcon {
    if (name.empty()) {
      return {};
    }
    if (m_configOptions.preferSymbolicIcons) {
      return m_iconResolver.resolveSymbolicPreferred(name, iconTargetSize);
    }
    return ResolvedIcon{.path = m_iconResolver.resolve(name, iconTargetSize)};
  };

  if (!iconNameOrPath.empty()) {
    if (ResolvedIcon primary = resolveIconName(iconNameOrPath); !primary.path.empty()) {
      return primary;
    }
  }

  if (appId.starts_with("steam_app_")) {
    if (const auto entry = app_identity::findDesktopEntry(appId, windowDesktopEntries());
        entry.has_value() && !entry->icon.empty()) {
      if (ResolvedIcon steamIcon = resolveIconName(entry->icon); !steamIcon.path.empty()) {
        return steamIcon;
      }
    }
  }

  if (const auto internal = internal_apps::metadataForAppId(appId); internal.has_value()) {
    return ResolvedIcon{.path = internal->iconPath};
  }

  const std::string appIdLower = toLower(appId);
  const auto it = m_appIconsByLower.find(appIdLower);
  if (it != m_appIconsByLower.end()) {
    if (ResolvedIcon desktopIcon = resolveIconName(it->second); !desktopIcon.path.empty()) {
      return desktopIcon;
    }
  }
  if (!appId.empty()) {
    if (ResolvedIcon appIcon = resolveIconName(appId); !appIcon.path.empty()) {
      return appIcon;
    }
  }
  // Symbolic icons are all one color: there a plain program stands for the app.
  if (!appId.empty() && !m_configOptions.preferSymbolicIcons) {
    if (std::string letter = window_app::letterIconPath(appId); !letter.empty()) {
      return ResolvedIcon{.path = std::move(letter)};
    }
  }
  return resolveIconName("application-x-executable");
}

bool TaskbarWidget::activeWorkspaceIndex(std::size_t& index) const {
  const auto& workspaces = navigationWorkspaces();
  if (workspaces.empty()) {
    return false;
  }

  // Try to find the workspace of the globally active task first
  for (const auto& task : m_tasks) {
    if (task.active) {
      for (std::size_t i = 0; i < workspaces.size(); ++i) {
        if (taskInWorkspaceGroup(task, workspaces[i])) {
          index = i;
          return true;
        }
      }
      break; // Found active task, but it doesn't belong to any workspace we have
    }
  }

  // Fallback to the active workspace on the current output
  for (std::size_t i = 0; i < workspaces.size(); ++i) {
    if (workspaces[i].workspace.active && workspaces[i].hostOutput == m_output) {
      index = i;
      return true;
    }
  }

  // Fallback to any active workspace
  for (std::size_t i = 0; i < workspaces.size(); ++i) {
    if (workspaces[i].workspace.active) {
      index = i;
      return true;
    }
  }
  return false;
}

const std::vector<TaskbarWidget::WorkspaceModel>& TaskbarWidget::navigationWorkspaces() const noexcept {
  return (m_hideEmptyWorkspaces && !m_allWorkspaces.empty()) ? m_allWorkspaces : m_workspaces;
}

void TaskbarWidget::activateAdjacentWorkspace(int direction) {
  const auto& workspaces = navigationWorkspaces();
  if (!m_groupByWorkspace || workspaces.empty() || direction == 0) {
    return;
  }

  std::size_t targetIndex = 0;
  std::size_t current = 0;
  if (!activeWorkspaceIndex(current)) {
    targetIndex = direction > 0 ? 0 : (workspaces.size() - 1);
  } else if (direction > 0) {
    if (current + 1 >= workspaces.size()) {
      return;
    }
    targetIndex = current + 1;
  } else {
    if (current == 0) {
      return;
    }
    targetIndex = current - 1;
  }

  const auto& targetWs = workspaces[targetIndex];
  m_platform.activateWorkspace(workspaceHostOutput(targetWs), targetWs.workspace);
}

void TaskbarWidget::cycleAdjacent(int direction) {
  if (m_groupByWorkspace) {
    activateAdjacentWorkspace(direction);
  } else {
    activateAdjacentTask(direction);
  }
}

void TaskbarWidget::activateAdjacentTask(int direction) {
  if (m_tasks.size() < 2 || direction == 0) {
    return;
  }

  const size_t activeTaskIndex =
      std::ranges::find_if(m_tasks, [](const TaskModel& t) { return t.active; }) - m_tasks.begin();
  if (activeTaskIndex >= m_tasks.size()) {
    return;
  }

  size_t newIndex = activeTaskIndex;
  for (size_t tries = 0; tries < m_tasks.size(); ++tries) {
    if (direction > 0) {
      if (newIndex + 1 >= m_tasks.size()) {
        return;
      }
      ++newIndex;
    } else {
      if (newIndex == 0) {
        return;
      }
      --newIndex;
    }
    const auto& candidate = m_tasks[newIndex];
    if (!candidate.running && candidate.pinned) {
      continue;
    }
    if (candidate.pinned) {
      activateOrLaunchPinned(candidate, false);
    } else {
      activateTaskModel(candidate);
    }
    return;
  }
}

wl_output* TaskbarWidget::toplevelOutputFilter() const noexcept { return m_showAllOutputs ? nullptr : m_output; }

bool TaskbarWidget::useMultiOutputWorkspaceKeys() const noexcept {
  if (!m_showAllOutputs) {
    return false;
  }
  std::size_t n = 0;
  for (const auto& wo : m_platform.outputs()) {
    if (wo.output != nullptr) {
      ++n;
    }
  }
  return n > 1;
}

std::string TaskbarWidget::workspaceKeyPrefixForOutput(wl_output* out) const {
  if (!useMultiOutputWorkspaceKeys()) {
    return {};
  }
  std::string connector;
  if (const auto* info = m_platform.findOutputByWl(out); info != nullptr) {
    connector = info->connectorName;
  }
  if (!connector.empty()) {
    return connector + '\x1e';
  }
  return "display\x1e";
}

wl_output* TaskbarWidget::workspaceHostOutput(const WorkspaceModel& model) const noexcept {
  return model.hostOutput != nullptr ? model.hostOutput : m_output;
}

bool TaskbarWidget::workspaceUsesFocusedStyle(const WorkspaceModel& model) const noexcept {
  return model.workspace.active
      && (!m_focusedOutputOnly || m_platform.preferredInteractiveOutput() == workspaceHostOutput(model));
}

ColorSpec TaskbarWidget::workspaceFillColor(const WorkspaceModel& model) const {
  const Workspace& workspace = model.workspace;

  if (workspace.active) {
    return workspaceUsesFocusedStyle(model) ? m_focusedColor : m_occupiedColor;
  }

  if (workspace.urgent) {
    return m_urgentColor;
  }

  if (workspace.occupied) {
    return m_occupiedColor;
  }

  ColorSpec color = m_emptyColor;
  color.alpha *= 0.55F;
  return color;
}

ColorSpec TaskbarWidget::workspaceTextColor(const WorkspaceModel& model) const {
  const Workspace& workspace = model.workspace;

  if (workspace.urgent) {
    return m_minimal ? m_urgentColor : readableColorForFill(m_urgentColor);
  }

  if (!m_minimal) {
    return readableColorForFill(workspaceFillColor(model));
  }

  if (workspace.active) {
    return workspaceUsesFocusedStyle(model) ? m_focusedColor : m_occupiedColor;
  }

  if (workspace.occupied) {
    return m_occupiedColor;
  }

  ColorSpec color = m_emptyColor;
  color.alpha *= 0.55F;
  return color;
}

ColorRole TaskbarWidget::onRoleForFill(ColorRole fill) {
  switch (fill) {
  case ColorRole::Accent:
  case ColorRole::Danger:
    return ColorRole::OnAccent;
  default:
    return ColorRole::Label1;
  }
}

ColorSpec TaskbarWidget::readableColorForFill(const ColorSpec& fill) {
  if (fill.role.has_value()) {
    return colorSpecFromRole(onRoleForFill(*fill.role));
  }
  return fixedColorSpec(readableTextColorForBackground(resolveColorSpec(fill)));
}
