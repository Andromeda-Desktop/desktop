#pragma once
#include "config/effects.h"
#include "core/animation.h"
#include "layout/layout.h"
#include "layout/layout_motion.h"
#include "protocols/latest_request.h"
#include "util/tracked.h"
#include "workspace/displaced_workspace.h"
#include "workspace/slide_mode.h"
#include "workspace/tab_presenter.h"
#include "workspace/workspace_axis.h"
#include "workspace/workspace_settings.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct wlr_ext_workspace_group_handle_v1;
struct wlr_ext_workspace_handle_v1;
struct wlr_ext_workspace_manager_v1;
struct wlr_scene_tree;
struct wlr_scene_node;
struct fx_effect_shader;

namespace andromeda {

  class ActivityPort;
  class DwindleLayout;
  class MasterStackLayout;
  class Output;
  class ScrollingLayout;
  class View;
  class Workspace;
  class Screens;
  class WorkspaceGroup;
  struct ModelContext;

  // Launch tokens keep this indirection alive while a window is pending. The
  // workspace clears the pointer before destruction, so token expiry and
  // output removal never leave a dangling placement target.
  struct WorkspaceLaunchAnchor {
    Workspace* workspace = nullptr;
  };

  enum class LayoutAttachOrigin {
    ExistingView,
    OpeningView,
    MovedView,
  };

  class Workspace : public Trackable {
  public:
    enum class NamedScrollingColumnChange {
      Name,
      Order,
    };

    Workspace(
        WorkspaceGroup& group, wlr_ext_workspace_handle_v1* handle, std::string id, std::string name, size_t index,
        bool named, ResolvedLayoutConfig layoutConfig
    );
    ~Workspace();

    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    [[nodiscard]] wlr_ext_workspace_handle_v1* handle() const { return m_handle; }
    [[nodiscard]] WorkspaceGroup* group() const { return m_group; }
    // The canonical workspace id: the "<output>:<serial>" string handed to wlr_ext_workspace_handle_v1_create,
    // identical across the ext protocol and the IPC surface.
    [[nodiscard]] const std::string& id() const { return m_id; }
    [[nodiscard]] const std::string& name() const { return m_name; }
    // The name to show: the label the user typed in the overview this session, else name(). The label never takes
    // part in config matching, so a reconcile keeps it.
    [[nodiscard]] const std::string& displayName() const { return m_label.empty() ? m_name : m_label; }
    void setLabel(std::string label) { m_label = std::move(label); }
    // True for an explicit configured or client-created name. Numeric labels
    // generated for anonymous static or dynamic positions leave this false.
    [[nodiscard]] bool named() const { return m_named; }
    [[nodiscard]] size_t index() const { return m_index; }
    [[nodiscard]] bool active() const { return m_active; }
    // A switch away and back is not uninterrupted ownership of an Open gesture.
    [[nodiscard]] LatestRequest::Ticket activationTicket() const { return m_activationEpoch.ticket(); }
    [[nodiscard]] bool activationCurrent(LatestRequest::Ticket ticket) const { return m_activationEpoch.current(ticket); }
    [[nodiscard]] const std::shared_ptr<const DisplacedWorkspace>& displacedWorkspace() const {
      return m_displacedWorkspace;
    }
    [[nodiscard]] std::shared_ptr<WorkspaceLaunchAnchor> reserveForLaunch() const { return m_launchAnchor; }
    [[nodiscard]] bool launchReserved() const { return m_launchAnchor.use_count() > 1; }
    void invalidateLaunchReservations();
    [[nodiscard]] Layout& layout() { return *m_layout; }
    [[nodiscard]] const Layout& layout() const { return *m_layout; }
    // The one place a layout is downcast. Null unless this workspace is scrolling, so callers that need scroll offsets,
    // column positions, or row weights ask for the layout that has them instead of asking every layout a question only
    // this one can answer.
    [[nodiscard]] ScrollingLayout* scrollingLayout();
    [[nodiscard]] const ScrollingLayout* scrollingLayout() const;
    [[nodiscard]] bool scrollingVertical() const;
    // Logical output area left after layer-shell exclusive zones.
    [[nodiscard]] wlr_box usableArea() const;
    // Layer-shell usable area with this workspace's configured struts applied.
    // Normal tiled layout uses this box; floating, maximize-to-edges, and
    // fullscreen deliberately use their broader areas.
    [[nodiscard]] wlr_box tiledArea() const;
    // Tiled view box used for presentation. Maximize-to-edges maps the
    // scrolling strip position back into the unstrutted usable area.
    [[nodiscard]] wlr_box presentedTiledBox(const View* view, const Layout* layout = nullptr) const;
    // Output box a fullscreen view rests in. A member of the scrolling strip keeps its column's position, so scrolling
    // still carries it off-screen.
    [[nodiscard]] wlr_box fullscreenTargetBox(const View* view, const Layout* layout = nullptr) const;
    // Primary extent the strip scrolls within, less edge padding on both sides.
    // At least 1, so callers can divide by it.
    [[nodiscard]] int scrollViewportExtent() const;
    [[nodiscard]] DwindleLayout* dwindleLayout();
    [[nodiscard]] MasterStackLayout* masterLayout();
    [[nodiscard]] const ResolvedLayoutConfig& layoutConfig() const { return m_layoutConfig; }
    [[nodiscard]] bool inTabGroup(const View* view) const;
    [[nodiscard]] LayoutMode layoutMode() const { return m_layoutMode; }
    // Runtime layout override set by workspace-set-layout. Empty = the configured mode applies. A config reload clears
    // it and reasserts the configured mode; window open/close keeps it (reconcileDynamic re-applies).
    [[nodiscard]] std::optional<LayoutMode> layoutModeOverride() const { return m_layoutModeOverride; }
    void overrideLayoutMode(LayoutMode mode);
    void clearLayoutModeOverride() { m_layoutModeOverride.reset(); }
    [[nodiscard]] View* focusedView() const { return m_focusedView; }
    [[nodiscard]] wlr_scene_tree* viewLayer(bool tiled) const { return tiled ? m_tiledLayer : m_floatingLayer; }
    [[nodiscard]] wlr_scene_tree* tileShadowLayer() const { return m_tileShadowLayer; }
    [[nodiscard]] wlr_scene_tree* fullscreenTree() const { return m_fullscreenTree; }
    [[nodiscard]] bool floatingLayerRaised() const;
    // The focused tile is drawn above floating fullscreen windows and, in scrolling, fullscreen in its column.
    [[nodiscard]] bool liftedAboveFullscreen(const View* view) const;
    [[nodiscard]] bool switchTransitionActive() const { return m_inSwitchTransition; }
    [[nodiscard]] bool isSwitchTransitionView(const View* view) const;

