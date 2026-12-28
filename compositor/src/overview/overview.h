#pragma once

#include "core/animation.h"
#include "design_tokens.h"
#include "layout/drop_target.h"
#include "overview/app_icons.h"
#include "overview/card_pointer.h"
#include "overview/chrome.h"
#include "overview/navigation.h"
#include "overview/style.h"
#include "scene/hint_rect.h"
#include "scene/surface_blur.h"
#include "scene/surface_shadow.h"
#include "util/listener.h"
#include "util/tracked.h"
#include "view/chrome_attachment.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}

struct andromedafx_card_bake;
struct wlr_allocator;
struct wlr_output;
struct wlr_renderer;
struct wlr_scene_buffer;
struct wlr_scene_border;
struct wlr_scene_blur;
struct wlr_scene_rect;
struct wlr_scene_shadow;
struct wlr_scene_tree;
struct wlr_surface;
struct wlr_pointer;

namespace andromeda {

  enum class KeybindAction;
  class LayerSurface;
  class Output;
  class Server;
  class View;
  class Workspace;
  class WorkspaceGroup;

  // Zoomed-out view of every workspace on every output, arranged by `[overview] style` (overview/style.h). Clients
  // are never reconfigured: the real window trees are hidden and re-rendered as "cards", per-surface scene buffers
  // sharing the client textures and scaled by the scene graph. Each card moves from its desktop rect to its placement
  // rect with the open progress. The overview is also an editor (click to focus, middle-click to
  // close, drag to relocate), so it owns pointer and keyboard input while open.
  class Overview : public Animatable {
  public:
    explicit Overview(Server& server);
    ~Overview();

    Overview(const Overview&) = delete;
    Overview& operator=(const Overview&) = delete;

    // Open, opening, or zooming back in.
    [[nodiscard]] bool active() const { return m_active; }
    // 0 closed .. 1 open, as drawn this frame (gesture-driven or animating).
    [[nodiscard]] double progress() const { return m_progress; }
    // Open and not already zooming back in: pointer/keyboard edits still apply. The IPC `overview` event reports this
    // as `open`, so clients drop overview-scoped surfaces while the windows are still hidden.
    [[nodiscard]] bool interactive() const { return m_active && !m_closing; }
    // The finger's progress (0 closed, 1 open) while a swipe drives the overview; the IPC `overview` event sends it so
    // shell chrome follows the hand instead of its own spring.
    [[nodiscard]] std::optional<double> fingerProgress() const { return m_fingerProgress; }
    // True while a card shows `view` on an output, so its client must keep drawing although its real frame is hidden.
    [[nodiscard]] bool presentsLive(const View* view) const;
    // The window shows as part of a Deck card's stored picture, which any change of its look draws again.
    [[nodiscard]] bool inDeckCard(const View* view) const;

    void toggle();
    void open();
    // Zoom back into each output's active workspace, restoring normal focus.
    void close();
    // Activate `workspace` (no slide, the real trees are hidden), focus `focus`
    // so its column reveal shares the closing zoom, then restore keyboard focus
    // once the zoom lands. Null lets normal refocus choose the target.
    void closeToWorkspace(Workspace* workspace, View* focus);
    // Instant teardown with no animation (session lock, config reload, output loss).
    void forceClose();

    // 4-finger swipe. `progress` is rubber-banded by the caller, so it can sit slightly outside [0, 1] at either end.
    // `releaseVelocity` is the speed the fingers were still moving at when they left, in overview progress per second,
    // and is zero for callers that are not a gesture.
    void gestureUpdate(double progress);
    // `stop`: 0 closed, 1 open.
    void gestureEnd(int stop, double releaseVelocity = 0);
    // Stops a running open or close where it is drawn and returns that progress, for a swipe to start from.
    // `heading` (may be null) receives the state (0 closed, 1 open) the stopped motion was going to; `caught` (may be
    // null) whether a running open or close was stopped.
    [[nodiscard]] double gestureGrab(int* heading = nullptr, bool* caught = nullptr);
    [[nodiscard]] bool zoomAnimating() const { return m_zoomAnim.animating(); }

    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    // Advances the zoom and workspace-row animations; returns true while either is still running.
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    // The overview zooms every output at once; its chrome fades on its own output only.
    [[nodiscard]] bool animatesOn(const Output* output) const override;

    void onViewMapped(View* view);
    void onViewUnmapped(View* view, bool animateClose = true);
    void onViewPinnedChanged(View* view);
    void onViewFloatingChanged(View* view);
    void onViewWorkspaceChanged(View* view);
    // A dialog attached to or left `parent`: its card mirrors the dialogs over the window.
    void onViewAttachmentsChanged(View* parent);
    void onWorkspaceActivated(WorkspaceGroup* group);
    void onWorkspaceArranged(Workspace* workspace);
    void onWorkspaceInventoryChanged(WorkspaceGroup* group);
    void onFocusChanged();
    // Rebind cached selections after renderer replacement without advancing policy.
    void refreshEffectBindings();
    // Moves the deck's cards to the renderer that replaces a lost one.
    void rendererChanged(wlr_allocator* allocator, wlr_renderer* renderer);
    // Draws the deck cards that wait for a frame, on the frame of the output that shows them.
    void drawDeckFrame(const Output* output);
    // After a reload that moved only looks (colours, glass, corners, shadow shape) and refreshed the live chrome.
    void refreshLook();
    // Coalesce card geometry refreshes from view resize animation ticks. Views
    // advance before overlays, so the overview consumes the latest presented
    // size once per frame regardless of how many views resized together.
    void onViewPresentationChanged(View* view);
    void onOutputRemoved(Output* output);
    // A background- or bottom-layer surface on `output` mapped, unmapped, or changed layer: the mirrored stack has
    // to catch up while the real bottom layer is hidden.
    void onDesktopLayerChanged(Output* output);

