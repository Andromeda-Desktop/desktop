#pragma once

#include "util/chrome_hiding.h"
#include "bar/center_island_space.h"

#include "bar/bar_settings.h"
#include "config/config_service.h"
#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/core/render_styles.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/bar/bar_drop_target.h"
#include "shell/bar/widget.h"
#include "shell/chrome_transition.h"
#include "shell/panel/attached_panel_context.h"
#include "shell/bar/bar_ink.h"
#include "shell/bar/bar_scrim.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

class Box;
class DskSurfaceClient;
class DskTrackerClient;
class Flex;
class Node;

struct BarCapsuleRun {
  Node* shell = nullptr;
  Box* bg = nullptr;
  Flex* container = nullptr;
  Node* content = nullptr;
  WidgetBarCapsuleSpec spec{};
  float contentScale = 1.0F;
  // Capsule geometry can exist without a painted fill or border.
  bool hasPaintedCapsuleBackground = false;
  std::vector<Widget*> widgets;
  // Hover highlight overlays, parallel to `widgets` for group runs; one shared box for single runs.
  std::vector<Box*> hoverBoxes;
  bool accordion = false;
  // Hover time in milliseconds before unfolding starts (expand only; collapse is immediate).
  float accordionDelayMs = 0.0F;
  // Pending delayed expand; cancelled when the pointer leaves, the state resolves, or the run dies.
  Timer accordionDelayTimer;
  // Clips accordion members to the reveal window (inside the capsule padding).
  Node* accordionClip = nullptr;
  BarAccordionDirection accordionDirection = BarAccordionDirection::End;
  // Index into `widgets` (visual order) of the always-visible member (config members[0]).
  std::size_t accordionVisibleIndex = 0;
  bool accordionExpanded = false;
  float accordionProgress = 0.0F; // 0 = collapsed, 1 = fully expanded
  AnimationManager::Id accordionAnimId = 0;
};

