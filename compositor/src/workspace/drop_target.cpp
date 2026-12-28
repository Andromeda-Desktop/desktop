#include "workspace/drop_target.h"

#include "layout/dwindle.h"
#include "layout/layout.h"
#include "layout/master.h"
#include "layout/scrolling.h"
#include "model/focus_port.h"
#include "model/model_context.h"
#include "model/model_ports.h"
#include "output/output.h"
#include "view/view.h"
#include "view/windows.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

// clang-format off
#include <algorithm>
#include <cmath>
#include "wlr.h"
// clang-format on

namespace andromeda {

  namespace {
    constexpr int kColumnHintWidth = 300;
    constexpr int kRowHintEdgeHeight = 150;
    constexpr int kRowHintMidHeight = 300;
    constexpr int kScrollingEdgeDropWidth = 32;

    struct ScrollingTarget {
      int column = 0;
      int row = -1;
    };

    struct DwindleTarget {
      View* view = nullptr;
      uint32_t edge = 0;
      int leaf = -1;
      wlr_box hint{};
    };

    // row < 0 starts the empty stack at gap index `column`.
    struct MasterTarget {
      int column = 0;
      int row = 0;
      wlr_box hint{};
    };

    wlr_box columnHintBox(
        const Workspace& workspace, const ScrollingLayout& layout, const wlr_box& usable, int gapIndex, double scroll,
        View* dragged, const std::optional<DropColumnWidth>& width
    ) {
      const bool v = workspace.scrollingVertical();
      const int edgePad = workspace.layoutConfig().edgePad;
      const int gap = workspace.layoutConfig().totalGap;
      const int viewportPrimary = workspace.scrollViewportExtent();
      const int columnCount = static_cast<int>(workspace.layout().columns().size());
      const int clampedGap = std::clamp(gapIndex, 0, columnCount);

      int hintPrimary = 0;
      int hintExtent = kColumnHintWidth;
      if (columnCount == 0) {
        // An empty row has one place to land, so the hint is that place and not a mark between columns.
        const std::optional<double> fraction =
            width ? std::optional<double>(width->fullWidth ? 1.0 : width->fraction) : std::nullopt;
        const ScrollingLayout::ColumnSpan span = layout.onlyColumnSpan(dragged, fraction, viewportPrimary);
        hintPrimary = span.x + static_cast<int>(std::lround(scroll));
        hintExtent = span.width;
      } else if (clampedGap <= 0) {
        hintPrimary = layout.columnX(0, viewportPrimary) - gap - kColumnHintWidth;
      } else if (clampedGap >= columnCount) {
        hintPrimary = layout.columnX(columnCount - 1, viewportPrimary)
            + layout.columnWidth(columnCount - 1, viewportPrimary)
            + gap;
      } else {
        hintPrimary = layout.columnX(clampedGap, viewportPrimary) - gap / 2 - kColumnHintWidth / 2;
      }

      const int primaryPosition =
          (v ? usable.y : usable.x) + edgePad + hintPrimary - static_cast<int>(std::lround(scroll));
      const int crossPosition = (v ? usable.x : usable.y) + edgePad;
      const int crossExtent = std::max(1, (v ? usable.width : usable.height) - 2 * edgePad);
      if (v) {
        return {
            .x = crossPosition,
            .y = primaryPosition,
            .width = crossExtent,
            .height = hintExtent,
        };
      }
      return {
          .x = primaryPosition,
          .y = crossPosition,
          .width = hintExtent,
          .height = crossExtent,
      };
    }