    void setActive(bool active);
    void updateUrgent();
    // `raise` moves the view to the top of the floating stack and restacks it; a hover that only focuses passes
    // false and leaves the visual order alone. `settleLayers` decides whether focusing a tiled window settles the
    // floating layer back below fullscreen; hover and maintenance focus pass false to preserve it.
    void setFocusedView(View* view, bool raise = true, bool settleLayers = true);
    void syncFloatingStack(View* view);
    void restackFloatingViews();
    void raiseFloatingLayer();
    void addView(View* view, bool attachToLayout = true, LayoutAttachOrigin origin = LayoutAttachOrigin::ExistingView);
    View* removeView(View* view, bool reconcile = true);
    void layoutAttach(
        View* view, std::optional<double> initialExtent = std::nullopt,
        std::optional<int> initialExtentPx = std::nullopt, LayoutAttachOrigin origin = LayoutAttachOrigin::ExistingView
    );
    void exitFullscreenForIncomingView(const View* joining);
    // True when no tiled window other than `view` is in the layout: `view` is the only tiled window, or would be the
    // only one once it attaches. The opening path needs that second form, before the view is in the layout.
    [[nodiscard]] bool isOnlyTiledView(const View* view) const;
    // True when `view` is alone in its layout: a member of the sole scrolling column, or the only tiled window in
    // master and dwindle. A floating window never is.
    [[nodiscard]] bool isAloneInLayout(const View* view) const;
    // The opening form of isAloneInLayout. An empty layout leaves the view in its own new column; otherwise only a
    // named scrolling column can join the existing one.
    [[nodiscard]] bool wouldBeAloneInLayout(
        const View* view, std::string_view namedScrollingColumn, std::optional<int> order
    ) const;
    // True when `view` is the only window sharing this workspace: no other tile and no other float. A pinned or
    // scratchpad window neither holds the workspace nor takes it.
    [[nodiscard]] bool isOnlyVisibleView(const View* view) const;
    // Predict the first configure by applying the same insertion and full-width
    // transition that the mapped path will use on the authoritative layout.
    [[nodiscard]] Layout::InitialSize initialMaximizedSize(View* view, const wlr_box& usable) const;
    // Predict the first configure for a view joining an existing named scrolling column.
    [[nodiscard]] std::optional<Layout::InitialSize> initialNamedScrollingColumnSize(
        View* view, const wlr_box& usable, std::string_view group, std::optional<int> order, bool maximized
    ) const;
    // Reposition a tiled view after a late title selects its named scrolling-column rule.
    // The initial extent seeds a new column when its name has no existing member.
    // A name change permits a split; an order-only change preserves manual placement.
    void applyNamedScrollingColumnRule(
        View* view, std::optional<double> initialExtent, std::optional<int> initialExtentPx,
        NamedScrollingColumnChange change
    );
    void layoutDetach(View* view, bool animate = false);
    // Returns a tile that was minimized to `slot` when the layout can still place it there, else attaches it as usual.
    void layoutShow(View* view, const TileSlot* slot);
    // Keeps a closed tile's held snapshot until the tiles filling its space have redrawn at their new sizes.
    void holdCloseSnapshot(CloseSnapshotId snapshot);
    void arrange(bool animate = true);
    // Record that the layout is stale instead of rebuilding it now. The work runs once, before the next frame, however
    // many times this is called in between: a touchpad swipe marks on every motion event, and unrelated paths reached
    // in the same frame (a focus change, a config reload, a client's fullscreen commit) coalesce into one arrange.
    // Prefer this to arrange(). Call arrange() directly only when the code immediately afterwards reads the
    // arranged geometry back out of the layout, or when protocol state and size must land in one configure before the
    // next frame. targetBox() is the only thing arrange() produces that is not simply applied to the scene.
    void markArrange(bool animate = true);
    void flushArrange();
    [[nodiscard]] bool arrangePending() const { return m_arrangePending; }
    // Arranges a temporary layout for inspection without applying rules,
    // configuring clients, or changing the live layout/presentation.
    [[nodiscard]] std::unique_ptr<Layout> previewArrangedLayout() const;
    void refreshAloneRuleStates();
    void syncViewPresentation(View* view);
    // Directional queries and moves read the layout's arranged targets, so they
    // apply a pending arrange first.
    [[nodiscard]] View* focusAdjacent(int direction);
    [[nodiscard]] View* focusVertical(int direction);
    [[nodiscard]] View* focusFirstColumn() const;
    [[nodiscard]] View* focusLastColumn() const;
    [[nodiscard]] View* focusReplacementForRemoval(const View* view) const;
    [[nodiscard]] View* cycleFocusTarget(int direction) const;
    bool moveFocusedColumn(int direction);
    bool moveFocusedColumnFirst();
    bool moveFocusedColumnLast();
    bool consumeFocused(int direction);
    // Pulls the window the neighboring column shows into the focused window's column, leaving focus alone.
    bool consumeFromFocused(int direction);
    bool expelFocused(int direction);
    bool moveFocusedVertical(int direction);
    // Moves the focused window, not its column, one step left or right: into the neighboring dwindle tile, along a
    // vertical strip's lane, or out of its column and into the next one.
    bool moveFocusedHorizontal(int direction);
    bool swapFocusedInCycle(int direction);
    // Swaps the focused window with its neighbor on screen in that direction.
    bool swapFocusedInDirection(bool horizontal, int direction);
    bool increaseMasterCount();
    bool decreaseMasterCount();
    bool toggleDwindleSplit();
    bool cycleFocusedWidth(int direction);
    bool cycleFocusedHeight(int direction);
    bool setFocusedWidth(double fraction);
    bool centerFocusedColumn();
    // Incremental width change: apply `delta` to the focused column's current
    // width fraction, clamped to [0.1, 1.0].
    bool modifyFocusedWidth(double delta);
    bool setFocusedHeight(double fraction);
    bool modifyFocusedHeight(double delta);
    // Edge-anchored resize of the focused window: `edges` names the moving edge
    // (exactly one of WLR_EDGE_LEFT/RIGHT/TOP/BOTTOM) and `delta` is a signed
    // fraction of the usable extent on that edge's axis. Unlike
    // modifyFocusedWidth/Height the opposite edge stays put, so a positive delta
    // grows the window from that edge until the size saturates. An edge the active
    // layout cannot resize leaves the window untouched.
    bool resizeFocusedEdge(uint32_t edges, double delta);
    bool toggleFocusedFullWidth();
    bool toggleFocusedMaximizedToEdges();
    bool toggleFocusedFullscreen();
    bool toggleFocusedFloating();
    // Show the rows around the focused window as tabs, keeping it on show, or stack its tab group again; nullopt
    // toggles. False when the layout's columns cannot be tabbed, when no tiled window is focused, or when nothing
    // changed.
    bool setFocusedColumnTabbed(std::optional<bool> tabbed);
    // Move the focused tab one place among its tabs. False at either end or outside a tab group.
    bool moveFocusedTab(int direction);
    // Draw or hide the bar of the focused window's tab group; nullopt toggles. False outside a tab group.
    bool setFocusedTabBar(std::optional<bool> shown);
    // The tab groups' presentation: bars, hidden tabs, and the questions only the bars can answer.
    [[nodiscard]] TabPresenter& tabs() { return m_tabs; }
    [[nodiscard]] const TabPresenter& tabs() const { return m_tabs; }
    void ensureFocusedVisible();
    void activateFocusedColumn();
    // Re-applies the centering policy after the focused column's extent changed, instead of only fitting it.
    void reevaluateFocusedColumn();
    void revealMovedFocusedColumn(int previousColumn);
    // A removal hands focus to a survivor while the column focus came from is leaving, so the reveal that follows can
    // only fit: the removal itself is what judges the pair.
    void noteRemovalOfFocusedColumn(int columnIndex);
    void snapVisible(const View* view);
    [[nodiscard]] double scrollFractionToReveal(const View* view) const;
    void applyVisibility();
    void beginSwitchTransition();
    void showSwitchViews();
    // Off-screen parts of a slide get no scene callbacks; the views still draw while they slide into view.
    void sendSwitchFrameDone(timespec* now) const;
    void endSwitchTransition();
    void setSlideOffset(double x, double y);
    void applyLayoutConfig(ResolvedLayoutConfig layoutConfig);
    void rename(std::string name, size_t index, bool named);