struct BarInstance {
  std::uint32_t outputName = 0;
  wl_output* output = nullptr;
  std::int32_t scale = 1;
  std::int32_t outputLogicalX = 0;
  std::int32_t outputLogicalY = 0;
  std::int32_t outputLogicalWidth = 0;
  std::int32_t outputLogicalHeight = 0;
  std::size_t barIndex = 0;
  BarConfig barConfig;
  std::unique_ptr<LayerSurface> surface;
  // Drag on the end island opens the control center under the finger (top islands bar with dsk_surface_v1). Declared
  // after `surface`: it is destroyed first. Shared so an opening panel can hold it weakly.
  std::shared_ptr<DskTrackerClient> sheetTracker;
  std::array<float, 4> sheetTrackerRect{};
  // Files dropped on the Shelf widget; destroyed before `surface`.
  std::unique_ptr<BarDropTarget> shelfDrop;
  // Liquid glass on the islands (dsk_surface_v1 v5); destroyed before `surface`.
  DskSurfaceClient* dsk = nullptr; // surface's own, taken when the bar first needs it
  // sceneRoot must be destroyed before `animations` — ~Node() calls cancelForOwner().
  AnimationManager animations;
  std::unique_ptr<Node> sceneRoot;
  Node* slideRoot = nullptr;
  float slideHiddenDx = 0.0F;
  float slideHiddenDy = 0.0F;
  InputDispatcher inputDispatcher;
  // Gestures for the parts of the bar no widget covers. The sink is never mounted in the scene; it
  // is used only for its scroll-detent accumulator, so dead-zone scrolling quantizes like a widget.
  noctalia::bar::WidgetActionBindings deadZoneBindings;
  InputArea deadZoneAxisSink;
  float hideOpacity = 1.0F;
  // The auto-hide slide runs as a dsk Translate spring in the compositor (slideRoot stays at 0); `compositorSliding`
  // while that spring runs: the glass stays shown and an attached panel waits.
  bool compositorSlide = false;
  bool compositorSliding = false;
  AnimationManager::Id slideAnimId = 0;
  bool compositorTint = false; // the compositor draws the island tint (dsk v9); islands paint no fill
  // dsk v32: the islands are glass of the bar role, all in the one ink the compositor picks.
  bool roleGlass = false;
  GlassInk glassInk;
  // Full-width bar (dsk v21 backdrop probe): ink from the luminance under the bar, unset until measured. The body's tone
  // and a bare bar's scrim follow it.
  std::optional<BarInk> ink;
  bool inkBound = false; // the surface's luminance callback is set
  Box* scrim = nullptr;
  // A bare bar over a mixed wallpaper (bar_frost.h): what was measured under it, and the veil as it is drawn.
  std::optional<std::pair<float, float>> backdropRange;
  Box* frost = nullptr;
  float veil = 0.0F;
  float veilGoal = 0.0F;
  AnimationManager::Id veilId = 0;
  // dsk v10: one glass shape per island; the compositor draws its blur, rim and tint, so no blur region is sent.
  std::vector<std::unique_ptr<DskShapeClient>> islandShapes;
  std::vector<DskSurfaceClient::Value> islandShapeClips; // last clip sent per shape
  std::vector<float> islandShapeRadii;                   // last radius sent per shape
  std::vector<float> islandShapeOpacities;               // last opacity sent per shape
  // dsk v17: last content region sent (the island rects; nullopt = none, the whole bar draws).
  std::optional<std::vector<DskSurfaceClient::Value>> contentRects;
  // bar-hide/toggle IPC on non-autohide bars: release compositor exclusive zone until bar-show (v4 isVisible=false).
  bool ipcLayoutReleased = false;
  // One sliding part of a bar that hides: an island lane (start 0, center 1, end 2), or the whole bar in pieces[0].
  struct HidingPiece {
    // Where it rests when shown, in surface coordinates.
    shell::ChromeRect rest;
    bool covered = false;
    bool wanted = true;
    float shown = 1.0F;
    AnimationManager::Id anim = 0;
  };
  std::array<HidingPiece, 3> pieces{};
  shell::ChromeLook look;
  // The surface of the clock in the center of this bar while the pointer is on it (LiveActivityIsland).
  wl_surface* pointerClock = nullptr;
  // Hidden by the bar-hide command or by a full-screen overlay until shown again.
  bool forcedHidden = false;
  // The keyboard is in this bar.
  bool keyboardHeld = false;
  // Look transition (shell/chrome_transition.h): this instance's record, the offset toward its own edge that it
  // arrives from and leaves to, and the wait before it arrives.
  shell::ChromeTransition::Id transitionId = 0;
  shell::ChromeOffset chromeOffset;
  Timer arrivalTimer;
  bool pointerInside = false;
  // Where a drag from any app is over the bar.
  std::optional<std::pair<float, float>> dragAt;
  float lastPointerSx = 0.0F;
  float lastPointerSy = 0.0F;
  std::size_t attachedPopupCount = 0;
  // Resting: no attached panel. Promoted: an attached panel is open (an `auto` bar sits on Overlay). Demoting: the
  // panel closed and the bar's hide or reveal still runs, so an `auto` bar stays on Overlay. Settling: that motion
  // ended; the bar drops to Top after its next frame.
  enum class AutoLayer : std::uint8_t { Resting, Promoted, Demoting, Settling };
  AutoLayer autoLayer = AutoLayer::Resting;

