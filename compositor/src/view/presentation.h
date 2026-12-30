#pragma once

#include "core/animation.h"

extern "C" {
#include <wlr/util/box.h>
}

#include <array>
#include <cstdint>

struct wlr_scene_node;
struct wlr_scene_rect;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  // The size a view is currently *drawn* at, which can differ from the committed size: an unacked layout configure, a
  // resize animation, or fullscreen (a mismatched buffer is centered, not scaled). Borders, shadow, blur and output
  // clipping must read this, not the committed geometry. Holds no reference back to its View.
  class ViewPresentation {
  public:
    // Presented size
    [[nodiscard]] int width() const { return m_width; }
    [[nodiscard]] int height() const { return m_height; }
    // Adopt a size outright: map, animation end, or an interactive resize that
    // owns the size itself.
    void setSize(int width, int height);
    // Adopt a size only if it is real and no animation currently owns it.
    void track(int width, int height);

    // Size animation
    [[nodiscard]] bool animating() const { return m_animW.animating() || m_animH.animating(); }
    [[nodiscard]] const AnimatedValue& animation() const { return m_animW.animating() ? m_animW : m_animH; }
    // True when an animation is already heading exactly here, so a repeated
    // layout pass does not restart it from the current interpolated size.
    [[nodiscard]] bool targeting(int width, int height) const;
    [[nodiscard]] std::array<int, 2> targetSize() const {
      return {static_cast<int>(m_animW.target()), static_cast<int>(m_animH.target())};
    }
    // Start from the presented size, not the committed one: mid-animation
    // retargets must continue from what is on screen.
    void animateTo(int width, int height, int durationMs, const AnimationCurve& curve = AnimationCurve{});
    // Start from the presented size at `speed`, width and height in px per second.
    void settleTo(int width, int height, const SpringConfig& spring, std::array<double, 2> speed);
    // Width and height, px per second; 0 at rest.
    [[nodiscard]] std::array<double, 2> speed() const;
    void snapTo(int width, int height);
    // Advance both axes. Returns true when the presented size moved this tick,
    // which is the caller's cue to re-derive everything drawn from it.
    bool tick(double nowMsec);

    // Fullscreen
    void createBackdrop(wlr_scene_tree* parent);
    void setBackdropEnabled(bool enabled);
    // Whether a fullscreen window hides what is behind it. The backdrop shows
    // only for an opaque fullscreen window with a valid tile.
    void setFullscreenOpaque(bool opaque);
    void setBackdropBox(int x, int y, int width, int height);
    // How much higher than its place the window is shown, negative for lower: the backdrop goes on over the rest of the
    // place.
    void setBackdropShift(int up);
    // The root surface buffer of a settled fullscreen window over the opaque black backdrop draws without blending and
    // culls what is below it. Not while the window resizes or its workspace slides: those frames draw the window
    // through offscreen or transformed paths, where the culled backdrop leaves its translucent pixels over stale content.
    void syncOverBlack(wlr_scene_node* surfaceNode, bool settled);
    // Re-read the backdrop color after a config reload.
    void reloadBackdropColor();
    // Offsets centering a client buffer that does not match the output. Negative
    // for an oversized buffer, which crops it equally on both sides.
    [[nodiscard]] int offsetX() const { return m_offsetX; }
    [[nodiscard]] int offsetY() const { return m_offsetY; }
    // Follows the client's *committed* fullscreen state, never the scheduled intent: a client mid mode-change (wine)
    // would otherwise render as a stale buffer wearing fullscreen chrome.
    void updateFullscreen(
        bool fullscreen, int tileWidth, int tileHeight, wlr_scene_node* surfaceNode, const wlr_box& geometry, bool settled
    );

    // Present the buffer at the animated size. `content` and `surfaceClip` use surface coordinates. A scene clip
    // alone cannot express this, because it crops 1:1 and caps the destination at the committed surface size. A
    // `content` the size of `geometry` draws 1:1, shifted by `shiftX`, `shiftY` inside the clip; with `extend`,
    // its edge pixels repeat up to the clip edge.
    void applyCrop(
        wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& geometry, const wlr_box& content,
        const wlr_box& surfaceClip, int shiftX = 0, int shiftY = 0, bool extend = false
    ) const;
    // Undo applyCrop: real buffer size, no source box.
    void resetCrop(wlr_scene_tree* tree, wlr_surface* surface) const;

  private:
    void placeBackdrop();

    int m_width = 0;
    int m_height = 0;
    AnimatedValue m_animW;
    AnimatedValue m_animH;
    wlr_scene_rect* m_backdrop = nullptr;
    wlr_box m_backdropBox{};
    int m_backdropShift = 0;
    int m_offsetX = 0;
    int m_offsetY = 0;
    bool m_contentCentered = false;
    bool m_fullscreenSized = false;
    bool m_fullscreenOpaque = true;
  };

} // namespace andromeda