    [[nodiscard]] const std::vector<View*>& allViews() const noexcept { return m_views; }
    // Floating frames from back to front, matching their workspace stacking order.
    [[nodiscard]] const std::vector<View*>& floatingStack() const noexcept { return m_floatingStack; }
    [[nodiscard]] bool hasViews() const { return !m_views.empty(); }
    // Minimize every floating window here that can be, remembering the focus. When none is left to hide, restore
    // every minimized window here, however it was minimized, and return focus to where it was.
    void toggleShowDesktop();
    // Pull the scroll offset back into [0, maxScroll]. For removals and restored offsets only: a touchpad swipe
    // overscrolls on purpose.
    void clampScrollToRange();
    // Own every view close snapshot so it follows workspace visibility and translation: the workspace translates the
    // snapshot with its slides and hides it while the workspace is not showing.
    void trackCloseSnapshot(CloseSnapshotId id, const wlr_box& outputBox);
    // Drop `view` from the running motion without touching its presentation; the caller now owns its box.
    void releaseLayoutMotion(View* view);
    // Configure `view` at the size of its layout slot, unless it was already asked for it.
    void requestSlotSize(View* view);
    // The running motion's progress, for the windows_move shader; null when no motion runs.
    [[nodiscard]] const AnimatedValue* layoutMotionValue() const;
    // Advances the motion; true while it is still running.
    bool tickLayoutMotion(double nowMsec);
    [[nodiscard]] bool layoutMotionActive() const { return m_motion.progress.animating() || !m_motion.views.empty(); }
    // Where the scrolling strip is on screen: its layout's scroll, or on the way there while a motion runs.
    [[nodiscard]] double shownScroll() const;
    // Shows the strip at its layout's scroll in the next frame, for input that drives it. A reflow goes on around it.
    void followScroll();
    // Settles the strip from where it is on screen at `velocity`, scroll px per second.
    void releaseScroll(double velocity);
    // A resizing reflow held until its clients redraw (windows_resize.wait_for_redraw).
    [[nodiscard]] bool layoutMotionWaiting() const { return m_motion.wait != LayoutMotion::Wait::None; }
    // Explicit strip scrolling defers one hover refresh until its layout motion settles and the pointer moves.
    void deferScrollHoverFocus() { m_scrollHoverFocusDeferred = true; }
    [[nodiscard]] bool scrollHoverFocusDeferred() const { return m_scrollHoverFocusDeferred; }
    void resumeScrollHoverFocus() { m_scrollHoverFocusDeferred = false; }

