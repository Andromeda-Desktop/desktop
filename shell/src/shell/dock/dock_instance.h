#pragma once

#include "config/config_types.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "design_tokens.h"
#include "dock/dock_settings.h"
#include "motion/desk_motion.h"
#include "ui/controls/lens_track.h"
#include "shell/chrome_transition.h"
#include "dock/dock_geometry.h"
#include "render/scene/input_dispatcher.h"
#include "shell/dock/dock_items.h"
#include "dock/dock_model.h"
#include "shell/dock/dock_state.h"
#include "ui/style.h"
#include "wayland/glass_surface.h"
#include "wayland/surface.h"

#include <cstdint>
#include <functional>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

class Box;
class DskSurfaceClient;
class DskShapeClient;
class CompositorPlatform;
class ConfigService;
class Flex;
class InputArea;
class LayerSurface;
class Node;
class RenderContext;
struct wl_output;
struct wl_surface;

namespace shelf {
  class Store;
}

namespace shell::dock {

  // Auto-hide slide: no overshoot on the way out, the page spring on the way in.
  inline desk::motion::SpringConfig dockShowSpring() {
    return Style::spring(Tokens::springPage);
  }
  inline desk::motion::SpringConfig dockHideSpring() {
    return Style::spring(Tokens::springClose);
  }

  static_assert(std::is_same_v<DockVisibility::AnimId, AnimationManager::Id>);

  struct DockInstance {
    shelf::Store* shelf = nullptr;
    std::function<void()> visibilityChanged;
    std::uint32_t outputName = 0;
    wl_output* output = nullptr;
    std::int32_t scale = 1;
    // Output scale is not an integer, so a flush dock has to overlap the screen edge.
    bool fractionalScale = false;
    std::int32_t outputLogicalX = 0;
    std::int32_t outputLogicalY = 0;
    std::int32_t outputLogicalWidth = 0;
    std::int32_t outputLogicalHeight = 0;
    std::int32_t barDepth = 0; // of the bars on its edge that reserve nothing (hidingBarDepth): it stands past them
    DockSettings config;
    std::string monitorOverrideTable;
    bool pinnedOverridden = false;
    bool trashOverridden = false; // the monitor override table sets show_trash
    std::vector<std::string> lastPinnedConfig;
    std::vector<DesktopEntry> pinnedEntries;
    std::uint64_t modelSerial = 0;
    bool shelfDirty = false; // A fan refresh can wait for a captured app press; a desktop-entry change cannot.
    // Each item's main-axis place and speed before a rebuild, by app id: the next rest sync glides it on from there.
    struct GlideStart {
      float pos = 0.0F;
      float velocity = 0.0F;
    };
    std::unordered_map<std::string, GlideStart> glideFrom;
    std::uint64_t entriesVersion = 0;
    std::unique_ptr<LayerSurface> surface;
    // Liquid glass on the dock (dsk_surface_v1 v5); declared after `surface`: destroyed first.
    DskSurfaceClient* dsk = nullptr; // surface's own
    GlassInk glassInk; // dsk v32: the ink the compositor picked for the dock's glass
    // The dock glass as one dsk shape (v10): the compositor draws its blur, tint and shadow.
    std::unique_ptr<DskShapeClient> shape;
    std::array<double, 4> shapeClip{};
    float shapeOpacity = 1.0F;
    // sceneRoot must be destroyed before `animations` — ~Node() calls cancelForOwner().
    AnimationManager animations;
    std::unique_ptr<Node> sceneRoot;
    Node* slideRoot = nullptr;
    float slideHiddenDx = 0.0F;
    float slideHiddenDy = 0.0F;
    Box* shadow = nullptr;
    Box* panel = nullptr;
    InputArea* viewport = nullptr;
    Flex* row = nullptr;
    LensTrack lens;
    std::size_t lensActiveIndex = static_cast<std::size_t>(-1);
    float scrollOffset = 0.0F;
    float maxScrollOffset = 0.0F;
    // The pill at rest, and how far hover magnification grows it past each main-axis end (start, end), px.
    shell::dock::DockPanelGeometry restPanel;
    std::array<float, 2> zoomGrow{};
    InputDispatcher inputDispatcher;
    std::vector<shell::dock::DockItemView> items;
    DockSnapshot snapshot;
    std::uint64_t fanRevision = 0;
    bool pointerInside = false;
    // The surface of the bar, or of its clock, that the pointer is on, and whether it holds the dock (barPointerHoldsDock).
    wl_surface* pointerBar = nullptr;
    bool heldFromBar = false;
    float hoverPointerMain = 0.0F;
    bool hoverPointerValid = false;
    // 0 at rest, 1 fully zoomed: springs the zoom in on the first enter and out on the last leave.
    float hoverAmount = 0.0F;
    float hoverTarget = 0.0F;
    AnimationManager::Id hoverAnimId = 0;
    InputArea* launcherArea = nullptr;
    InputArea* shelfToggleArea = nullptr;
    Node* launcherIconNode = nullptr;
    float launcherRestMainPos = 0.0F;
    float launcherHoverMainOffset = 0.0F;
    float launcherVisualScale = -1.0F;
    AnimationManager::Id launcherScaleAnimId = 0;
    // Trash cell: the last cell of the row, after its own separator; built while hasTrash (show_trash with file ops).
    struct TrashCell {
      InputArea* area = nullptr;
      Node* icon = nullptr;
      // Theme icon paths {empty, full}, both or neither; neither = the glyph.
      std::array<std::string, 2> themeIcons;
      int decodeSize = 0;
      float restMainPos = 0.0F;
      float hoverMainOffset = 0.0F;
      float visualScale = -1.0F;
      AnimationManager::Id scaleAnimId = 0;
    };
    // Row separators; while the zoom spreads the icons, each stays centred in the gap between its neighbours.
    struct Separator {
      Node* node = nullptr;
      float restMainPos = 0.0F;
    };
    std::vector<Separator> separators;
    // Look transition (shell/chrome_transition.h): this instance's record, the offset toward its own edge that it
    // arrives from and leaves to, and the wait before it arrives. transitionArrival: the compositor fades it in, so
    // the scene plays no fade of its own.
    ChromeTransition::Id transitionId = 0;
    ChromeOffset chromeOffset;
    bool transitionArrival = false;
    Timer arrivalTimer;
    std::int32_t restIconSize = 0; // config.iconSize before the fit to the output (dockFitIconSize)
    bool hasTrash = false;
    bool trashFull = false;
    TrashCell trash;
    [[nodiscard]] std::size_t trashCells() const { return hasTrash ? 1U : 0U; }
    [[nodiscard]] std::size_t separatorCount() const { return (snapshot.hasSeparator() ? 1U : 0U) + trashCells(); }
    // Auto-hide: tracks visibility [0,1] driven by chromeShown.
    float hideOpacity = 1.0F;
    bool compositorSlide = false;
    bool compositorSliding = false;
    bool compositorSlideTarget = true;
    bool awaitingResizeConfigure = false;
    std::uint32_t requestedSurfaceW = 0;
    std::uint32_t requestedSurfaceH = 0;
    // The fade of a dock that was just created; multiplies the reveal of the slide.
    float arrivalOpacity = 1.0F;
    bool shown = true;
    bool keyboardHeld = false; // the keyboard is in this dock, which stays shown meanwhile
    // Aside: the Andromeda overview is open, the dock slides away on the auto-hide path and takes no input.
    // Following: an overview swipe drives hideOpacity from its rest (closed) to 0 (open).
    DockVisibility visibility;
    Signal<>::ScopedConnection paletteConn;
    Signal<>::ScopedConnection glassConn;
    bool suppressItemClick = false; // set on press-release when a hold/drag consumed the gesture
    Node* clickedItem = nullptr;    // the item cell during its click handler: a launch starts from it