  // Bar background, shadow, and layout sections (start/center/end along main axis)
  Box* bg = nullptr;
  // Hairline on the inner edge of a painted bar flush with its screen edge (rulebook: every glass sheet has one).
  Box* edgeLine = nullptr;
  // Islands mode: one pill per section (start, center, end), in slideRoot coordinates.
  std::array<Box*, 3> islands{};
  // Glass recipe of each island: drop shadow below it and the top edge highlight above its fill.
  std::array<Box*, 3> islandShadows{};
  // Islands split off by island_break: a pool the layout hands to each lane's segments before its last one, in lane
  // order. islands[lane] stays the segment that holds the lane's last widgets. Shape and appearance slot of extra k is
  // islands.size() + k.
  struct ExtraIsland {
    static constexpr std::size_t kUnassigned = static_cast<std::size_t>(-1);
    Box* island = nullptr;
    Box* shadow = nullptr;
    std::size_t lane = kUnassigned;
  };
  std::vector<ExtraIsland> extraIslands;
  std::optional<RoundedRectStyle> islandShadowStyle;
  ShadowDirectionOffset islandShadowOffset{};
  std::array<float, 10> lastCenterSpaceKey{-2.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F};
  float clockWidth = 0.0F; // at rest, 0 before the island has drawn it
  float clockDrawn = 0.0F; // in this frame: wider while the clock holds a card
  float clockGrown = 0.0F; // what the clock's room has past its width at rest
  std::int32_t clockOffset = 0; // of the clock's room from the middle of the bar
  float clockMiddle = 0.0F; // of the clock in its room: a pill beside it may have its own inset in there
  std::optional<CenterIslandSpace> centerSpace;
  // The Windows taskbar's Start button, from the bar's leading edge (bar_fixed_start.h).
  float fixedStart = 0.0F;
  Box* shadow = nullptr;
  Node* shadowLeftClip = nullptr;
  Node* shadowRightClip = nullptr;
  Box* shadowLeft = nullptr;
  Box* shadowRight = nullptr;
  Node* contentClip = nullptr;
  // Unclipped layer between the bar background and contentClip; hosts the hover pills of
  // capsule-less widgets so they neither affect layout nor get clipped at section boundaries.
  Node* hoverUnderlay = nullptr;
  Node* startSlot = nullptr;
  Node* centerSlot = nullptr;
  Node* endSlot = nullptr;
  Flex* startSection = nullptr;
  Flex* centerSection = nullptr;
  Flex* endSection = nullptr;

  std::vector<std::unique_ptr<Widget>> startWidgets;
  std::vector<std::unique_ptr<Widget>> centerWidgets;
  std::vector<std::unique_ptr<Widget>> endWidgets;
  std::vector<BarCapsuleRun> startCapsuleRuns;
  std::vector<BarCapsuleRun> centerCapsuleRuns;
  std::vector<BarCapsuleRun> endCapsuleRuns;
  bool widgetsNew = false; // not updated yet: they show no content, and the keyboard's rows do not know them
  bool allWidgetsDirty = true; // bar-wide refresh/rebuild: update and lay out every widget on the next frame

  // Maps each widget's root node to its Widget so hover-change events resolve to the owning widget.
  std::unordered_map<const Node*, Widget*> widgetByRoot;
  Widget* hoverHighlightWidget = nullptr;
  // The press spring of each area, so a release continues its own press.
  std::unordered_map<const InputArea*, AnimationManager::Id> pressAnims;

  Signal<>::ScopedConnection paletteConn;
  Signal<>::ScopedConnection glassConn;
  std::optional<AttachedPanelGeometry> attachedPanelGeometry;

  // Every island: the three lane islands, then the extra ones.
  [[nodiscard]] std::size_t islandCount() const noexcept { return islands.size() + extraIslands.size(); }
  [[nodiscard]] Box* islandBox(std::size_t i) const noexcept {
    return i < islands.size() ? islands[i] : extraIslands[i - islands.size()].island;
  }
  [[nodiscard]] Box* islandShadowBox(std::size_t i) const noexcept {
    return i < islands.size() ? islandShadows[i] : extraIslands[i - islands.size()].shadow;
  }
  // The lane (start 0, center 1, end 2) an island sits in; kUnassigned for an unused extra island.
  [[nodiscard]] std::size_t islandLane(std::size_t i) const noexcept {
    return i < islands.size() ? i : extraIslands[i - islands.size()].lane;
  }
};
