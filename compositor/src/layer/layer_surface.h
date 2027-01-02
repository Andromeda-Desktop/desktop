#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/animation.h"
#include "scene/adapt_hold.h"
#include "model/layer_host.h"
#include "settings/layer_rule.h"
#include "chrome/opening_look.h"
#include "scene/node.h"
#include "scene/dsk_glass.h"
#include "scene/glass_mask.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"

#include <wayland-server-core.h>

struct wlr_layer_surface_v1;
struct wlr_scene_layer_surface_v1;
struct wlr_scene_node;
struct wlr_scene_tree;
struct wlr_scene_rect;
struct wlr_scene_border;
struct wlr_box;
struct wlr_surface;
struct wlr_xdg_popup;

namespace andromeda {

  // The shell's Alt-Tab switcher layer (shell/src/shell/switcher/window_switcher.cpp), open only while it shows.
  inline constexpr std::string_view kWindowSwitcherNamespace = "andromeda-window-switcher";

  class Output;
  struct ModelContext;

  class LayerSurface final : public SceneNode, public Animatable, public LayerHost {
  public:
    // Resolve a layer owner through subsurfaces and nested XDG popups.
    [[nodiscard]] static LayerSurface* fromSurface(wlr_surface* surface);

    LayerSurface(const ModelContext& model, wlr_layer_surface_v1* layerSurface);
    ~LayerSurface();

    LayerSurface(const LayerSurface&) = delete;
    LayerSurface& operator=(const LayerSurface&) = delete;

    [[nodiscard]] wlr_layer_surface_v1* layerSurface() const { return m_layerSurface; }
    [[nodiscard]] wlr_scene_layer_surface_v1* scene() const override { return m_scene; }
    [[nodiscard]] wlr_scene_tree* popupTree() const { return m_popupTree; }
    [[nodiscard]] bool mapped() const { return m_mapped; }
    // "sandbox_engine/app_id" of a sandboxed client that needs the user's answer, else empty.
    // A sandboxed app's surface gets no configure, so it cannot map, until the user allows layer-shell for the app.
    [[nodiscard]] bool awaitingAccess() const { return m_access == Access::Awaiting; }
    [[nodiscard]] const std::string& sandboxApp() const { return m_sandboxApp; }
    void setSandboxApp(std::string app) { m_sandboxApp = std::move(app); }
    void awaitAccess() { m_access = Access::Awaiting; }
    void grantAccess();
    [[nodiscard]] bool exclusiveKeyboard() const;
    [[nodiscard]] bool acceptsKeyboard() const override;
    [[nodiscard]] bool hasKeyboardFocus() const;
    // Status surfaces (bars, island, OSD, notification toasts) stay above the other surfaces of their layer, so a panel
    // that opens later never covers a banner. A cover (the screenshot freeze, the alert flash) stays above status
    // surfaces: it takes the whole screen.
    enum class Stacking : std::uint8_t { Normal, Status, Cover };
    [[nodiscard]] Stacking stacking() const;
    // A mapped cover on the bottom layer: the widget editor. While one is there the desktop shows alone.
    [[nodiscard]] bool arrangesDesktop() const;
    // A widget of the shell on the bottom layer. While the desktop is arranged it lies in the tree of the editor, over the
    // blur cache: its glass samples the cache there, and a widget that moves leaves the cache as it is.
    [[nodiscard]] bool desktopWidget() const;
    // The tree of `out` this surface is drawn in on `layer`.
    [[nodiscard]] wlr_scene_tree* homeTree(const Output& out, uint32_t layer) const;
    // Moves the surface to the top of its homeTree.
    void returnHome();
    [[nodiscard]] bool statusSurface() const { return stacking() == Stacking::Status; }
    // The lowest node raised so far in each tree.
    using RaisedStack = std::unordered_map<const wlr_scene_tree*, wlr_scene_node*>;
    // Raises this surface to the top of its layer, under the ones raised before it. In place already, it draws nothing.
    void raiseUnder(RaisedStack& raised);
    // A capture still draws its overlay over the held picture: the surface and its popups stay in `tree`, a tree at
    // the origin of `output`, until lower(), also while the output is being removed.
    void lift(Output& output, wlr_scene_tree* tree);
    void lower();
    [[nodiscard]] SurfaceBlurOptions blurOptions() const;
    [[nodiscard]] bool blurActive() const { return m_blur.active(); }
    // Reads a finished backdrop sample of the liquid blur and moves the density toward it. Returns the ms until it needs
    // a new poll (a GPU sample pending), or 0.
    int pollBackdrop();
    // Moves the density toward the tone of the last backdrop sample.
    // Sends the density target to the client and draws the tint at the current density; `glides` asks for a frame.
    void densityChanged(bool glides);
    // dsk_surface_v1.backdrop_luminance (v21) when the probe is on and adapt::due lets the last measurement go. It goes
    // by the backdrop alone: a value kept from the last visit to a workspace could be that of another wallpaper. Sends
    // backdrop_range (v42) before it. Returns the ms until a value that waits needs another look, or 0.
    int sendLuminance();
    // Sends the density to the blur nodes as a backdrop pre-mix toward the tint.
    void applyDensity();
    [[nodiscard]] SurfaceBlurOptions popupBlurOptions() const override;
    // The ext-background-effect blur region a client set on `surface` (one of its popups), or null.
    [[nodiscard]] const pixman_region32_t* clientBlurRegion(wlr_surface* surface) const override;