    wlr_box stackHintBox(
        const Workspace& workspace, const ScrollingLayout& layout, const wlr_box& usable, int columnIndex, int rowIndex,
        double scroll
    ) {
      if (columnIndex < 0 || columnIndex >= static_cast<int>(workspace.layout().columns().size())) {
        return {};
      }
      const bool v = workspace.scrollingVertical();
      const int edgePad = workspace.layoutConfig().edgePad;
      const int viewportPrimary = workspace.scrollViewportExtent();
      const Column& column = workspace.layout().columns()[static_cast<size_t>(columnIndex)];
      const int rowCount = static_cast<int>(column.views.size());
      const int row = std::clamp(rowIndex, 0, rowCount);
      const int crossOrigin = v ? usable.x : usable.y;
      const int crossExtent = v ? usable.width : usable.height;

      int hintCross = 0;
      int hintCrossExtent = 0;
      if (row == 0) {
        hintCross = crossOrigin + edgePad;
        hintCrossExtent = kRowHintEdgeHeight;
      } else if (row >= rowCount) {
        hintCross = crossOrigin + crossExtent - edgePad - kRowHintEdgeHeight;
        hintCrossExtent = kRowHintEdgeHeight;
      } else {
        const wlr_box target = workspace.layout().targetBox(column.views[static_cast<size_t>(row)]);
        const int boundary = (v ? target.x : target.y) - workspace.layoutConfig().totalGap / 2;
        hintCross = boundary - kRowHintMidHeight / 2;
        hintCrossExtent = kRowHintMidHeight;
      }

      const int primaryPosition = (v ? usable.y : usable.x)
          + edgePad
          + layout.columnX(columnIndex, viewportPrimary)
          - static_cast<int>(std::lround(scroll));
      const int primaryExtent = layout.columnWidth(columnIndex, viewportPrimary);
      if (v) {
        return {
            .x = hintCross,
            .y = primaryPosition,
            .width = hintCrossExtent,
            .height = primaryExtent,
        };
      }
      return {
          .x = primaryPosition,
          .y = hintCross,
          .width = primaryExtent,
          .height = hintCrossExtent,
      };
    }

    wlr_box clampHintBox(const wlr_box& box, const wlr_box& usable) {
      const int clampedX = std::max(box.x, usable.x);
      const int clampedY = std::max(box.y, usable.y);
      const int clampedX2 = std::min(box.x + box.width, usable.x + usable.width);
      const int clampedY2 = std::min(box.y + box.height, usable.y + usable.height);
      if (clampedX >= clampedX2 || clampedY >= clampedY2) {
        return {};
      }
      return {
          .x = clampedX,
          .y = clampedY,
          .width = clampedX2 - clampedX,
          .height = clampedY2 - clampedY,
      };
    }

    DwindleTarget
    computeDwindleTarget(const DwindleLayout& layout, double worldX, double worldY, const View* excludedView) {
      DwindleTarget result{};
      result.leaf = layout.leafIndexAt(worldX, worldY);
      if (result.leaf < 0) {
        return result;
      }

      const wlr_box targetBox = layout.targetBoxByIndex(result.leaf);
      const auto& leaves = layout.columns();
      if (targetBox.width <= 0
          || targetBox.height <= 0
          || result.leaf >= static_cast<int>(leaves.size())
          || leaves[static_cast<size_t>(result.leaf)].views.empty()) {
        return result;
      }

      result.view = leaves[static_cast<size_t>(result.leaf)].views.front();
      if (result.view == excludedView) {
        result.view = nullptr;
        return result;
      }

      const double fx = (worldX - targetBox.x) / static_cast<double>(targetBox.width);
      const double fy = (worldY - targetBox.y) / static_cast<double>(targetBox.height);
      result.hint = targetBox;
      if (std::min(fx, 1.0 - fx) <= std::min(fy, 1.0 - fy)) {
        if (fx <= 0.5) {
          result.edge = WLR_EDGE_LEFT;
          result.hint.width = targetBox.width / 2;
        } else {
          result.edge = WLR_EDGE_RIGHT;
          result.hint.x = targetBox.x + targetBox.width / 2;
          result.hint.width = targetBox.width - targetBox.width / 2;
        }
      } else if (fy <= 0.5) {
        result.edge = WLR_EDGE_TOP;
        result.hint.height = targetBox.height / 2;
      } else {
        result.edge = WLR_EDGE_BOTTOM;
        result.hint.y = targetBox.y + targetBox.height / 2;
        result.hint.height = targetBox.height - targetBox.height / 2;
      }
      return result;
    }
    bool atStripStartEdge(double primaryWorld, int primaryOrigin) {
      return primaryWorld >= static_cast<double>(primaryOrigin - kScrollingEdgeDropWidth)
          && primaryWorld <= static_cast<double>(primaryOrigin + kScrollingEdgeDropWidth);
    }