  private:
    void syncFloatingLayer();
    friend class WorkspaceGroup;

    void applyPositions(bool animate);
    [[nodiscard]] wlr_box tiledTargetBox(const View* view, const wlr_box& usable, const Layout* layout = nullptr) const;
    [[nodiscard]] std::unique_ptr<Layout> previewLayout() const;
    [[nodiscard]] int layoutAttachIndex(const View* view) const;
    // Resize the focused floating window by usable-area fractions; an axis
    // without a fraction keeps its current basis size. False when no float is
    // focused or the usable area is degenerate.
    bool resizeFocusedFloating(const std::optional<double>& widthFrac, const std::optional<double>& heightFrac);
    // The focused floating window's pixel size and usable extent on one axis,
    // as {size, extent}; nullopt when unavailable.
    [[nodiscard]] std::optional<std::array<int, 2>> focusedFloatingAxis(bool width) const;
    // The focused floating window's size as a fraction of the usable axis; nullopt when unavailable.
    [[nodiscard]] std::optional<double> focusedFloatingFraction(bool width) const;
    [[nodiscard]] View* focusAlongStrip(int direction);
    [[nodiscard]] View* floatingFocusTarget(bool horizontal, int direction) const;
    [[nodiscard]] View* focusWithinLane(int direction);
    // Directional focus lands on the most recently focused window of the group
    // the move entered (target column, or crossed dwindle subtree). Moves that
    // stay inside one group keep `target`.
    [[nodiscard]] View* preferRecentPeer(View* target) const;
    bool moveLaneAlongStrip(int direction);
    bool moveWithinLane(int direction);
    // Take `view` out of the layout while holding visible lanes still.
    void detachFromLayout(View* view);
    // Snap or animate every tiled member of the layout into its slot from wherever it is presented now.
    void applyTiledMotion(const wlr_box& usable, bool animate);
    // applyTiledMotion for the strip as input left it: driven, released, or at rest.
    void placeTiles(const wlr_box& usable, bool animate);
    // Shifts the running reflow to the layout's scroll; false when the layout changed otherwise.
    bool moveTilesWithScroll(const wlr_box& usable);
    // The running motion's position and size progress.
    [[nodiscard]] std::pair<double, double> layoutMotionProgress() const;
    void startLayoutTimelines(double positionSpeed, double sizeSpeed);
    // Advances a motion held by windows_resize.wait_for_redraw; true while it still holds.
    bool tickLayoutMotionWait(double nowMsec);
    [[nodiscard]] bool heldOpenerAlive(const View* view) const;
    void resumeHeldOpeners();
    void endLayoutMotion();
    void syncCloseSnapshots();
    void discardCloseSnapshots();
    WorkspaceGroup* m_group = nullptr;
    wlr_ext_workspace_handle_v1* m_handle = nullptr;
    std::string m_id;
    std::string m_name;
    std::string m_label;
    size_t m_index = 0;
    bool m_named = false;
    bool m_active = false;
    RequestEpoch m_activationEpoch;
    std::shared_ptr<const DisplacedWorkspace> m_displacedWorkspace;
    std::shared_ptr<WorkspaceLaunchAnchor> m_launchAnchor = std::make_shared<WorkspaceLaunchAnchor>();
    std::vector<View*> m_views;
    std::vector<View*> m_floatingStack;
    std::unique_ptr<Layout> m_layout;
    ResolvedLayoutConfig m_layoutConfig;
    LayoutMode m_layoutMode = LayoutMode::Scrolling;
    std::optional<LayoutMode> m_layoutModeOverride;
    View* m_focusedView = nullptr;
    // The focus the last show-desktop toggle hid, restored with the windows.
    Ref<View> m_showDesktopFocus;
    bool m_floatingLayerActive = false;
    bool m_inSwitchTransition = false;
    bool m_arrangePending = false;
    bool m_arrangeAnimate = true;
    std::vector<CloseSnapshotId> m_heldCloseSnapshots;
    void releaseHeldCloseSnapshots();
    // The area the last applyPositions pass clamped floating windows
    // against. An arrange whose area is unchanged, such as a focus reveal, must not
    // reposition them.
    wlr_box m_lastFloatingArea{};
    bool m_scrollHoverFocusDeferred = false;
    // Remembers the last state each occupancy question was answered in, so the answers are only recomputed when they
    // changed.
    bool m_refreshingAloneRules = false;
    std::vector<View*> m_lastAloneViews;
    size_t m_lastOnlyWindowCount = 0;
    View* m_lastOnlyWindowView = nullptr;
    uint64_t m_lastAloneGeneration = 0;
    int m_slideOffsetX = 0;
    int m_slideOffsetY = 0;
    std::vector<View*> m_switchViews;
    wlr_scene_tree* m_tree = nullptr;
    wlr_scene_tree* m_tileShadowLayer = nullptr;
    wlr_scene_tree* m_tiledLayer = nullptr;
    wlr_scene_tree* m_floatingLayer = nullptr;
    wlr_scene_tree* m_fullscreenTree = nullptr;
    struct LayoutMotion {
      struct ViewEntry {
        View* view = nullptr;
        wlr_box from{};
        wlr_box to{};
        float direction = 1.0F;
        MotionAnchor anchor{};
        // Opened in this motion, so its content rides on the edge it came in by.
        bool slidingIn = false;
        double stripFrom = 0.0; // `from` along the strip, at scroll 0
        [[nodiscard]] bool grows() const { return to.width > from.width || to.height > from.height; }
      };
      // windows_move drives position and windows_resize size; the motion runs until both have settled. A timeline
      // restarted mid-flight with a spring carries the members' speed and runs the physics solver, whose value is the
      // progress itself rather than a curve over time.
      AnimatedValue progress;
      MonotonicEasing geometryCurve;
      bool progressPhysics = false;
      AnimatedValue size;
      MonotonicEasing sizeCurve;
      bool sizePhysics = false;
      // The timelines have not started, because a resized member's client has not redrawn at its new size. Armed until
      // the first held tick, which sets waitStartMsec on the animation clock.
      enum class Wait : uint8_t { None, Armed, Timing };
      Wait wait = Wait::None;
      // What ends the wait: every member lands at once (windows_resize.wait_for_redraw), or the slide starts.
      enum class Then : uint8_t { Switch, Slide };
      Then then = Then::Switch;
      double waitStartMsec = 0.0;
      // Openers kept hidden, and members whose frame is frozen, until the held motion switches.
      struct Opener {
        View* view = nullptr;
        wlr_box box{};
      };
      std::vector<Opener> openers;
      std::vector<const View*> frozen;
      std::vector<ViewEntry> views;
    };
    LayoutMotion m_motion;
    // The strip's scroll on screen runs from `from` to `to` on the motion's position progress.
    struct StripScroll {
      double from = 0.0;
      double to = 0.0;
      bool follow = false;           // the pending arrange comes from input that drives the scroll
      std::optional<double> release; // the pending arrange settles a release, at this speed
      bool released = false;         // the motion settles a release: its progress may pass either end
    };
    StripScroll m_strip;
    struct TrackedCloseSnapshot {
      CloseSnapshotId id = kInvalidCloseSnapshot;
      wlr_box canvas{};
    };
    std::vector<TrackedCloseSnapshot> m_trackedCloseSnapshots;
    TabPresenter m_tabs{*this};
  };