    void focus();
    // A grabbing xdg_popup of this layer mapped. wlroots routes the grab's keys to the seat's focused surface and
    // never moves focus itself, so an on-demand layer that does not hold the keyboard yet takes it here.
    void focusForPopupGrab() override;
    void unconstrainPopup(wlr_xdg_popup* popup) override;
    // Push the owning output's scale to every surface of this layer surface
    // (fractional-scale + preferred buffer scale, popups included).
    void notifyOutputScale();
    [[nodiscard]] Output* output() const override;
    // Opaque windows cover all of a background or bottom surface. A surface above the windows never counts as covered,
    // nor does one that shows nothing by itself (an empty visible region, a fade): it needs its frames to come back.
    [[nodiscard]] bool coveredByWindows() const;
    [[nodiscard]] const RoleInks& inks() const override { return m_inks; }

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    [[nodiscard]] bool animatesOn(const Output* output) const override;

  private:
    friend class Server;

    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onNewPopup(wl_listener* listener, void* data);
    static void onSceneUpdate(wl_listener* listener, void* data);
    static void onSceneDestroy(wl_listener* listener, void* data);

    void handleMap();
    void handleUnmap();
    void handleCommit();
    void handleDestroy();
    void handleNewPopup(void* data);
    void reparentToLayer(Output* out, uint32_t layer);
    void syncPopupTree();
    // Tell an open overview to re-resolve this output's mirrored background stack.
    void notifyDesktopStack();
    void applyBackgroundOpaqueRegion();
    void applyVisibleRegion();
    void updateBlur();
    // Reads the role glass `state` (may be null) declares into m_inks and m_role.
    void syncInks(DskSurfaceManager::State* state);
    // Looks at what the output shows behind the surface-local `box`, where glass opens.
    void lookBehind(OpeningLook& look, wlr_box box);
    // Decides the inks from the last backdrop samples. Returns the ms until a held flip needs another look, or 0.
    int measureInks(bool sampled);
    // Draws the inks as they stand, sends the client what changed, and asks for a frame while one still turns.
    void applyInks();
    void applyConfig();
    void refreshStartupRuleEffects();
    void applyFadeAlpha();
    // Applies dsk_surface_v1 translate, scale, clip and radius to the surface tree.
    void applySurfaceMotion();
    [[nodiscard]] bool showsOnOutput(double opacity) const;
    void applyStroke(wlr_scene_tree* tree, const wlr_box* clip, int radius);
    [[nodiscard]] wlr_scene_tree* surfaceTree() const;
    void beginCloseAnimation(wlr_scene_tree* tree);