    bool atStripEndEdge(double primaryWorld, int primaryOrigin, int primaryExtent) {
      const int edge = primaryOrigin + primaryExtent;
      return primaryWorld >= static_cast<double>(edge - kScrollingEdgeDropWidth)
          && primaryWorld <= static_cast<double>(edge + kScrollingEdgeDropWidth);
    }

    ScrollingTarget computeScrollingTarget(
        const Workspace& workspace, const ScrollingLayout& layout, const wlr_box& usable, const wlr_box& visible,
        double scroll, double worldX, double worldY, const DropTargetOptions& options
    ) {
      const bool v = workspace.scrollingVertical();
      const int edgePad = workspace.layoutConfig().edgePad;
      const int totalGap = workspace.layoutConfig().totalGap;
      const int viewportPrimary = workspace.scrollViewportExtent();
      const int columnCount = static_cast<int>(layout.columns().size());
      const double primaryWorld = v ? worldY : worldX;
      const int primaryOrigin = v ? usable.y : usable.x;
      const double crossWorld = v ? worldX : worldY;
      const int crossOrigin = v ? usable.x : usable.y;
      const int crossExtent = v ? usable.width : usable.height;

      // A band at the viewport's primary edges always opens a column in the gap nearest to it, beside the window on
      // show, and never stacks into a column that crosses the edge. Overview cards projected beyond the viewport remain
      // ordinary content targets.
      const int visiblePrimaryOrigin = v ? visible.y : visible.x;
      const int visiblePrimaryExtent = v ? visible.height : visible.width;
      const bool atViewportEdge = options.reserveScrollingViewportEdges
          && (atStripStartEdge(primaryWorld, visiblePrimaryOrigin)
              || atStripEndEdge(primaryWorld, visiblePrimaryOrigin, visiblePrimaryExtent));

      const double layoutPrimary = primaryWorld - primaryOrigin - edgePad + scroll;

      for (int columnIndex = 0; !atViewportEdge && columnIndex < columnCount; ++columnIndex) {
        const int columnPrimary = layout.columnX(columnIndex, viewportPrimary);
        const int columnExtent = layout.columnWidth(columnIndex, viewportPrimary);
        const double leadingFraction =
            options.endpointGapsOutsideColumns && columnIndex == 0 ? 0.0 : options.columnSideShare;
        const double trailingFraction =
            options.endpointGapsOutsideColumns && columnIndex == columnCount - 1 ? 1.0 : 1.0 - options.columnSideShare;
        if (layoutPrimary < columnPrimary + columnExtent * leadingFraction
            || layoutPrimary > columnPrimary + columnExtent * trailingFraction) {
          continue;
        }
        const Column& column = layout.columns()[static_cast<size_t>(columnIndex)];
        int nearestRow = 0;
        double rowDistance = std::abs(crossWorld - (crossOrigin + edgePad));
        for (int row = 1; row <= static_cast<int>(column.views.size()); ++row) {
          // Boundaries lie between units: a tab group's tabs share one box, with no boundary between them.
          if (const TabGroup* group = column.tabs.groupAt(static_cast<size_t>(row));
              group != nullptr && static_cast<size_t>(row) > group->first) {
            continue;
          }
          const wlr_box target =
              row == static_cast<int>(column.views.size()) ? wlr_box{} : layout.targetBox(column.views[row]);
          const int boundary = row == static_cast<int>(column.views.size()) ? crossOrigin + crossExtent - edgePad
                                                                            : (v ? target.x : target.y) - totalGap / 2;
          const double distance = std::abs(crossWorld - boundary);
          if (distance < rowDistance) {
            nearestRow = row;
            rowDistance = distance;
          }
        }
        return {.column = columnIndex, .row = nearestRow};
      }

      int nearestGap = 0;
      double nearestDistance = std::abs(layoutPrimary);
      for (int gap = 1; gap <= columnCount; ++gap) {
        const int boundary = gap == columnCount ? layout.columnX(gap, viewportPrimary) - totalGap
                                                : layout.columnX(gap, viewportPrimary) - totalGap / 2;
        const double distance = std::abs(layoutPrimary - boundary);
        if (distance < nearestDistance) {
          nearestGap = gap;
          nearestDistance = distance;
        }
      }
      return {.column = nearestGap, .row = -1};
    }

