#pragma once

#include <array>
#include <cstdint>

struct wlr_output_layout;
struct wlr_scene;
struct wlr_scene_output_layout;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace andromeda {

  // The scene's top-level trees and their stacking order, bottom to top in the order of create(). Global stacking keeps
  // scratchpads above normal windows and below drag, panels, fullscreen, overlays, and lock; the focused one rises above
  // a fullscreen window on its output. Per-output layer trees keep normal windows below panels.
  class SceneLayers {
  public:
    SceneLayers() = default;
    SceneLayers(const SceneLayers&) = delete;
    SceneLayers& operator=(const SceneLayers&) = delete;

    // `layout` positions the scene's outputs and sizes the backdrop and the lock blank. The trees go with the scene.
    void create(wlr_scene& scene, wlr_output_layout& layout);

    [[nodiscard]] wlr_scene* scene() const { return m_scene; }
    [[nodiscard]] wlr_scene_output_layout* sceneLayout() const { return m_sceneLayout; }

    [[nodiscard]] wlr_scene_rect* backdrop() const { return m_backdrop; }
    // The tree of a layer-shell layer; an unknown layer gets the top one.
    [[nodiscard]] wlr_scene_tree* shellLayer(uint32_t layer) const;
    // Holds each output's wallpaper blur cache, above the background and bottom layers it caches.
    [[nodiscard]] wlr_scene_tree* blurCache() const { return m_blurCache; }
    // Bottom-layer surfaces that cover the desktop (widget editing): over the blur cache, so their glass samples it and
    // their own frames leave it as it is, and under the windows like the rest of their layer.
    [[nodiscard]] wlr_scene_tree* desktopCover() const { return m_desktopCover; }
    // Popups of what lies on the background and bottom layers: above bars and docks, which would cover their rows.
    [[nodiscard]] wlr_scene_tree* desktopPopups() const { return m_desktopPopups; }
    // Blurs that sample the cache sit above it: the cache redraws at its own place in the frame.
    [[nodiscard]] wlr_scene_tree* overviewBlur() const { return m_overviewBlur; }
    [[nodiscard]] wlr_scene_tree* windows() const { return m_windows; }
    [[nodiscard]] wlr_scene_tree* scratchpads() const { return m_scratchpads; }
    // Between windows and the drag/insert-hint tree: overview cards render here while the real window trees are disabled.
    [[nodiscard]] wlr_scene_tree* overviewCards() const { return m_overviewCards; }
    // Above xdg windows, below layer-shell top/overlay (drag/drop insert hint).
    [[nodiscard]] wlr_scene_tree* drag() const { return m_drag; }
    // Above top panels, below overlay/lock (fullscreen xdg views).
    [[nodiscard]] wlr_scene_tree* fullscreen() const { return m_fullscreen; }
    [[nodiscard]] wlr_scene_tree* raisedScratchpads() const { return m_raisedScratchpads; }
    [[nodiscard]] wlr_scene_tree* pinned() const { return m_pinned; }
    // Override-redirect X11 windows (menus, tooltips, drag icons), above every window.
    [[nodiscard]] wlr_scene_tree* xwaylandUnmanaged() const { return m_xwaylandUnmanaged; }
    [[nodiscard]] wlr_scene_tree* snapAssist() const { return m_snapAssist; }
    [[nodiscard]] wlr_scene_tree* snapFlyout() const { return m_snapFlyout; }
    // Parent for wl_data_device drag icons, moved to the cursor while a drag is active. The icon follows the pointer
    // over everything a drag can start from or drop on.
    [[nodiscard]] wlr_scene_tree* dragIcon() const { return m_dragIcon; }
    [[nodiscard]] wlr_scene_tree* imPopup() const { return m_imPopup; }
    [[nodiscard]] wlr_scene_tree* banner() const { return m_banner; }
    [[nodiscard]] wlr_scene_tree* quitConfirm() const { return m_quitConfirm; }
    [[nodiscard]] wlr_scene_tree* lock() const { return m_lock; }
    // The greeter's last frame during the login cross (output/held_frame.h), above everything but the next two.
    [[nodiscard]] wlr_scene_tree* heldFrame() const { return m_heldFrame; }
    // Above the held frame and the lock: the black screen corners (scene/screen_corners.h).
    [[nodiscard]] wlr_scene_tree* screenCorners() const { return m_screenCorners; }
    // Above everything: the held pictures of a capture still and its overlay (output/screen_freeze.h).
    [[nodiscard]] wlr_scene_tree* still() const { return m_still; }

    // While the desktop is arranged, only it shows: every tree between it and the overlay layer (windows, bars, docks)
    // draws nothing and takes no input. They keep their places, and what they reserve stays reserved.
    void setDesktopAlone(bool alone);
    [[nodiscard]] bool desktopAlone() const { return m_desktopAlone; }

    // Puts the screen corners back above a tree that was just raised to the top, and the capture still above them.
    void raiseScreenCorners() const;
    // Creates the border light layer once the scene exists, or destroys it and unregisters it from the scene.
    void setEffectLight(bool present);

    // Bring the backdrop in line with its colour and the output layout.
    void updateBackdrop() const;

    // Security boundary: the lock blank is never sized or shown later than asked. One stale frame can expose content
    // that the lock exists to hide.
    void updateLockBlank() const;
    // Covers any position an output can take, for a lock that starts before an output layout exists.
    void coverWithLockBlank() const;
    void setLockBlankEnabled(bool enabled) const;
    void hideLock() const;
    void raiseLock() const;

  private:
    static constexpr uint32_t kShellLayers = 4;

    wlr_scene* m_scene = nullptr;
    wlr_output_layout* m_layout = nullptr;
    wlr_scene_output_layout* m_sceneLayout = nullptr;
    wlr_scene_rect* m_backdrop = nullptr;
    std::array<wlr_scene_tree*, kShellLayers> m_shellLayers{};
    wlr_scene_tree* m_blurCache = nullptr;
    wlr_scene_tree* m_desktopCover = nullptr;
    wlr_scene_tree* m_desktopPopups = nullptr;
    wlr_scene_tree* m_overviewBlur = nullptr;
    wlr_scene_tree* m_windows = nullptr;
    wlr_scene_tree* m_scratchpads = nullptr;
    wlr_scene_tree* m_overviewCards = nullptr;
    wlr_scene_tree* m_drag = nullptr;
    wlr_scene_tree* m_effectLight = nullptr;
    wlr_scene_tree* m_fullscreen = nullptr;
    wlr_scene_tree* m_raisedScratchpads = nullptr;
    wlr_scene_tree* m_pinned = nullptr;
    wlr_scene_tree* m_xwaylandUnmanaged = nullptr;
    wlr_scene_tree* m_snapAssist = nullptr;
    wlr_scene_tree* m_snapFlyout = nullptr;
    wlr_scene_tree* m_dragIcon = nullptr;
    wlr_scene_tree* m_imPopup = nullptr;
    wlr_scene_tree* m_banner = nullptr;
    wlr_scene_tree* m_quitConfirm = nullptr;
    wlr_scene_tree* m_lock = nullptr;
    wlr_scene_rect* m_lockBlank = nullptr;
    wlr_scene_tree* m_heldFrame = nullptr;
    wlr_scene_tree* m_screenCorners = nullptr;
    wlr_scene_tree* m_still = nullptr;
    bool m_desktopAlone = false;
  };

} // namespace andromeda
