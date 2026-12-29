#pragma once
#include "chrome/opening_look.h"
#include "chrome/popup_motion.h"
#include "core/animation.h"
#include "scene/dsk_glass.h"
#include "scene/surface_blur.h"
#include "util/scene_node_ref.h"

#include <wayland-server-core.h>

#include <list>

struct wlr_xdg_popup;
struct wlr_xdg_popup_configure;
struct wlr_scene_tree;
struct wlr_surface;

namespace andromeda {

  class Output;
  struct ModelContext;

  // A popup of this desktop's own clients draws the glass shape it declares over dsk_surface_v1, like a layer surface:
  // true rounded corners, its tint raised by the backdrop density. Other popups draw their client blur region, and the
  // compositor opens and closes them (PopupMotion).
  class Popup : public Animatable {
  public:
    // `parentTree` null: the parent's own scene tree. `captureTree` null: no window capture shows this popup.
    Popup(const ModelContext& model, wlr_xdg_popup* popup, wlr_scene_tree* parentTree, wlr_scene_tree* captureTree);
    ~Popup() override;

    // The scene tree of the window or popup that `popup` names as its parent; null when that one has none, or no longer.
    static wlr_scene_tree* parentTree(const wlr_xdg_popup* popup);
    // The scene tree of the live popup on `surface`, else null.
    static wlr_scene_tree* treeOf(const wlr_surface* surface);

    Popup(const Popup&) = delete;
    Popup& operator=(const Popup&) = delete;

    // Applies the current glass settings to every live popup (a config reload does not commit them).
    static void applyGlassToAll();
    // Samples the backdrop of the shell popups on `output`; the soonest recheck in ms, 0 for none.
    static int pollBackdrops(const Output* output);

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    [[nodiscard]] bool animatesOn(const Output* output) const override { return parentOutput() == output; }

  private:
    static void onCommit(wl_listener* listener, void* data);
    static void onReposition(wl_listener* listener, void* data);
    static void onConfigure(wl_listener* listener, void* data);
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);

    [[nodiscard]] glass::Material glassMaterial() const;
    [[nodiscard]] Output* parentOutput() const;
    // The dsk_surface_v1 state of this popup's surface when it declares a glass shape, else null.
    [[nodiscard]] const DskSurfaceManager::State* glassState() const;
    // Draws the declared shape; false when the popup declares none.
    bool updateShapeGlass(const SurfaceBlurOptions& options);
    // Draws the shape glass, else the client blur region.
    void updateGlass();
    // Reads the role glass the popup declares or announces into m_inks. Glass that opens takes the ink of the menu or
    // panel it came from, else looks at what lies behind it.
    void syncInks();
    // Sends the client the inks that changed and asks for a frame while one turns.
    void sendInks();
    [[nodiscard]] PopupGlass popupGlass() const;
    [[nodiscard]] PopupPlace place() const;
    void handleUnmap();
    int pollBackdrop();
    void densityChanged(bool glides);
    void handleCommit();
    void unconstrain();
    void handleReposition();
    void handleConfigure();
    void handleMap();
    void handleDestroy();
    void refreshWindowCapture() const;

    const ModelContext& m_model;
    wlr_xdg_popup* m_popup = nullptr;
    SurfaceBlur m_blur;
    SurfaceShadow m_shadow;
    DskGlass m_glass;
    GlassDensity m_density;
    RoleInks m_inks;
    std::optional<DskSurfaceManager::AnnouncedGlass> m_announced;
    OpeningLook m_look;
    // The tree of the toplevel or layer surface at the root of this popup's chain, this popup's own tree, which goes with
    // its parent's, and this popup's surfaces.
    SceneNodeRef<wlr_scene_tree> m_host;
    SceneNodeRef<wlr_scene_tree> m_tree;
    SceneNodeRef<wlr_scene_tree> m_surfaces;
    PopupMotion m_motion;
    // Its client animates its popups itself.
    bool m_ownClient = false;
    // Mapped by the commit under way, whose geometry is not applied yet.
    bool m_mapping = false;

    wl_listener m_commit{};
    wl_listener m_reposition{};
    wl_listener m_configure{};
    std::list<wlr_xdg_popup_configure> m_repositions;
    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_destroy{};
  };

} // namespace andromeda