  class WorkspaceGroup : public Animatable {
  public:
    WorkspaceGroup(const ModelContext& model, Output& output);
    ~WorkspaceGroup();

    WorkspaceGroup(const WorkspaceGroup&) = delete;
    WorkspaceGroup& operator=(const WorkspaceGroup&) = delete;

    [[nodiscard]] Output* output() const { return m_output; }
    [[nodiscard]] const ModelContext& model() const { return m_model; }
    [[nodiscard]] wlr_ext_workspace_group_handle_v1* handle() const { return m_handle; }
    [[nodiscard]] Workspace* active() const { return m_active; }
    [[nodiscard]] Workspace* previous() const { return m_previous; }
    [[nodiscard]] bool dynamic() const { return m_dynamic; }
    [[nodiscard]] Workspace* workspaceAt(size_t index) const;
    [[nodiscard]] Workspace* workspaceAtClamped(size_t index) const;
    // Match an explicit name only, preferring native workspaces over temporary refugees. Multiple refugees with the
    // same name are ambiguous and return null. Anonymous numeric labels are positions.
    [[nodiscard]] Workspace* workspaceNamed(std::string_view name) const;
    [[nodiscard]] Workspace* workspaceFromHandle(wlr_ext_workspace_handle_v1* handle) const;
    [[nodiscard]] size_t workspaceCount() const { return m_workspaces.size(); }
    // Direction this output arranges its workspaces along, cached from configuration
    // so rendering and input never re-resolve it per event.
    [[nodiscard]] WorkspaceAxis workspaceAxis() const { return m_workspaceAxis; }