    // Input entry points; called from Cursor/Keyboard while active.
    // `from` is the device: a touch point acts as the left button. The device that pressed owns the hold until its
    // release; the other devices' left presses, releases and motion are ignored meanwhile.
    bool handleButton(uint32_t button, bool pressed, double lx, double ly, uint32_t timeMsec, ov::HoldSource from);
    void handleMotion(double lx, double ly, uint32_t timeMsec, ov::HoldSource from);
    // Ends a held card or thumb without a drop: the card returns to its slot (Escape, touch cancel). With `from`, only
    // a hold that device owns.
    void cancelDrag(std::optional<ov::HoldSource> from = std::nullopt);
    // Whether `from` holds the left button in the overview, so its release belongs here.
    [[nodiscard]] bool held(ov::HoldSource from) const { return m_pointer.owner() == from; }
    bool handleAxisNotch(bool vertical, double direction, double lx, double ly);
    // Swipe and finger-scroll input both arrive as content-direction deltas and share one navigation lifetime; the
    // source only selects the travel distances and decides who may end the gesture. Scroll samples are combined at
    // the pointer frame.
    void beginNavigation(wlr_pointer* pointer, NavigationSource source, double lx, double ly);
    void updateNavigation(double dx, double dy, uint32_t timeMsec);
    void endNavigation(bool cancelled, uint32_t timeMsec, NavigationSource source);
    // Drop an unfinished gesture whatever its source, leaving the filmstrip to settle on the active workspace.
    void cancelNavigation();
    void handleTouchpadAxis(wlr_pointer* pointer, bool vertical, double delta, uint32_t timeMsec, double lx, double ly);
    void handleTouchpadFrame();
    // `shift`: Shift is held (Shift+arrows move the selected window to the neighbouring workspace). `ctrl`: Ctrl is held
    // (Ctrl+W closes the selected window); no other Ctrl key reaches the overview.
    bool handleFallbackKey(uint32_t keysym, bool shift = false, bool ctrl = false);
    // The selection ring shows after keyboard input and hides on pointer motion (rulebook §11).
    enum class FocusRing : std::uint8_t { Hidden, Shown };
    void setFocusRing(FocusRing ring);
    // Configured actions retain their regular handlers throughout the closing animation.
    bool handleKeybindAction(KeybindAction action);
    // Step the active workspace `delta` rows along the workspaces on `output` (null: wherever the pointer is). Returns
    // false at either end. The wheel and middle-button drag use discrete steps;
    // touchpad navigation moves the rows continuously and selects on release.
    bool selectRelativeWorkspace(int delta, Output* output);
    // The workspace row a wheel or a pan at this point moves. The row extends along its scrolling axis across the
    // whole output, because its cards may overhang the centered workspace preview.
    [[nodiscard]] Workspace* pointerScrollWorkspace(double lx, double ly);
    // How much smaller than on the desktop `workspace` shows in the overview, so a pointer pan over it moves its
    // content under the pointer. 1 when it is not shown.
    [[nodiscard]] double workspaceScale(const Workspace* workspace) const;
    [[nodiscard]] bool dragging() const { return dragCard() != nullptr || m_middlePressed; }

  private:
    static void onNavigationDeviceDestroyed(Overview* self, void* data);
    [[nodiscard]] Workspace* navigationWorkspace() const;
    OverviewNavigation m_navigation;
    Output* m_navigationOutput = nullptr;
    Ref<Workspace> m_navigationWorkspace;
    wlr_pointer* m_navigationPointer = nullptr;
    Listener m_navigationDeviceDestroy;
    NavigationSource m_navigationSource = NavigationSource::Scroll;
    bool m_navigationHorizontalWorkspaces = false;
    bool m_navigationDeck = false; // the gesture drives the Deck's row of cards, which has no strip to pan
    bool m_navigationStarted = false;
    double m_navigationStart = 0;
    double m_navigationScale = 1;
    // The strip scroll a cancelled pan returns to, where the strip rested or was heading.
    double m_navigationRest = 0;
    bool m_navigationCentered = false;
    // Finger-scroll deltas accumulated since the last pointer frame, and whether that axis reported a stop.
    double m_scrollDx = 0;
    double m_scrollDy = 0;
    bool m_scrollStopX = false;
    bool m_scrollStopY = false;
    uint32_t m_scrollTime = 0;
    struct Card;
    struct OutputState;
    enum class CardRole : std::uint8_t { Window, ThumbCopy };

    struct CardSurface {
      Card* card = nullptr;
      // The window whose surface tree holds `surface`: the card's own, or a dialog attached to it.
      View* view = nullptr;
      wlr_surface* surface = nullptr;
      wlr_scene_buffer* sourceBuffer = nullptr;
      wlr_scene_buffer* buffer = nullptr;
      int sx = 0;
      int sy = 0;
      bool isRoot = false;
      // Whether the latest walk of the card's surfaces reached `surface`. A surface that left the tree keeps its entry
      // until destroyed, and `sourceBuffer` may already be freed with its subsurface role.
      bool inTree = true;
      // Flips on each frame of the card's output; the client gets its frame callback on frames where it is true.
      bool sendFrame = false;
      timespec frameTime{}; // the frame `sendFrame` was last flipped for
      Listener commit;
      Listener destroy;
      Listener outputSample;
      Listener frameDone;
    };

    struct Card : Trackable {
      Overview* overview = nullptr;
      OutputState* owner = nullptr;
      View* view = nullptr;
      // Start value of the card's CardSurface::sendFrame; consecutive cards alternate, so their clients redraw on
      // different frames.
      std::uint8_t refreshPhase = 0;
      size_t workspaceIndex = 0; // workspace index inside the output's group
      wlr_scene_tree* tree = nullptr;
      // Parent of every `surfaces` buffer, at the card origin: the card's window and overlay slots live here, as they
      // live on the view's surface tree.
      wlr_scene_tree* surfaceTree = nullptr;
      wlr_scene_border* border = nullptr;
      wlr_scene_border* focusRing = nullptr; // keyboard selection ring, outside the border
      int borderPadding = 0; // effect padding the ring was last laid out with, scaled
      SurfaceBlur blur;
      // Scaled copy of the view's drop shadow. Its tree lives under `tree` or, for a view whose shadow the workspace
      // pools below every tile, under the output's `tileShadows`.
      wlr_scene_tree* shadowTree = nullptr;
      wlr_scene_shadow* shadow = nullptr;
      // Scaled copy of the chrome the view carries beside its borders, such as a tab bar, under `tree`.
      std::unique_ptr<ViewChromeAttachment> chrome;
      std::unique_ptr<ViewChromeAttachment> frame;
      std::vector<std::unique_ptr<CardSurface>> surfaces;
      wlr_box box{}; // content box in layout coordinates
      // Card scale against the view's presented box, its placement opacity and its cut in presented-box pixels, as the
      // latest output layout left them; layoutCard turns the cut into `clip`, card-local pixels on the snapped box.
      double scale = 1.0;
      float opacity = 1.0F;
      std::optional<ov::Insets> cut;
      std::optional<wlr_box> clip;
      // Opacity factor of the search filter: 1 for a match, kFilterMissOpacity for a miss.
      AnimatedValue filter{1.0};
      // Spaces and Task View: the window was on the shown desktop when the open or close began, so it grows from (returns
      // to) its real rect, an off-screen one from the nearest screen edge; otherwise it appears in its slot. A card made
      // later appears.
      bool grows = false;
      // A ThumbCopy draws the window a second time, in the shown workspace's thumb (Spaces, Task View); it leaves the
      // view's effects and the client's frame pacing to the window's own card.
      CardRole role = CardRole::Window;
      std::unique_ptr<Card> thumb; // the window's ThumbCopy, made when first placed
      // Deck: the card is part of a desktop card, so it has no shadow of its own and blurs its backdrop live. While the
      // desktop card is baked, `frameOutput` is the bake's output, which samples the card's surfaces; the card then
      // sits in the bake's tree and lays out at the desktop's scale.
      bool inDeck = false;
      wlr_output* frameOutput = nullptr;
      // Deck, live while the deck unfolds: the desktop's rect in the card's coordinates and its corner radius. A window
      // that reaches one of its corners rounds the same corner, as the baked card does.
      std::optional<wlr_box> deckArea;
      int deckRadius = 0;
      // Deck: the card's desktop is beyond the cards in view, so the client is not asked to draw for it.
      bool deckGated = false;
      // Placed by the Deck with its desktop in reach, as the last layout left it: its client draws (presentsLive).
      bool deckDrawn = false;
    };