    // Drag-to-reorder state.
    struct DragState {
      DragPhase phase = DragPhase::Idle; // Armed: hold timer has fired; drag begins on next motion
      bool pinned = false;         // source item is pinned (only pinned items may be reordered)
      std::size_t sourceIndex = 0; // index into snapshot.items being dragged
      std::size_t targetIndex = 0; // current intended insert position (among pinned items)
      float startMain = 0.0F;      // pointer main-axis position when press was received
      float currentMain = 0.0F;    // current pointer main-axis position
      Timer holdTimer;             // fires after hold delay to arm the drag

      [[nodiscard]] bool active() const noexcept { return phase == DragPhase::Active; }
      // The hold has fired: the press is a drag, not a click.
      [[nodiscard]] bool engaged() const noexcept { return phase == DragPhase::Armed || phase == DragPhase::Active; }
      void clearPayload() noexcept {
        pinned = false;
        sourceIndex = targetIndex = 0;
        startMain = currentMain = 0.0F;
      }
      bool apply(DragEvent event) {
        const std::optional<DragPhase> next = dragTransition(phase, event);
        if (next.has_value()) {
          phase = *next;
        }
        return next.has_value();
      }
    } drag;
  };

  struct DockInstanceDependencies {
    CompositorPlatform& platform;
    ConfigService& config;
    RenderContext& renderContext;
  };

  struct DockInstanceCallbacks {
    std::function<bool(DockInstance&)> syncModel;
    std::function<void(DockInstance&)> rebuildItems;
    std::function<void(DockInstance&)> updateVisuals;
    // The hovered input area changed (nullptr when none).
    std::function<void(DockInstance&, InputArea*)> itemHover;
  };

  // True when the items were laid out: their places, names and focus order may be new.
  [[nodiscard]] bool prepareFrame(
      DockInstance& instance, DockInstanceDependencies deps, const DockInstanceCallbacks& callbacks, bool needsUpdate,
      bool needsLayout
  );
  void buildScene(DockInstance& instance, DockInstanceDependencies deps, const DockInstanceCallbacks& callbacks);
  void resizeSurface(DockInstance& instance, const DockSettings& cfg, const ShadowStyle&shadowConfig);
  void applyPanelPalette(DockInstance& instance, const DockSettings& cfg);
  void syncDockSlideLayerTransform(DockInstance& instance, const DockSettings& cfg);
  void applyDockCompositorBlur(DockInstance& instance, const DockSettings& cfg);
  // Grows the pill, its glass, viewport and input region `start` and `end` px past its rest ends on the main axis.
  void applyDockZoomGrow(DockInstance& instance, const DockSettings& cfg, float start, float end);
  // Slides the dock toward `target` (0 hidden, 1 shown); a running slide keeps its velocity. The value stays in 0..1.
  void animateDockHide(DockInstance& instance, bool visible);
  void startHideFadeOut(DockInstance& instance);
  // Fades the dock with an overview swipe's finger progress (0 closed, 1 open) instead of its own spring.
  void followOverviewGesture(DockInstance& instance, float progress);
  void revealAutoHideDock(DockInstance& instance);
  // Slides the dock away while the overview is open, whatever its auto-hide mode, and back when it closes.
  void setOverviewSteppedAside(DockInstance& instance, bool aside);

  [[nodiscard]] ChromeRect
  dockRestPanelRect(const DockInstance& instance, const ShadowStyle&shadowConfig);
  [[nodiscard]] bool dockShouldShow(
      const DockInstance& instance, const CompositorPlatform& platform,
      const ShadowStyle&shadowConfig, bool held
  );

} // namespace shell::dock