    void activate(Workspace* workspace, bool animate = true);
    void select(Workspace* workspace);
    void deactivate(Workspace* workspace);
    // Dynamic groups reuse their highest empty anonymous workspace before appending. Static groups reject protocol
    // create requests because their configured inventory is exact.
    Workspace* createWorkspace(const char* name);
    // Acquire a destination for moving every window from another workspace. Static groups reuse their highest empty
    // configured workspace without changing its identity; dynamic groups use the ordinary create behavior.
    Workspace* transferDestination();
    // Acquire a temporary workspace for one absent home, including on a fixed output. Explicit names survive, while
    // anonymous workspaces use their new numeric position. Original identities keep matching names separate.
    Workspace* displacedDestination(std::shared_ptr<const DisplacedWorkspace> origin);
    // Insert an empty numbered workspace into a dynamic group and renumber the following workspaces. Static configured
    // groups cannot be extended this way and return null.
    Workspace* insertDynamicWorkspace(size_t index);
    bool moveActiveWorkspace(int direction);
    // Moves `workspace` to position `target`, shifting the ones between; the same empty-end rules as above apply.
    bool moveWorkspace(Workspace* workspace, size_t target);
    void reconcileInventory();
    void refreshLayouts();
    // Re-resolve the output's workspace axis, settling any live slide on the old
    // axis first. Called before per-workspace layout resolution.
    void refreshWorkspaceAxis();
    void reconcileDynamic();
    // Every workspace, not just the active one: a client can change fullscreen state while another workspace is
    // showing, and that workspace still owes it a configure at the right size.
    void flushArrange();