    // One surface of the output's mirrored stack: a background- or bottom-layer surface copied into every workspace
    // preview. `tree` is the layer surface's own scene tree, re-resolved every layout, and the source of both the
    // mirror geometry and its color state.
    struct DesktopSurface {
      Overview* overview = nullptr;
      OutputState* state = nullptr;
      wlr_surface* surface = nullptr;
      wlr_scene_tree* tree = nullptr;
      Listener commit;
      Listener destroy;
    };

    // One mirrored surface inside one row. Every copy paces its client: the real bottom layer is hidden while the
    // overview is open, so these buffers are the only place its surfaces are sampled.
    struct DesktopMirror {
      DesktopSurface* source = nullptr;
      wlr_scene_buffer* buffer = nullptr;
      Listener outputSample;
      Listener frameDone;
    };

    // Resolved stack entry, ordered bottom to top.
    struct DesktopEntry {
      wlr_surface* surface = nullptr;
      wlr_scene_tree* tree = nullptr;
    };

    // One workspace row's backdrop: the flat fill, plus one mirror per stack surface drawn over it when
    // `[overview] workspace_wallpaper` is on. The fill is what an output with an empty stack shows.
    struct WorkspaceBackground {
      wlr_scene_tree* tree = nullptr;
      wlr_scene_rect* fill = nullptr;
      std::vector<std::unique_ptr<DesktopMirror>> mirrors;
    };

    // Where one workspace shows at the current progress: its card in layout coordinates and the map from its
    // output-local desktop into the overview. The chosen workspace of Spaces and Task View maps into the main area.
    struct WorkspaceView {
      wlr_box box{};
      wlr_box flat{}; // Deck: the card as if it faced the viewer, where its name and empty badge sit
      ov::Fit fit{};
      ov::CardKind kind = ov::CardKind::Frame;
      bool shown = false;
      float opacity = 1.0F; // a reflow crossfade's factor
      ov::Rect placed;      // the settled card, local
      ov::Rect rect;        // the card as drawn this frame, local
      // Grid: a desktop other than the one the screen shows appears in its slot instead of growing from the screen.
      bool appears = false;
      double radius = Tokens::radiusR20; // a Frame's corner once the overview is open
    };

    // Deck: one workspace's card, drawn once into an offscreen buffer and shown by a perspective node that only moves.
    // `tree` holds the workspace's background and window cards at `region`, a place no real output covers. A slot
    // with no workspace is a spare: its buffer stays allocated for the next card that comes into view. A ghost is the
    // card of a desktop that left the view or the inventory: it holds its last image and pose until its fade ends.
    // While the chosen card unfolds (`live`) its content is laid out live in the output tree and the node draws only
    // the card's frame over it; the bake renders once the deck has settled.
    struct DeckSlot {
      static constexpr size_t kSpare = static_cast<size_t>(-1);
      static constexpr size_t kGhost = static_cast<size_t>(-2);
      Overview* overview = nullptr;
      OutputState* owner = nullptr;
      size_t workspace = kSpare;
      const void* key = nullptr; // the workspace the slot draws, or the index standing in for it with no group
      bool live = false;
      bool shown = false; // `face` was posed by the last layout
      wlr_scene_buffer_perspective pose{};
      float poseOpacity = 0.0F;
      double poseDistance = 0.0;
      size_t index = 0; // place in the bake plane
      wlr_scene_tree* tree = nullptr;
      andromedafx_card_bake* bake = nullptr;
      wlr_scene_buffer* face = nullptr;
      wlr_box region{};
      float scale = 0.0F;
      bool ready = false; // `face` holds a baked buffer for the current region and scale
      // Close snapshots in `tree`: they go with the slot's desktop, never into the next one's card.
      std::vector<CloseSnapshotId> closing;
      Listener baked;
      Listener frameDue;
    };

    // Deck: a drawn card as the pointer sees it. `card.inverseHomography` maps layout coordinates onto the unit card;
    // `radius` is the card's corner radius in card pixels.
    struct DeckPick {
      ov::DeckCard card;
      double radius = 0.0;
    };

    // A point on a drawn Deck card: the desktop it shows and the point's place on that desktop, output-local.
    struct DeckHit {
      size_t workspace = 0;
      ov::Point local;
    };

