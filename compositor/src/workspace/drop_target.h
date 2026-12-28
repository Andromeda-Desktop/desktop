#pragma once

#include "util/tracked.h"

#include <cstdint>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  class View;
  class Workspace;
  struct ModelContext;

  struct DropColumnWidth {
    double fraction = 0.5;
    bool fullWidth = false;
  };

  struct DropTargetOptions {
    bool clipHintToUsable = true;
    bool reserveScrollingViewportEdges = true;
    bool endpointGapsOutsideColumns = false;
    // The share of a scrolling column at each side that opens a new column beside it; between them a drop stacks.
    double columnSideShare = 0.2;
    // The width applyDrop gives a new scrolling column; empty, a new column's own.
    std::optional<DropColumnWidth> columnWidth;
  };
  // Captures the width owned by a single-view scrolling column before a drag
  // detaches it. Stacked views do not own their destination column width.
  [[nodiscard]] std::optional<DropColumnWidth> captureDropColumnWidth(const Workspace& source, const View* view);

  // Where a dragged tile would land, plus the world-space hint rectangle. Scrolling: row >= 0 inserts into column
  // `column` at that row; row < 0 opens a new column at gap index `column`. Master: as scrolling, except row < 0 starts
  // the empty stack at gap index `column`. Dwindle: `view`/`edge` name a directional split; when there is no splittable
  // leaf they are null/0 and `column` falls back to the append index. A zero-sized hintBox means "draw nothing".
  // A drag holds its target from one motion to the next, and an emptied dynamic workspace goes away in between: the
  // reference is null then.
  struct DropTarget {
    Ref<Workspace> workspace;
    int column = -1;
    int row = -1;
    // A member of the tab group the row joins, else null for a standalone row.
    const View* tab = nullptr;
    View* view = nullptr;
    uint32_t edge = 0;
    wlr_box hintBox{};
  };

  // `worldX`/`worldY` are layout coordinates. The normal cursor path clips the hint to the output's usable area and
  // reserves its viewport edges. A projected overview path can preserve the hint until after applying its own output
  // bounds and use only the scrolling strip's content-space targets.
  [[nodiscard]] DropTarget computeDropTarget(
      Workspace& workspace, double worldX, double worldY, View* dragged, const DropTargetOptions& options
  );

  // Inserts `view` at `drop` and focuses it. `columnWidth` restores a detached scrolling column when the drop opens a
  // new column; stack drops retain the destination column's width. The caller has already detached `view`.
  void applyDrop(
      const ModelContext& model, View& view, Workspace& target, const DropTarget& drop,
      const DropColumnWidth* columnWidth, bool animate
  );

} // namespace andromeda