    [[nodiscard]] bool slideActive() const { return m_slide.active(); }
    // The slide runs to a decided end: active() is already the workspace it lands on.
    [[nodiscard]] bool slideSettling() const { return m_slide.phase() == decltype(m_slide)::Phase::Settling; }
    // The running slide shows this workspace, or lands on it.
    [[nodiscard]] bool slideShows(const Workspace* workspace) const {
      const Slide* slide = m_slide.data();
      return slide != nullptr && std::ranges::find(slide->shown, workspace) != slide->shown.end();
    }
    // Where the slide sits, in steps from its base: the active workspace when a gesture has just begun it. A gesture
    // that starts mid-settle picks the slide up here instead of snapping it to an end first.
    [[nodiscard]] double slideProgress() const { return m_slide.active() ? m_slide.data()->progress : 0.0; }
    // The workspace `steps` from the slide's base; null past the ends, or without a slide.
    [[nodiscard]] Workspace* slideStep(int steps) const {
      return m_slide.active() ? slideLane(*m_slide.data(), steps) : nullptr;
    }
    // The slide as the workspace_slide IPC event reports it: the two workspaces it is between, and the fraction of the
    // way from `from` to `to`. Idle reports the active workspace at 0.
    struct SlideReport {
      std::string_view phase;
      const Workspace* from = nullptr;
      const Workspace* to = nullptr;
      double progress = 0;
    };
    [[nodiscard]] SlideReport slideReport() const;
    // A gesture takes the slide over, or starts one, with the active workspace as its base.
    bool slideBegin(bool includePrev, bool includeNext);
    void slideApply(double progress);
    // Settle onto `delta` steps from the base. `velocity` is what the gesture still had when it was released, in steps
    // per second, and starts the settle from that speed instead of from rest; callers that are not a gesture pass 0.
    void slideSettle(int delta, double velocity = 0);
    void slideFinish();
    // Ends the slide for the overview, whose filmstrip carries it on: where it was, in rows from the active workspace,
    // and its speed in rows per second. Nothing when no slide moved along the row.
    struct SlidePick {
      double offset = 0;
      double velocity = 0;
    };
    [[nodiscard]] std::optional<SlidePick> pickSlide();
    void sendSlideFrameDone(timespec* now) const;
    // Refresh the native pair bindings and shader inputs before output composition.
    void refreshReveal();
    [[nodiscard]] wlr_scene_node* revealRoot(bool incoming) const;
    [[nodiscard]] bool revealActive() const { return m_slide.active() && m_slide.data()->reveal != nullptr; }
    // Workspaces that carry the reveal binding but are no longer in the slide; 0 unless a binding leaked.
    [[nodiscard]] size_t revealBoundOutsideSlide() const;
    void abandonReveal();
    void cancelReveal();
    // Advances the workspace slide; returns true while it is still running.
    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Workspaces; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    [[nodiscard]] bool animatesOn(const Output* output) const override { return m_output == output; }

