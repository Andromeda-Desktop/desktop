#pragma once

extern "C" {
#include <andromedafx/types/fx/clipped_region.h>
#include <wlr/util/box.h>
}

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
    wlr_fbox dest;
  };

  // Map a surface of the view's subsurface tree through an animated presentation. `content` is the box the view is drawn
  // at and `clip` its visible part (surface coordinates). The surface sits at `originX`, `originY` in root surface
  // coordinates and scales about the geometry origin by content / geometry, so the root and its subsurfaces stay
  // together; `base` is its buffer source box (client viewport and scale). A scene clip cannot do this: it crops 1:1
  // and caps at the committed surface size. Empty boxes when nothing of the surface is visible.
  [[nodiscard]] constexpr PresentedPiece presentedPiece(
      const wlr_fbox& base, const wlr_box& geometry, const wlr_box& content, const wlr_box& clip, double originX,
      double originY, int surfaceWidth, int surfaceHeight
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
    // The whole surface, presented.
    const double dx = geometry.x + (originX - geometry.x) / fx;
    const double dy = geometry.y + (originY - geometry.y) / fy;
    const double right = dx + surfaceWidth / fx < clip.x + clip.width ? dx + surfaceWidth / fx : clip.x + clip.width;
    const double bottom = dy + surfaceHeight / fy < clip.y + clip.height ? dy + surfaceHeight / fy : clip.y + clip.height;
    const wlr_fbox dest{
        dx > clip.x ? dx : clip.x,
        dy > clip.y ? dy : clip.y,
        right - (dx > clip.x ? dx : clip.x),
        bottom - (dy > clip.y ? dy : clip.y),
    };
    if (dest.width <= 0 || dest.height <= 0) {
      return {};
    }
    // Surface -> buffer coordinates (viewport/scale aware).
    const double bx = base.width / surfaceWidth;
    const double by = base.height / surfaceHeight;
    return {
        .src = {base.x + (dest.x - dx) * fx * bx, base.y + (dest.y - dy) * fy * by, dest.width * fx * bx,
                dest.height * fy * by},
        .dest = dest,
    };
  }
} // namespace andromeda