    struct OutputState {
      Output* output = nullptr;
      // Refreshed by every layoutOutput. `usableBox` is the output minus the layer-shell exclusive zones: panels of
      // the top and overlay layers draw over the overview, so on-output is not on-screen for anything readable.
      wlr_box outputBox{};
      wlr_box usableBox{};
      std::vector<WorkspaceView> workspaceViews;
      // Spaces and Task View: the chosen workspace's windows fill this area instead of its card.
      std::optional<wlr_box> mainBox;
      ov::Fit mainFit{};
      size_t mainWorkspace = 0;
      // Cards step along x (thumb rows, a horizontal strip) rather than y.
      float thumbAlpha = 0.0F; // visibility of this output's workspace previews
      bool cardsHorizontal = false;
      // The settled placement, recomputed only when its input, the chosen row or the style changes, so an open or
      // close in flight only interpolates. `placeOf[k]` is card k's entry, or null; `thumbOf[k]` its ThumbCopy's.
      ov::Input placedInput;
      ov::Placement placement;
      std::vector<const ov::WindowPlace*> placeOf;
      std::vector<const ov::WindowPlace*> thumbOf;
      ov::Style placedStyle = ov::Style::Spaces;
      double placedRow = 0;
      bool placed = false;
      // What the placement is made of: the style, each workspace's arrangement and its windows. Only a change here (a
      // window opening, closing or minimizing, a workspace added or removed, a style reload) reflows the overview;
      // rows scrolling and windows moving under their own layout springs do not.
      std::vector<uintptr_t> structure;
      // Per-tick scratch, kept for its capacity.
      std::vector<uintptr_t> nextStructure;
      std::vector<DesktopEntry> resolvedDesktop;
      wlr_scene_tree* tree = nullptr;
      // Engaged while the overview background blur is configured.
      std::optional<SurfaceBlur> backgroundBlur;
      wlr_scene_rect* backgroundTint = nullptr;
      // Card shadows the real scene draws below every tile, above the workspace backgrounds and below every card.
      wlr_scene_tree* tileShadows = nullptr;
      std::vector<WorkspaceBackground> workspaceBackgrounds;
      // Spaces: the current workspace's frame under its windows (wallpaper mirror and glass tint); hidden otherwise.
      WorkspaceBackground frame;
      // The frame's shadow (below it) and its edge hairline (in a tree at the frame origin, above its wallpaper).
      wlr_scene_tree* frameShadowTree = nullptr;
      SurfaceShadow frameShadow;
      wlr_scene_border* frameRim = nullptr;
      std::vector<std::unique_ptr<Card>> cards;
      // Deck: the bake trees' parent, unclipped and above no real output, and the slots of the cards in view.
      wlr_scene_tree* deckTree = nullptr;
      std::vector<std::unique_ptr<DeckSlot>> deck;
      // The cards drawn this frame, nearest first: what a pointer point is tested against.
      std::vector<DeckPick> deckPicks;
      // The selected window's ring on the centre card: a quad with no content, shown only while the ring does.
      wlr_scene_buffer* deckSelection = nullptr;
      // The new-desktop card's pose this frame; the chrome draws it.
      std::optional<ov::ChromePlusCard> plusCard;
      // The pose the card was last drawn in, and while it fades out after it left the view.
      std::optional<ov::ChromePlusCard> plusLast;
      std::optional<ov::ChromePlusCard> plusGhost;
      std::vector<std::unique_ptr<DesktopSurface>> desktop;
      // Names, filter field, hint, + target and title capsules, above every card.
      std::unique_ptr<ov::Chrome> chrome;
      // The chosen workspace, fractional while it moves: 1.5 sits halfway between workspaces 1 and 2. Strip scrolls
      // its rows by it, Spaces and Task View morph between neighbours. Wheel steps, keyboard moves and touchpad
      // releases all animate this one value; a gesture in flight snaps it to follow the fingers.
      AnimatedValue rowScroll;
      // The move rowScroll animates; placement reads it only while rowScroll animates.
      ov::RowJump rowJump;
      // A reduced-motion row move snapped rowScroll: the next layout crossfades what it moved.
      bool rowJumped = false;
      size_t activeWorkspaceIndex = 0;
      // Grid: the enlarged desktop and how far each one is enlarged (0 its slot, 1 the large rect); one shrinks while the
      // next grows. Keys and pointers to workspaces are compared, never dereferenced; pruneGrid drops a removed one.
      const Workspace* gridTarget = nullptr;
      std::unordered_map<const Workspace*, AnimatedValue> gridLifts;
      AnimatedValue gridDimLevel{0.0}; // the dim over the other desktops, steady while the enlarged one changes
      // Above every other card: the dim, then the desktops that are enlarged or grow from the screen (`gridNodes`,
      // bottom to top). Their nodes go back to `tree` when they rest in their slots.
      wlr_scene_tree* gridTree = nullptr;
      wlr_scene_rect* gridDim = nullptr;
      std::vector<wlr_scene_node*> gridNodes;
      // Grid: the desktop the screen shows at the open, or returns to at the close (classifyEntrance).
      const Workspace* entrance = nullptr;
    };

    static void onCardSurfaceCommit(CardSurface* entry, void* data);
    static void onCardSurfaceDestroy(CardSurface* entry, void* data);
    static void onCardBufferOutputSample(CardSurface* entry, void* data);
    static void onCardBufferFrameDone(CardSurface* entry, void* data);
    // One walk over a card's surfaces, for one window of it, offset from the card window's root surface.
    struct CardWalk {
      Card* card = nullptr;
      View* view = nullptr;
      int dx = 0;
      int dy = 0;
    };
    // The card window's surfaces, then those of every dialog attached to it at their offset over the window.
    static void forEachCardSurface(Card* card, void (*visit)(wlr_surface*, int, int, void*));
    static void addCardSurface(wlr_surface* surface, int sx, int sy, void* data);
    static void syncCardSurface(wlr_surface* surface, int sx, int sy, void* data);
    static void syncCardSurfaces(Card* card);
    static void onDesktopSurfaceCommit(DesktopSurface* source, void* data);
    static void onDesktopSurfaceDestroy(DesktopSurface* source, void* data);
    static void onDesktopMirrorOutputSample(DesktopMirror* mirror, void* data);
    static void onDesktopMirrorFrameDone(DesktopMirror* mirror, void* data);

    // Placement input for one output: every laid-out card as a member of its workspace, id = index in `state.cards`.
    // `targets` reads where the layout is heading instead of where windows show now.
    [[nodiscard]] ov::Input placementInput(const OutputState& state, bool targets) const;
    // How much of the desktop's own chrome (window shadows, pinned windows) shows: 1 at rest on the desktop, fading to
    // 0 over the first stretch of the open, so a close brings it back while the zoom is still settling.
    [[nodiscard]] float desktopChromeAlpha() const;
    // Upper bound on how far any visible card pixel moves per unit of the open or row animation value, for ending a
    // spring once its remaining motion can no longer change a pixel.
    [[nodiscard]] double motionPixelsPerUnit(bool rows) const;
    // Re-reads the output and usable boxes; false while the output has no size.
    bool refreshOutputBoxes(OutputState& state) const;