    const ModelContext& m_model;
    wlr_layer_surface_v1* m_layerSurface = nullptr;
    wlr_scene_layer_surface_v1* m_scene = nullptr;
    wlr_scene_tree* m_popupTree = nullptr;
    // Where lower() puts it back; null while it is in its own layer.
    Output* m_liftedOn = nullptr;
    SurfaceBlur m_blur;
    GlassMask m_glassMask;
    // Blur nodes for the 2nd and later shapes of a client blur region (bar islands in one surface).
    std::vector<SurfaceBlur> m_shapeBlurs;
    // The surface's dsk_surface_v1 glass; shapes without their own material take it.
    DskGlass m_glass;
    float m_backdropLuminance = kUnmeasuredBackdrop; // the last probe sample, 0 to 1
    adapt::BareStream m_luminance; // backdrop_luminance; reset when the probe turns off
    std::pair<float, float> m_backdropRange{kUnmeasuredBackdrop, kUnmeasuredBackdrop}; // darkest and brightest sample
    adapt::RangeStream m_range; // backdrop_range; reset with m_luminance
    // Per blur node (m_blur, then m_shapeBlurs): the last backdrop sample and the node's area in px; m_backdropLuminance
    // is their area-weighted mean for the surface shadow and legacy probe.
    std::vector<std::optional<fx_backdrop_luminance>> m_nodeLuminance;
    std::vector<int> m_nodeArea;
    std::vector<uint64_t> m_nodeShape; // the identity of the dsk shape each node samples for
    // Per blur node (m_blur, then m_shapeBlurs) material from dsk_shape_v1 (v10); empty = the surface material.
    struct ShapeMaterial {
      uint64_t identity = 0;
      // The blur node that draws the shape: its own, or its merge leader's.
      std::size_t node = 0;
      DskGlass glass;
      std::optional<RoleGlass> role;
      std::optional<GlassLook> look;
      float opacity = 1.0F;
      bool solo = false;
    };
    std::vector<ShapeMaterial> m_shapeMaterials;
    // Role glass (v32): the surface's own, and the inks of all of it.
    std::optional<RoleGlass> m_role;
    RoleInks m_inks;
    std::optional<DskSurfaceManager::AnnouncedGlass> m_announced;
    wlr_box m_opening{}; // RolePieces::opening of the last sync
    OpeningLook m_look;
    OpeningLook m_arrival; // behind the place where hidden glass comes back to
    std::string m_inksRecalled; // the workspace whose inks the running slide already took
    bool m_inksRest = false; // measureInks() has nothing to add until a new sample, updateBlur() or a motion
    std::string m_inksSampledOn; // the workspace active at the last sample, cleared at a slide's first frame
    // Per m_shapeBlurs entry: its shape's opacity, multiplied into the fade alpha.
    std::vector<float> m_shapeBlurOpacity;
    // m_blur's shape opacity when it draws shapes[0], else 1.
    float m_blurOpacity = 1.0F;
    // Raises the tint over a same-tone backdrop; rises only while mapped.
    GlassDensity m_density;
    // The last backdrop range (darkest, brightest) sampled while the surface's dsk motion ran; applied at settle.
    std::optional<std::pair<float, float>> m_heldDensitySample;
    // Surface opacity (layer fade x dsk opacity): the whole glass (tint, rim, lens) fades with its surface.
    float m_glassAlpha = 1.0F;
    float m_blurFade = 1.0F;
    SurfaceShadow m_shadow; // dsk_surface_v1 elevation
    float m_shadowOpacity = 1.0F; // the surface's dsk Opacity, 0 to 1, applied to m_shadow
    std::vector<std::unique_ptr<SurfaceShadow>> m_shapeShadows; // dsk_shape_v1 elevation, one per shape
    // dsk_surface_v1 stroke: the hairline the client border cannot draw while the clip cuts the client's sheet edge.
    wlr_scene_border* m_stroke = nullptr;
    std::vector<wlr_scene_rect*> m_shapeFills; // dsk_shape_v1 flat shapes (fill alpha > 0), reused per frame
    float m_surfaceAlpha = 1.0F;
    ResolvedLayerRule m_rule;
    AnimatedValue m_fade{1.0};
    bool m_mapped = false;
    enum class Access { Granted, Awaiting };
    Access m_access = Access::Granted;
    std::string m_sandboxApp;

    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_commit{};
    wl_listener m_destroy{};
    wl_listener m_newPopup{};
    wl_listener m_sceneUpdate{};
    wl_listener m_sceneDestroy{};
  };

} // namespace andromeda
