#pragma once

extern "C" {
#include <andromedafx/types/fx/clipped_region.h>
#include <wlr/util/box.h>
}

#include <cmath>

namespace andromeda {
  // Offset centering a client buffer of `contentSize` in a fullscreen tile of `tileSize`. Negative when the buffer is
  // the larger of the two, which crops it equally on both sides; a fullscreen buffer is never scaled, because scaling a
  // client that is mid mode-change shows it at the wrong aspect ratio.
  [[nodiscard]] constexpr int fullscreenCenterOffset(int tileSize, int contentSize) {
    return contentSize > 0 ? (tileSize - contentSize) / 2 : 0;
  }

  // One surface of an animated presentation: its source box and where it is drawn (dest, root surface coordinates).
  struct PresentedPiece {
    wlr_fbox src;
    wlr_box dest;
  };

  // A presented edge snapped to a pixel. Edges are snapped, not sizes, so surfaces sharing an edge meet on one pixel.
  [[nodiscard]] constexpr int presentedEdge(double edge) { return static_cast<int>(std::floor(edge + 0.5)); }

  // Map a surface of the view's subsurface tree through an animated presentation. `content` is the box the view is drawn
  // at and `clip` its visible part (surface coordinates). The surface sits at `originX`, `originY` in root surface
  // coordinates and scales about the geometry origin by content / geometry, so the root and its subsurfaces stay
  // together; `base` is its buffer source box (client viewport and scale). A scene clip cannot do this: it crops 1:1
  // and caps at the committed surface size. `shiftX`, `shiftY` move the presented surface inside the clip, so content
  // can stick to any edge of its box. Empty boxes when nothing of the surface is visible.
  [[nodiscard]] constexpr PresentedPiece presentedPiece(
      const wlr_fbox& base, const wlr_box& geometry, const wlr_box& content, const wlr_box& clip, double originX,
      double originY, int surfaceWidth, int surfaceHeight, int shiftX = 0, int shiftY = 0
  ) {
    if (content.width <= 0
        || content.height <= 0
        || geometry.width <= 0
        || geometry.height <= 0
        || surfaceWidth <= 0
        || surfaceHeight <= 0) {
      return {};
    }
    // Surface px per presented px.
    const double fx = static_cast<double>(geometry.width) / content.width;
    const double fy = static_cast<double>(geometry.height) / content.height;
    // The whole surface, presented. Each edge maps from its surface coordinate, so a neighbour's shared edge maps the
    // same.
    const double dx = geometry.x + (originX - geometry.x) / fx + shiftX;
    const double dy = geometry.y + (originY - geometry.y) / fy + shiftY;
    const double dr = geometry.x + (originX + surfaceWidth - geometry.x) / fx + shiftX;
    const double db = geometry.y + (originY + surfaceHeight - geometry.y) / fy + shiftY;
    const double right = dr < clip.x + clip.width ? dr : clip.x + clip.width;
    const double bottom = db < clip.y + clip.height ? db : clip.y + clip.height;
    const double left = dx > clip.x ? dx : clip.x;
    const double top = dy > clip.y ? dy : clip.y;
    const wlr_box dest{
        presentedEdge(left),
        presentedEdge(top),
        presentedEdge(right) - presentedEdge(left),
        presentedEdge(bottom) - presentedEdge(top),
    };
    if (right <= left || bottom <= top || dest.width <= 0 || dest.height <= 0) {
      return {};
    }
    // Surface -> buffer coordinates (viewport/scale aware). The source is the exact visible part, so it never reaches
    // outside the buffer; the snapped dest stretches it by under a pixel.
    const double bx = base.width / surfaceWidth;
    const double by = base.height / surfaceHeight;
    return {
        .src = {base.x + (left - dx) * fx * bx, base.y + (top - dy) * fy * by, (right - left) * fx * bx,
                (bottom - top) * fy * by},
        .dest = dest,
    };
  }
} // namespace andromeda