    bool beginPresentation();
    void buildState();
    void populateCards(OutputState& state);
    Card* createCard(OutputState& state, View* view, size_t workspaceIndex);
    std::unique_ptr<Card> makeCard(OutputState& state, View* view, size_t workspaceIndex, CardRole role);
    void snapshotCardForClose(Card& card);
    void destroyCard(Card* card);
    void layoutCardShadow(Card& card, float alpha) const;
    static void destroyCardShadow(Card& card);
    // Lay the card's chrome copy over `world`, the view's presented box, at `zoom`, or drop it with the view's chrome.
    void layoutCardChrome(Card& card, const wlr_box& world, int borderInset, double zoom, float alpha) const;
    static void syncCardBuffer(CardSurface& entry);
    // Destroys `view`'s card but keeps its reflow motion, so a rebuilt card goes on moving; a card that leaves the
    // overview also calls eraseReflows.
    void dropCard(View* view);
    void rebuildCard(View* view);
    [[nodiscard]] OutputState* stateFor(const Output* output);
    [[nodiscard]] OutputState* stateForWorkspace(const Workspace* workspace);
    [[nodiscard]] Card* findCard(const View* view);
    void updateHover(double lx, double ly);
    [[nodiscard]] const View* closeButtonAt(double lx, double ly) const;
    // The tab under a point on the group tab bar a live window card draws outside its content box.
    [[nodiscard]] View* tabBarTabAt(double lx, double ly) const;
    // A click on a side card of the Deck selects its desktop and glides the row there; false for the centre desktop and
    // for every other style, where the click enters.
    bool glideDeckTo(Workspace* target);
    // The arrangement menu, open under a workspace's chip on one output. Compared, never dereferenced.
    struct ArrangementMenu {
      const Output* output = nullptr;
      size_t workspace = 0;
      int hovered = -1;
    };
    // Opens, steers and applies the arrangement menu; each returns false when it did not take the input.
    bool menuPress(double lx, double ly);
    bool menuKey(uint32_t keysym);
    void setMenu(std::optional<ArrangementMenu> menu);
    // Right-click window menu: Move to each other workspace, Move to New Desktop, Close, Close All on its workspace.
    struct WindowMenu {
      const Output* output = nullptr;
      Ref<View> view;
      int x = 0;
      int y = 0;
      int hovered = -1;
      enum class Action { MoveToWorkspace, MoveToOutput, Rename, Arrangement, Close, CloseAll };
      struct Row {
        Action action = Action::Close;
        Ref<Workspace> workspace; // MoveToWorkspace target; Rename, Arrangement: the card's workspace
        Ref<Output> output;       // MoveToOutput: the display, whose active workspace is resolved on apply
        bool newWorkspace = false; // MoveToWorkspace into a new workspace
      };
      std::vector<std::string> rows;
      std::vector<Row> actions; // one per row
    };
    void openWindowMenu(const Card& card, double lx, double ly);
    void setWindowMenu(std::optional<WindowMenu> menu);
    void applyWindowMenuRow(int row);
    // Moves `view` to `target` and keeps the overview open; a null target is a new workspace at the end.
    void moveViewTo(View& view, Workspace* target);
    // Steers the open window menu; false when none is open.
    bool windowMenuPress(double lx, double ly);
    bool windowMenuKey(uint32_t keysym);
    void applyMenuRow(int row);
    // Renames `workspace`, or the preferred output's active workspace when null.
    void startRename(Workspace* workspace = nullptr);
    bool renameKey(uint32_t keysym);
    // Keeps the typed name (a blank one keeps the old name) or drops it, and ends the rename.
    void finishRename(bool keep);
    [[nodiscard]] WorkspaceBackground createWorkspaceBackground(OutputState& state) const;
    // Every background that holds desktop mirrors: the workspace rows, then the Spaces frame.
    template <typename State> static auto mirroredBackgrounds(State& state) {
      using Background = std::remove_reference_t<decltype((state.frame))>;
      return std::array<std::span<Background>, 2>{
          std::span<Background>(state.workspaceBackgrounds), std::span<Background>(&state.frame, 1)
      };
    }
    // Mapped background- and bottom-layer surfaces of `output`, in render order.
    void collectDesktopSurfaces(const Output& output, std::vector<DesktopEntry>& out) const;
    // Re-resolves the output's mirrored stack, rebuilding every row's mirrors when its surfaces changed.
    void refreshDesktop(OutputState& state);
    void clearDesktop(OutputState& state) const;
    void createRowMirrors(OutputState& state, WorkspaceBackground& background) const;
    // Points every mirror at its surface's committed buffer and copies its color state.
    void syncDesktopMirrors(const OutputState& state) const;
    [[nodiscard]] static bool desktopSourceBox(const DesktopSurface& source, wlr_box& out);

    void applyProgress();
    // Applies `alpha` to every pinned window and full opacity to every other.
    void applyPinnedOpacity(float alpha) const;
    void layoutOutput(OutputState& state);
    // While one is alive, layoutOutput only notes its output; the last one released lays each noted output out once, so
    // a change made in several steps lays out (and bakes) the deck once.
    class LayoutHold {
    public:
      explicit LayoutHold(Overview& overview) : m_overview(overview) { ++m_overview.m_layoutHolds; }
      LayoutHold(const LayoutHold&) = delete;
      LayoutHold& operator=(const LayoutHold&) = delete;
      ~LayoutHold() { m_overview.releaseLayoutHold(); }