    MasterTarget computeMasterTarget(
        const Workspace& workspace, const MasterStackLayout& layout, const wlr_box& usable, double worldX, double worldY
    ) {
      // The first window starts the master area.
      if (layout.columns().empty()) {
        return {.hint = layout.emptyMasterBox(usable)};
      }

      // An empty stack owns its side up to the middle of the gap it would open, so a drop there starts the stack
      // instead of joining the master area that currently spans it.
      const double halfGap = workspace.layoutConfig().totalGap / 2.0;
      for (const MasterStackLayout::EmptyStack& stack : layout.emptyStacks(usable)) {
        const bool hit =
            stack.gap == 0 ? worldX < stack.box.x + stack.box.width + halfGap : worldX >= stack.box.x - halfGap;
        if (hit) {
          return {.column = stack.gap, .row = -1, .hint = stack.box};
        }
      }

      int selectedColumn = 0;
      wlr_box selectedArea{};
      double selectedDistance = 0.0;
      bool haveSelection = false;
      for (int columnIndex = 0; columnIndex < static_cast<int>(layout.columns().size()); ++columnIndex) {
        const Column& column = layout.columns()[static_cast<size_t>(columnIndex)];
        wlr_box area{};
        bool haveArea = false;
        for (const View* view : column.views) {
          const wlr_box box = layout.targetBox(view);
          if (box.width <= 0 || box.height <= 0) {
            continue;
          }
          if (!haveArea) {
            area = box;
            haveArea = true;
          } else {
            const int right = std::max(area.x + area.width, box.x + box.width);
            const int bottom = std::max(area.y + area.height, box.y + box.height);
            area.x = std::min(area.x, box.x);
            area.y = std::min(area.y, box.y);
            area.width = right - area.x;
            area.height = bottom - area.y;
          }
        }
        if (!haveArea) {
          continue;
        }

        double distance = 0.0;
        if (worldX < area.x) {
          distance = area.x - worldX;
        } else if (worldX > area.x + area.width) {
          distance = worldX - (area.x + area.width);
        }
        if (!haveSelection || distance < selectedDistance) {
          selectedColumn = columnIndex;
          selectedArea = area;
          selectedDistance = distance;
          haveSelection = true;
        }
      }
      if (!haveSelection) {
        return {};
      }

      const Column& column = layout.columns()[static_cast<size_t>(selectedColumn)];
      int nearestRow = 0;
      double nearestDistance = std::abs(worldY - selectedArea.y);
      const int rowCount = static_cast<int>(column.views.size());
      for (int row = 1; row <= rowCount; ++row) {
        const int boundary = row == rowCount
            ? selectedArea.y + selectedArea.height
            : layout.targetBox(column.views[static_cast<size_t>(row)]).y - workspace.layoutConfig().totalGap / 2;
        const double distance = std::abs(worldY - boundary);
        if (distance < nearestDistance) {
          nearestRow = row;
          nearestDistance = distance;
        }
      }

      wlr_box hint{
          .x = selectedArea.x,
          .y = selectedArea.y,
          .width = selectedArea.width,
          .height = kRowHintEdgeHeight,
      };
      if (nearestRow == rowCount) {
        hint.y = selectedArea.y + selectedArea.height - kRowHintEdgeHeight;
      } else if (nearestRow > 0) {
        const int boundary =
            layout.targetBox(column.views[static_cast<size_t>(nearestRow)]).y - workspace.layoutConfig().totalGap / 2;
        hint.y = boundary - kRowHintMidHeight / 2;
        hint.height = kRowHintMidHeight;
      }
      return {.column = selectedColumn, .row = nearestRow, .hint = hint};
    }
  } // namespace
  std::optional<DropColumnWidth> captureDropColumnWidth(const Workspace& source, const View* view) {
    const ScrollingLayout* scrolling = source.scrollingLayout();
    if (scrolling == nullptr || view == nullptr) {
      return std::nullopt;
    }
    const int columnIndex = scrolling->columnOf(view);
    const auto& columns = scrolling->columns();
    if (columnIndex < 0 || columnIndex >= static_cast<int>(columns.size())) {
      return std::nullopt;
    }
    const Column& column = columns[static_cast<size_t>(columnIndex)];
    if (column.views.size() != 1) {
      return std::nullopt;
    }
    return DropColumnWidth{
        .fraction = column.savedWidthFrac > 0.0 ? column.savedWidthFrac : column.widthFrac,
        .fullWidth = column.savedWidthFrac > 0.0,
    };
  }

