#pragma once
#include "core/animation.h"
#include "scene/border_rect.h"
#include "scene/surface_shadow.h"
#include "settings/effects.h"
#include "view/window_motion.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct wlr_scene_tree;

namespace andromeda {

  class AnimationLoop;
  class EffectRegistry;

  // Lets a caller other than View's own close animation drive the snapshot with its own duration/curve/style.
  struct CloseStyle {
    int durationMs = 0;
    AnimationCurve curve{.easing = Easing::EaseOutCubic};
    std::string style = "fade";
    double scale = 0.8;
    AnimationEvent event = AnimationEvent::WindowsOut;
    // Show the captured frame unchanged, without any lifecycle, until release() or the longest hold.
    bool held = false;
  };

  // The fading copies of closed windows, from capture to the end of the tick that finishes them.
  class CloseSnapshots {
  public:
    // `parking` takes the trees of a snapshot dropped during a tick; it outlives every snapshot.
    CloseSnapshots(AnimationLoop& loop, EffectRegistry& effects, wlr_scene_tree& parking);
    ~CloseSnapshots();
    CloseSnapshots(const CloseSnapshots&) = delete;
    CloseSnapshots& operator=(const CloseSnapshots&) = delete;

    // `content` is the subtree holding the copied buffers (pass `tree` when there is no separate content tree). A
    // positive `box` clips that subtree to the captured content extent. Returns kInvalidCloseSnapshot when the snapshot
    // is dropped. Without `overrides` it follows windows_out.
    [[nodiscard]] CloseSnapshotId animate(
        Output* output, wlr_scene_tree* tree, wlr_scene_tree* content, std::vector<BorderSnapshot> borders,
        const wlr_box& box, std::optional<CloseStyle> overrides = std::nullopt, ShadowSnapshot shadow = {},
        int topExtension = 0
    );
    // Place a snapshot's captured box at a canvas origin in output-root coordinates, or hide it while its workspace
    // is not showing.
    void present(CloseSnapshotId id, int canvasX, int canvasY, bool visible);
    // The snapshot moves and scales into `box` (layout coordinates) and fades as it arrives, instead of shrinking in
    // place. `speed` is the window's own when it was captured (WindowMotion::speed).
    void setTarget(CloseSnapshotId id, const wlr_box& box, const std::array<double, 4>& speed);
    // Takes the snapshot off the screen and returns what it showed; nullopt once it has finished.
    [[nodiscard]] std::optional<WindowMotion> take(CloseSnapshotId id);
    // Show a snapshot unchanged until release() or the longest hold; its lifecycle runs from there.
    void hold(CloseSnapshotId id);
    // Let a held snapshot go on; one captured held has no lifecycle and is reaped at the end of the current tick.
    void release(CloseSnapshotId id);
    // Ends a snapshot for an owner whose scene tree goes first. During an animation tick it is hidden, moved off the
    // owner's tree and reaped at the end of that tick; outside one it is freed at once.
    void drop(CloseSnapshotId id);
    // False once the snapshot has been reaped.
    [[nodiscard]] bool alive(CloseSnapshotId id) const;

    // Frees the finished ones; call after a tick, never during one.
    void reap();
    void removeFor(const Output& output);
    void clear();

  private:
    class Snapshot;
    [[nodiscard]] Snapshot* find(CloseSnapshotId id) const;

    AnimationLoop& m_loop;
    EffectRegistry& m_effects;
    wlr_scene_tree& m_parking;
    CloseSnapshotId m_nextId = 1;
    // unique_ptr because the loop holds raw pointers to these: a vector of values would move them on reallocation.
    std::vector<std::unique_ptr<Snapshot>> m_snapshots;
  };

} // namespace andromeda