    private:
      Overview& m_overview;
    };
    void releaseLayoutHold();
    int m_layoutHolds = 0;
    std::vector<OutputState*> m_heldLayouts;
    // Lays out one mirrored background: its fill, then its desktop mirrors scaled by `z` into `full`.
    void layoutMirrored(
        const OutputState& state, const WorkspaceBackground& background, const wlr_box& full, double z,
        int backgroundRadius, const std::array<float, 4>& fill, float mirrorAlpha, bool fillOver,
        const std::optional<ov::Point>& workArea = std::nullopt
    );
    // Fades the card toward the level its search match asks for.
    void driveCardFilter(Card& card);
    // Deck style: bakes each visible workspace into its slot's buffer and poses the perspective nodes that show them.
    void layoutDeck(OutputState& state, const View* liveTarget, bool reflowed);
    // The slot for `workspace`, a spare or a new one; null when no buffer can be made.
    [[nodiscard]] DeckSlot* acquireDeckSlot(OutputState& state, size_t workspace, const void* key);
    // Gives the slot's background and cards back to the output tree, with the bake left as it was.
    void detachDeckSlot(OutputState& state, DeckSlot& slot);
    // Detaches the slot and parks it as a spare.
    void releaseDeckSlot(OutputState& state, DeckSlot& slot);
    // Detaches the slot and keeps its image on screen as a ghost that fades out on its desktop's reflow key.
    void ghostDeckSlot(OutputState& state, DeckSlot& slot);
    void destroyDeckSlot(OutputState& state, DeckSlot& slot);
    // Gives every card and background back to the output tree and frees every slot.
    void releaseDeck(OutputState& state);
    static void onDeckBaked(DeckSlot* slot, void* data);
    static void onDeckFrameDue(DeckSlot* slot, void* data);
    // Whether `output` is a deck bake's offscreen output rather than a real one.
    [[nodiscard]] static bool isDeckOutput(const OutputState& state, const wlr_output* output);
    // Grid style (overview_grid.cpp): how far `workspace` is enlarged, and the opacity its labels keep beside another
    // enlarged one.
    [[nodiscard]] static double gridLift(const OutputState& state, const Workspace* workspace);
    [[nodiscard]] static float gridRecede(const OutputState& state, const Workspace* workspace);
    // What `tile` keeps to show of itself under the enlarged desktops other than `owner` that come to lie over it.
    [[nodiscard]] static float gridUncovered(const OutputState& state, const ov::Rect& tile, const Workspace* owner);
    // The desktop a point acts on: the one whose slot holds it, else the enlarged one while the point is on it.
    enum class GridHit : uint8_t { Press, Hover };
    [[nodiscard]] static std::optional<size_t>
    gridDesktopAt(const OutputState& state, double lx, double ly, GridHit hit = GridHit::Press);
    [[nodiscard]] static std::optional<size_t> gridIndexOf(const OutputState& state, const Workspace* workspace);
    // Enlarges `target` on this output and shrinks the others; null shrinks all.
    void setGridTarget(OutputState& state, const Workspace* target, const Tokens::Spring& spring = Tokens::springMove);
    void endGridLift(const Tokens::Spring& spring = Tokens::springMove);
    // The pointer moved: enlarges the desktop under it after a short dwell.
    void hoverGrid(double lx, double ly);
    void cancelGridDwell();
    static int onGridTimer(void* data);
    void pruneGrid(OutputState& state);
    bool tickGrid(OutputState& state, double nowMsec);
    [[nodiscard]] static bool gridAnimating(const OutputState& state);
    // Moves the enlarged desktops' nodes into `gridTree`, in order, and lays out the dim.
    void layoutGridOrder(OutputState& state);
    // Gives every node of `gridTree` that is not in `keep` back to the output tree.
    static void returnGridNodes(OutputState& state, std::span<wlr_scene_node* const> keep);
    void releaseGrid(OutputState& state);
    [[nodiscard]] OutputState* gridKeyState();
    bool stepGrid(OutputState& state, int dx, int dy);
    void layoutChrome(OutputState& state, const View* liveTarget);
    // The zoom, the rows or a card moves, which every output shows.
    [[nodiscard]] bool contentAnimating() const;
    // The corner of a workspace's card as drawn this frame.
    [[nodiscard]] int cardRadius(const WorkspaceView& view) const;
    // Lays the card out at its stored box, scale, opacity and clip.
    void layoutCard(Card& card, const View* liveTarget);
    // The workspace whose card or main area holds the point, on its output only.
    [[nodiscard]] static bool workspaceViewContains(const OutputState& state, size_t index, double lx, double ly);
    // Deck: the nearest drawn card whose quad holds the point, through its inverse homography; nothing behind a card's
    // horizon or outside every card.
    [[nodiscard]] static std::optional<DeckHit> deckHitAt(const OutputState& state, double lx, double ly);
    // Refreshes a card's animation and persistent effect slots from its view.
    void syncCardEffects(Card& card);
    void syncCardEffects();
    // The window a focus or close action would act on right now: the focused view of the active workspace on the
    // output holding the cursor. Null when that workspace is empty, which is also when those actions do nothing.
    [[nodiscard]] View* liveTargetView() const;
    // The overview holds the keyboard, but the live target keeps its focus chrome and active state.
    void activateLiveTarget();
    [[nodiscard]] std::array<float, 4> cardBorderColor(const Card& card, const View* liveTarget) const;
    // Type-to-filter: `m_filter` dims the cards whose title and app id miss it and moves the selection onto a match.
    [[nodiscard]] bool cardMatches(const Card& card) const;
    // Live window cards in reading order, the active workspace on the pointer's output first; matches only. With
    // `stepping`, the Deck's output contributes only its centre desktop's windows, the ones a key can step through.
    [[nodiscard]] std::vector<Card*> selectableCards(bool stepping = false);
    // The centre of a card's window as reading order and key steps compare them: the Deck's centre card at rest shows
    // its desktop scaled and shifted, so its windows keep their desktop order there.
    [[nodiscard]] static ov::Point selectionCentre(const Card& card);
    // The Deck's Left and Right: glide the row one desktop and select the first window of the desktop that arrives.
    bool glideDeckSelection(int delta);
    [[nodiscard]] bool deckKeysActive();
    [[nodiscard]] Card* cardOf(const View* view);
    // The window Enter, Delete and Tab act on: the live target while it matches the filter.
    [[nodiscard]] Card* selectedCard();
    void selectCard(Card& card);
    void setFilter(std::string filter);
    bool handleKey(uint32_t keysym, bool shift, bool ctrl);
    bool moveSelection(int dx, int dy);
    bool cycleSelection(int step);
    bool activateFilter();

    // `release` is set only for a gesture release: the speed the fingers left behind, in overview progress per second,
    // which the zoom settles with on `page`. Every other start runs `open` or `close` from the zoom's current speed.
    void startAnimation(double target, bool closing, std::optional<double> release = std::nullopt);
    // The jump rowScroll runs, or none while it rests.
    static std::optional<ov::RowJump> rowJump(const OutputState& state);
    // Move one output's filmstrip onto row `target`. `release` is set only for a touchpad gesture's release or cancel:
    // the speed the fingers left behind, in rows per second (0 for a cancel or a resting hand). `spring` moves a row
    // without a release: a close passes the zoom's, so the row and the zoom arrive as one motion.
    void animateRow(
        OutputState& state, double target, std::optional<double> release = std::nullopt,
        const Tokens::Spring& spring = Tokens::springPage
    );
    void finishAnimation();
    void beginClose(View* focus, std::optional<double> release = std::nullopt);
    void teardown();
    // Hand the seat back after teardown: `focus`, or normal refocus when null or unmapped.
    void restoreFocus(View* focus);
    void scheduleFrames() const;

    [[nodiscard]] Card* cardAt(double lx, double ly, const Card* skip = nullptr);
    [[nodiscard]] Workspace*
    workspaceAtPoint(double lx, double ly, OutputState** outState, size_t* outIndex, bool extendScrollingAxis);
    [[nodiscard]] WorkspaceGroup*
    workspaceGapAt(double lx, double ly, OutputState** outState, size_t* outIndex, wlr_box* outHintBox);
    [[nodiscard]] Workspace* preferredWorkspace() const;
    void clearMiddlePress();