  private:
    std::unique_ptr<Workspace> createConfiguredWorkspace(ResolvedWorkspace workspace, size_t index);
    std::string nextWorkspaceId();
    Workspace* appendDynamicWorkspace();
    Workspace* prependDynamicWorkspace();
    void reconcileDynamicNames(const std::vector<ResolvedWorkspace>& resolved);
    void refreshWorkspaceMetadata();
    bool pruneDisplacedWorkspaces();

    // The workspace a reveal at `progress` shows coming in; the previous one when progress is held at the base.
    [[nodiscard]] Workspace* revealIncoming(double progress) const;

    struct Slide {
      Workspace* base = nullptr;
      // The view slides along the row of workspaces, `progress` steps from the base's place in it. A reveal instead
      // blends the base with `previous` at -1 or `next` at 1, whatever their places are.
      bool row = true;
      Workspace* previous = nullptr;
      Workspace* next = nullptr;
      double extent = 0;
      double step = 0; // from one workspace to the next: the extent and what the gap between them still needs
      double progress = 0;
      // The workspaces in the switch transition: those on screen, and the one the slide lands on.
      std::vector<Workspace*> shown;
      fx_effect_shader* reveal = nullptr;
      std::optional<EffectPreset> revealPreset;
      AnimationTransition transition{};
      // Every workspace refreshReveal bound; only unbindReveal takes one off.
      std::vector<Workspace*> revealBound;
    };
    // A workspace slide shows the neighbours' windows: frozen apps thaw while one runs.
    class ThawHold {
    public:
      explicit ThawHold(ActivityPort* activity);
      ThawHold(ThawHold&& other) noexcept : m_activity(std::exchange(other.m_activity, nullptr)) {}
      ThawHold& operator=(ThawHold&&) = delete;
      ThawHold(const ThawHold&) = delete;
      ThawHold& operator=(const ThawHold&) = delete;
      ~ThawHold();

    private:
      ActivityPort* m_activity = nullptr;
    };
    void beginReveal(Slide& slide);
    static void unbindReveal(Slide& slide, Workspace* workspace);
    [[nodiscard]] double slideExtent() const;
    [[nodiscard]] double slideStep() const;
    [[nodiscard]] Workspace* slideLane(const Slide& slide, int lane) const;
    [[nodiscard]] static int slideLaneOf(const Slide& slide, const Workspace* workspace);
    // Whether any of a workspace `away` steps from the view is on screen.
    [[nodiscard]] static bool slideVisible(const Slide& slide, double away);
    void slidePlace(const Slide& slide, Workspace* workspace);
    void slideEnter(Slide& slide, Workspace* workspace);
    static void slideLeave(Slide& slide, Workspace* workspace);
    // Drops the workspaces that are off screen and not on the way to `target`.
    void slidePrune(Slide& slide, double target);
    // Settles a slide in the Settling phase on `lane`, whose workspace becomes the active one.
    void slideTo(int lane, double velocity);
    // Sends the running slide to `workspace` from the position and speed on screen; false when it cannot show it.
    bool slideRetarget(Workspace* workspace);

    const ModelContext& m_model;
    Output* m_output = nullptr;
    wlr_ext_workspace_group_handle_v1* m_handle = nullptr;
    Workspace* m_active = nullptr;
    Workspace* m_previous = nullptr;
    bool m_dynamic = false;
    size_t m_omittedConfiguredNames = 0;
    WorkspaceAxis m_workspaceAxis = WorkspaceAxis::Vertical;
    uint32_t m_nextHandleSerial = 1;
    std::vector<std::unique_ptr<Workspace>> m_workspaces;
    AnimatedValue m_slideAnim;
    SlideMode<Slide, ThawHold> m_slide;
    // Touchpads report faster than the display: the workspace_slide IPC event goes out once per animation tick.
    bool m_slideEventPending = false;
  };

  // Named workspaces on enabled outputs, with native local names taking precedence over displaced ones. A qualifier
  // for an unavailable output identifies a displaced workspace's original output; positions remain output-local.
  [[nodiscard]] std::expected<Workspace*, std::string> workspaceNamed(
      const Screens& screens, std::string_view name, WorkspaceGroup* preferred = nullptr, std::string_view output = {}
  );

} // namespace andromeda