  DropTarget computeDropTarget(
      Workspace& workspace, double worldX, double worldY, View* dragged, const DropTargetOptions& options
  ) {
    DropTarget result{.workspace = &workspace};
    if (workspace.group() == nullptr || workspace.group()->output() == nullptr) {
      return result;
    }
    const wlr_box visible = workspace.usableArea();
    const wlr_box usable = workspace.tiledArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return result;
    }

    if (workspace.layoutMode() == LayoutMode::Floating) {
      // Floating workspaces offer no tiled drop target or hint.
      return result;
    }
    // Layout mode is a genuine policy fork here. Each layout wants different
    // drop targets and hint shapes.
    if (DwindleLayout* dwindle = workspace.dwindleLayout()) {
      const DwindleTarget target = computeDwindleTarget(*dwindle, worldX, worldY, dragged);
      result.column = target.leaf >= 0 ? target.leaf : static_cast<int>(workspace.layout().columns().size());
      result.view = target.view;
      result.edge = target.edge;
      if (target.view != nullptr && target.edge != 0) {
        result.hintBox = target.hint;
      } else if (dwindle->columns().empty()) {
        // The first window takes the whole area.
        result.hintBox = dwindle->contentArea(usable);
      }
    } else if (const MasterStackLayout* master = workspace.masterLayout()) {
      const MasterTarget target = computeMasterTarget(workspace, *master, usable, worldX, worldY);
      result.column = target.column;
      result.row = target.row;
      result.hintBox = target.hint;
    } else if (const ScrollingLayout* scrolling = workspace.scrollingLayout()) {
      const ScrollingLayout& layout = *scrolling;
      const double scroll = layout.scroll();
      const ScrollingTarget target =
          computeScrollingTarget(workspace, layout, usable, visible, scroll, worldX, worldY, options);
      result.column = target.column;
      result.row = target.row;
      if (target.row >= 0) {
        result.hintBox = stackHintBox(workspace, layout, usable, target.column, target.row, scroll);
      } else {
        result.hintBox =
            columnHintBox(workspace, layout, usable, target.column, scroll, dragged, options.columnWidth);
        if (options.clipHintToUsable) {
          // A gap at the border of the view lies outside it; its hint slides in, so every drop shows where it lands.
          const bool v = workspace.scrollingVertical();
          const int origin = v ? visible.y : visible.x;
          const int extent = v ? visible.height : visible.width;
          int& position = v ? result.hintBox.y : result.hintBox.x;
          const int hintExtent = v ? result.hintBox.height : result.hintBox.width;
          position = std::clamp(position, origin, origin + std::max(0, extent - hintExtent));
        }
      }
    } else {
      result.column = static_cast<int>(workspace.layout().columns().size());
    }