    void beginDrag();
    void updateDrag(double lx, double ly, uint32_t timeMsec);
    // The dragged card's scale at pointer (lx, ly): lifted off its slot, then pulled toward the thumb size as the
    // pointer nears the thumb row (.agent/TASK-overview.md "Drag spec").
    [[nodiscard]] double dragScaleAt(double lx, double ly) const;
    // The frame tick's drag work: rescales and lays out the dragged card once for the motion since the last frame.
    void layoutDragCard();
    // Places the dragged card at its scale with the grab point under (m_dragX, m_dragY).
    void placeDragCard(Card& card);
    // The workspace whose thumb in the Spaces or Task View row is under the point, and that thumb's box and corner.
    [[nodiscard]] Workspace* rowThumbAt(double lx, double ly, wlr_box* outBox, int* outRadius);
    // Recomputes the drop target under the pointer without moving the dragged card: rows can slide under a still one.
    void retargetDrop(double lx, double ly);
    // Deck: the card under the point is the target and gets the accent ring. False when the point is on no Deck output
    // or on its + card, which retargetDrop then handles as in the other styles.
    bool retargetDeckDrop(double lx, double ly);
    // Edge auto-scroll: holding a dragged card within kEdgeZone of an output edge steps the rows along the workspace
    // axis (Strip) or the cards sideways (Deck), after kEdgeDelayMs and then every kEdgeRepeatMs, or pans a scrolling
    // workspace across it.
    void updateEdgeScroll(double lx, double ly);
    void stopEdgeScroll();
    // Moves an armed pan by the frame's elapsed time; true while it can still move.
    bool tickEdgePan(double nowMsec);
    static int onEdgeTimer(void* data);
    // The new-workspace target under the pointer, as an insertion at the end of its output's workspaces.
    [[nodiscard]] WorkspaceGroup* plusTargetAt(double lx, double ly, OutputState** outState, wlr_box* outBox);
    // `releaseMsec`: the input time of the release, which ends the velocity window (0: no release velocity).
    void endDrag(bool drop, uint32_t releaseMsec = 0);
    // The released card glides from `from` to wherever the next layout places it.
    void startDropReturn(View& view, const ov::Rect& from, const SpringConfig& spring, double vx, double vy);
    // Inserts `view` back into the slot beginDrag detached the dragged window from.
    void restoreDragSlot(View& view);
    // The tiled window whose middle is under the pointer, which a drop swaps with the dragged one.
    [[nodiscard]] View* swapTargetAt(double lx, double ly);
    void swapDragged(View& view, View& other);
    [[nodiscard]] bool cardInThumb(const Card& card) const;
    // The workspace whose thumb is under the point (not a Frame or the main area), and its box and corner.
    [[nodiscard]] Workspace* thumbAt(double lx, double ly, wlr_box* outBox = nullptr, int* outRadius = nullptr);
    // A thumb the pressed one can be reordered onto: another workspace of the same output.
    [[nodiscard]] Workspace* thumbDropAt(double lx, double ly, wlr_box* outBox = nullptr, int* outRadius = nullptr);
    void updateThumbDrag(double lx, double ly);
    void endThumbDrag(bool drop, double lx, double ly);
    void syncWorkspaceRows(OutputState& state, WorkspaceGroup& group);
    // The desk->overview map of workspace `index` on `state`: the main area for the chosen workspace when it has one.
    [[nodiscard]] static ov::Fit workspaceFit(const OutputState& state, size_t index);
    void showDropHint(const wlr_box& worldBox, const OutputState& state, size_t workspaceIndex, int radius);
    void showWorkspaceInsertHint(Output* output, const wlr_box& box);
    void hideDropHint();

    Server* m_server = nullptr;
    wlr_scene_tree* m_tree = nullptr; // Server::overviewTree()
    // Which places of the deck bake plane hold a slot, across outputs; a slot takes the lowest free one.
    std::vector<bool> m_deckPlaces;
    // A transparent pixel: the buffer of a node that draws only its frame.
    wlr_buffer* m_clearPixel = nullptr;
    [[nodiscard]] wlr_buffer* clearPixel();
    std::unique_ptr<HintRect> m_dropHint;
    std::unique_ptr<HintRect> m_edgeHint;
    wl_event_source* m_edgeTimer = nullptr;
    // Grid: the output and desktop (null: none) the dwell timer waits for. The desktop is compared, never dereferenced.
    wl_event_source* m_gridTimer = nullptr;
    Ref<Output> m_gridOutput;
    const Workspace* m_gridPending = nullptr;
    // The edge a drag is held at: the output it is on, and +-1 along (step rows) or across (pan) the workspace axis.
    Ref<Output> m_edgeOutput; // the output an armed edge timer acts on; cleared when the output goes
    int m_edgeStep = 0;
    int m_edgePan = 0;
    Ref<Workspace> m_edgeWorkspace; // the scrolling workspace an armed pan moves
    double m_edgePanLastMsec = -1.0; // frame time of the last pan step; < 0 before the first frame
    double m_dragX = 0;
    double m_dragY = 0;
    std::vector<std::unique_ptr<OutputState>> m_outputs;

