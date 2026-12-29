#pragma once

#include "core/animation.h"
#include "protocols/glass_material.h"
#include "scene/grow_motion.h"
#include "scene/surface_blur.h"
#include "util/scene_node_ref.h"

#include <memory>
#include <optional>
#include <pixman.h>
#include <vector>

struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  class AnimationLoop;
  class DskSurfaceManager;
  class Output;
  class PopupReturns;

  // The blur a client asks for under its popup.
  struct PopupGlass {
    SurfaceBlurOptions options;
    glass::Material material;
    // From the popup's origin; nullopt for its whole box.
    std::optional<std::vector<pixman_box32_t>> region;
  };

  // Draws `glass` under a popup of `width` x `height` at the origin of `tree`, as far as `motion` has grown it. `geometry`
  // is its box in surface-local coordinates; `mask` is only needed when `surface` is null.
  void drawPopupGlass(
      SurfaceBlur& blur, const PopupGlass& glass, const GrowMotion& motion, wlr_scene_tree* tree, wlr_surface* surface,
      const wlr_box& geometry, wlr_scene_buffer* mask = nullptr
  );

  // Where a popup is drawn when it is at rest. Lengths are in the coordinates of the popup's own tree, whose origin is
  // the popup's top left.
  struct PopupPlace {
    // Holds the popup's tree and outlives it: the picture of a closed popup stays here.
    wlr_scene_tree* host = nullptr;
    // The surface tree, a child of the popup's own tree.
    wlr_scene_tree* surfaces = nullptr;
    int width = 0;
    int height = 0;
    int surfaceX = 0;
    int surfaceY = 0;
    // Surface units per scene unit.
    double scale = 1.0;
    // What the popup belongs to, seen from its origin; it grows from its point nearest to that.
    double anchorX = 0.0;
    double anchorY = 0.0;
  };

  // The way in and out of a popup whose client draws no motion of its own (rulebook P10).
  class PopupMotion {
  public:
    PopupMotion() { m_grow.open(false); }
    // The popup maps. One that takes the place of a sibling still on its way out goes on from there.
    void open(PopupReturns& returns, const PopupPlace& place, bool fadeOnly);
    // Puts the surfaces where the motion has them; also after each commit while animating().
    void apply(const PopupPlace& place);
    // The popup is gone: a picture of it goes on from where it is. Call while its buffers are still there. `glass` is
    // null when none shows.
    void close(
        PopupReturns& returns, AnimationLoop& loop, DskSurfaceManager* dsk, Output* output, const PopupPlace& place,
        const PopupGlass* glass
    );
    bool tick(double nowMsec) { return m_grow.tick(nowMsec); }
    [[nodiscard]] bool animating() const { return m_grow.animating(); }
    [[nodiscard]] const GrowMotion& motion() const { return m_grow; }

  private:
    GrowMotion m_grow;
  };

  // The picture of a closed popup, kept by PopupReturns until it ended or its host went.
  class PopupReturn : public Animatable {
  public:
    PopupReturn(
        AnimationLoop& loop, DskSurfaceManager* dsk, Output* output, const PopupPlace& place, const GrowMotion& motion,
        const PopupGlass* glass
    );
    ~PopupReturn() override;
    PopupReturn(const PopupReturn&) = delete;
    PopupReturn& operator=(const PopupReturn&) = delete;

    // Whether a popup in `host` at `box` (host coordinates) covers this picture.
    [[nodiscard]] bool coveredBy(const wlr_scene_tree* host, const wlr_box& box) const;
    // Hides the picture for good; a new popup goes on with its motion.
    GrowMotion take();

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override { return m_tree != nullptr && m_motion.animating(); }
    [[nodiscard]] bool animatesOn(const Output* output) const override { return output == m_output; }

  private:
    void apply();

    // A buffer with its place from the popup's origin and its clip, both at rest.
    struct Picture {
      SceneNodeRef<wlr_scene_buffer> node;
      wlr_box box;
      float opacity;
      std::vector<pixman_box32_t> clip;
    };

    AnimationLoop& m_loop;
    Output* m_output;
    wlr_scene_tree* m_host;
    SceneNodeRef<wlr_scene_tree> m_tree;
    GrowMotion m_motion;
    int m_width;
    int m_height;
    std::vector<Picture> m_pictures;
    SurfaceBlur m_blur;
    std::optional<PopupGlass> m_glass;
    // The popup's own surface, whose alpha can shape the glass.
    wlr_scene_buffer* m_mask = nullptr;
  };

  // The pictures of closed popups that have not faded yet.
  class PopupReturns {
  public:
    PopupReturns() = default;
    PopupReturns(const PopupReturns&) = delete;
    PopupReturns& operator=(const PopupReturns&) = delete;

    // Keeps the picture of a closed popup until it has faded.
    void show(std::unique_ptr<PopupReturn> picture);
    // Ends the pictures a new popup in `host` at `box` covers; the motion of the last one, for the popup to go on with.
    [[nodiscard]] std::optional<GrowMotion> take(const wlr_scene_tree* host, const wlr_box& box);
    // Frees the finished ones.
    void reap();
    void removeOutput(const Output* output);
    void clear() { m_pictures.clear(); }

  private:
    // unique_ptr because the animation loop holds raw pointers to these: a vector of
    // values would move them out from under it on reallocation.
    std::vector<std::unique_ptr<PopupReturn>> m_pictures;
  };

} // namespace andromeda