    // Tabs share one box, so a drop over a tab group's bar or middle picks its place among the tabs rather than a row
    // boundary.
    if (result.row >= 0) {
      if (const std::optional<TabDrop> tab = workspace.tabs().dropSlot(result.column, worldX, worldY)) {
        result.row = tab->row;
        result.tab = tab->member;
        result.hintBox = tab->hint;
      }
    }

    if (options.clipHintToUsable) {
      result.hintBox = clampHintBox(result.hintBox, visible);
    }
    return result;
  }

  void applyDrop(
      const ModelContext& model, View& view, Workspace& target, const DropTarget& drop,
      const DropColumnWidth* columnWidth, bool animate
  ) {
    if (model.windows.scratchpads() != nullptr && model.windows.scratchpads()->contains(&view)) {
      return;
    }
    if (target.layoutMode() == LayoutMode::Floating) {
      view.floatForLayout();
      view.moveToWorkspace(&target);
      target.markArrange(animate);
      model.ports.focus->focusView(&view, FocusReason::DragDrop);
      return;
    }
    const auto restoreSceneParent = [&view, &target]() {
      const bool fullscreen = view.currentFullscreen() || view.scheduledFullscreen();
      view.setSceneParent(fullscreen ? target.fullscreenTree() : target.viewLayer(true));
    };
    // Policy fork again: a dwindle drop splits a leaf, while other layouts use
    // the generic column and row insertion interface.
    if (DwindleLayout* dwindle = target.dwindleLayout()) {
      const bool splitDrop =
          drop.view != nullptr && drop.view != &view && drop.edge != 0 && dwindle->columnOf(drop.view) >= 0;
      if (view.workspace() != &target) {
        // Auto-attach would split the focused leaf and send a stale configure
        // before the explicit placement below.
        view.moveToWorkspace(&target, /*attachToLayout=*/false);
        target.exitFullscreenForIncomingView(&view);
      } else {
        dwindle->removeView(&view);
      }
      if (splitDrop) {
        dwindle->insertViewSplitOnView(&view, drop.view, drop.edge);
      } else {
        dwindle->insertView(&view, static_cast<int>(dwindle->columns().size()));
      }
      restoreSceneParent();
      target.markArrange(animate);
      model.ports.focus->focusView(&view, FocusReason::DragDrop);
      return;
    }

    if (view.workspace() != &target) {
      view.moveToWorkspace(&target, /*attachToLayout=*/false);
      target.exitFullscreenForIncomingView(&view);
    } else {
      target.layout().removeView(&view);
    }
    TabbedContainers* containers = target.layout().tabbedContainers();
    const bool joinedTabs = drop.row >= 0
        && drop.tab != nullptr
        && containers != nullptr
        && containers->insertTab(&view, std::max(0, drop.column), drop.row, drop.tab);
    if (drop.row >= 0) {
      if (ColumnOps* ops = target.layout().columnOps(); !joinedTabs && ops != nullptr) {
        ops->insertViewIntoColumn(&view, std::max(0, drop.column), drop.row);
      }
    } else if (
        MasterStackLayout* master = target.masterLayout(); master == nullptr || !master->openStack(&view, drop.column)
    ) {
      target.layout().insertView(&view, std::max(0, drop.column));
      if (columnWidth != nullptr) {
        const int column = target.layout().columnOf(&view);
        if (ColumnOps* ops = target.layout().columnOps()) {
          ops->setWidthFraction(column, columnWidth->fraction);
          if (columnWidth->fullWidth) {
            ops->toggleFullWidth(column);
          }
        }
        view.setMaximizedState(columnWidth->fullWidth);
      }
    }
    restoreSceneParent();
    target.markArrange(animate);
    model.ports.focus->focusView(&view, FocusReason::DragDrop);
  }

} // namespace andromeda