    bool m_active = false;
    bool m_closing = false;
    FocusRing m_focusRing = FocusRing::Hidden;
    double m_progress = 0;
    double m_targetProgress = 0;
    // The open progress itself: 0 desktop, 1 overview.
    AnimatedValue m_zoomAnim;
    // In-place entrance of what is not on screen at the open (rulebook 7.4): opacity on fade / fade_out, scale
    // 0.94 -> 1 on open and 1 -> 0.96 on close. It shows once the zoom passes Tokens::motionContentGate of its travel.
    AnimatedValue m_appearOpacity{0.0};
    AnimatedValue m_filterOpacity{0.0}; // the filter field: 1 while a filter is typed
    AnimatedValue m_appearScale{1.0};
    // `startMsec` (frame clock) starts a new appear motion at that instant instead of the next tick; 0 for the next tick.
    void updateAppear(double startMsec = 0.0);
    // Whether `card` grows from its real rect instead of appearing in its slot.
    [[nodiscard]] static bool growsFromDesk(const OutputState& state, const Card& card);
    // Sets Card::grows for every card from the desktop shown now: at an open, and at a close for the row it returns to.
    void classifyEntrance();
    // The open finished: zoom and appear at rest at 1.
    [[nodiscard]] bool openSettled() const;
    // Scratch lists layoutChrome refills every frame, kept to avoid reallocating them.
    std::vector<ov::ChromeWorkspace> m_chromeWorkspaces;
    std::vector<std::string> m_chromeNames; // owns the names m_chromeWorkspaces views
    std::vector<ov::ChromeWindow> m_chromeWindows;
    std::uint64_t m_iconListener = 0;
    // Reflow: a card or workspace card whose placed rect jumped in a structural change (or a reduced-motion row jump)
    // glides from where it was drawn: an offset from its new place springs to zero on the glide's own spring, so a
    // second jump keeps its speed. Under reduced motion it crossfades instead (rulebook 7.8): out where it was on
    // `fade_out`, then in at its place on `fade`. A key is a Workspace, or a View with the role of its card (a window
    // and its copy in the shown workspace's thumb have different places); rects are layout coordinates before the
    // open progress, so a card rebuilt or dropped on another output still moves.
    struct ReflowKey {
      const void* owner = nullptr;
      CardRole role = CardRole::Window;
      constexpr bool operator==(const ReflowKey&) const = default;
    };
    struct ReflowKeyHash {
      std::size_t operator()(const ReflowKey& key) const noexcept {
        return std::hash<const void*>{}(key.owner) ^ static_cast<std::size_t>(key.role);
      }
    };
    struct Glide {
      std::array<AnimatedValue, 4> offset; // x, y, w, h minus the target's
      SpringConfig spring;
    };
    struct Crossfade {
      enum class Phase : uint8_t { Out, In };
      ov::Rect from;
      Phase phase = Phase::Out;
      // A card that left for good fades out where it was drawn and ends; it never fades back in.
      bool leaving = false;
      AnimatedValue opacity{1.0};
    };
    std::unordered_map<ReflowKey, ov::Rect, ReflowKeyHash> m_shownRects;
    std::unordered_map<ReflowKey, std::variant<Glide, Crossfade>, ReflowKeyHash> m_reflows;
    ov::Rect reflowRect(ReflowKey key, const ov::Rect& target, bool began);
    // A card that left the view or the inventory fades out where it was drawn (`leaving`), on the fade-out spring.
    [[nodiscard]] bool leaving(ReflowKey key) const;
    void startLeaving(ReflowKey key);
    void stopLeaving(ReflowKey key);
    // Drops the motion of `view`'s card and of its thumb copy.
    void eraseReflows(const View* view);
    // Opacity factor a crossfade puts on `key`'s card: 1 unless it is fading.
    [[nodiscard]] float reflowOpacity(ReflowKey key) const;
    // Steers `value` to `to` on the rulebook `spring`; instant with animations off.
    static void drive(AnimatedValue& value, double to, const Tokens::Spring& spring);
    // A released card waiting for the first layout that knows its slot. That layout turns it into the card's reflow:
    // a glide from the release rect on `spring` with the release velocity, or a crossfade under reduced motion.
    struct DropReturn {
      Ref<View> view;
      ov::Rect from;
      SpringConfig spring;
      double vx = 0; // release velocity, layout px/s
      double vy = 0;
      bool fade = false;
    };
    std::optional<DropReturn> m_return;
    Ref<View> m_pendingFocus;
    bool m_cardPresentationDirty = false;
    // Touchpads report faster than the display: the gesture's IPC overview event goes out once per frame.
    bool m_overviewEventPending = false;
    bool m_gestureOpenedHere = false;
    std::optional<double> m_fingerProgress;
    // Logs every frame of a swipe and its release at debug level.
    bool m_traceFrames = false;
    // Frame clock of the last tick, in ms.
    double m_lastTickMsec = 0.0;
    // The last tick is at most two 60 Hz frames old: frames are still running, so a motion may start from it.
    [[nodiscard]] bool tickedRecently() const;
    // A navigation release is selecting its landing workspace and moves the row itself afterwards.
    bool m_navigationReleasing = false;
    double m_fingerTarget = 0.0;
    std::optional<std::chrono::steady_clock::time_point> m_gestureOpenedAt;
    std::string m_filter;
    // Output under the pointer, which is the output the live target resolves against.
    Ref<Output> m_pointerOutput;

    ov::CardPointer<Card> m_pointer;
    [[nodiscard]] Card* pressCard() const { return m_pointer.pressed(); }
    [[nodiscard]] Card* dragCard() const { return m_pointer.dragged(); }
    Ref<Workspace> m_pressWorkspace;
    bool m_pressThumb = false;    // the press landed on a thumb, so travel reorders workspaces
    bool m_thumbDragging = false; // that press has moved past kDragThreshold
    // The window card under the pointer and whether the pointer is on its close button. Compared, never dereferenced.
    const View* m_hoverView = nullptr;
    bool m_closeHover = false;
    std::optional<ArrangementMenu> m_menu;
    std::optional<WindowMenu> m_windowMenu;
    // F2 rename of the shown workspace's name: the text so far; `fresh` until the first key, which replaces the name.
    struct Rename {
      Ref<Workspace> workspace;
      std::string text;
      bool fresh = true;
    };
    std::optional<Rename> m_rename;
    uint32_t m_titlePressMsec = 0; // the last press on the title name, for a double-click
    double m_pressX = 0;
    double m_pressY = 0;
    Ref<Card> m_middlePressCard;
    Ref<Output> m_middleOutput;
    double m_middlePressX = 0;
    double m_middlePressY = 0;
    // Travel along the pressed output's workspace axis since the last step.
    double m_middleAccum = 0;
    bool m_middlePressed = false;
    bool m_middleDragging = false;
    // Set once a drag locks across the workspace axis, whether or not a strip was there to pan.
    bool m_middlePanning = false;
    bool m_middleScrolling = false;

    // The grab point as a share of the card box, kept at every drag scale.
    double m_dragGrabX = 0;
    double m_dragGrabY = 0;
    double m_dragSlotScale = 1.0; // card scale in its slot when the drag claimed it
    double m_dragScale = 1.0;
    bool m_dragLayoutDirty = false; // the drag moved since the last frame tick
    double m_dragClaimX = 0; // pointer at the claim
    double m_dragClaimY = 0;
    struct DragSample {
      uint32_t msec;
      double x;
      double y;
    };
    std::vector<DragSample> m_dragSamples; // the last kReleaseWindowMs of drag motion
    Ref<Workspace> m_dropThumb;            // the thumb a release moves the window to
    Ref<Workspace> m_dragSourceWorkspace;
    int m_dragSourceColumn = -1;
    int m_dragSourceRow = -1;
    std::optional<DropColumnWidth> m_dragSourceWidth;
    bool m_dragSourcePromotes = false; // lifting the dragged window promoted a stack window into the master area
    DropTarget m_drop{};
    WorkspaceGroup* m_dropWorkspaceGroup = nullptr;
    size_t m_dropWorkspaceIndex = 0;
    std::uint8_t m_nextRefreshPhase = 0;
  };

} // namespace andromeda
