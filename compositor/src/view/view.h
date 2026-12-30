#pragma once
#include "agent/change_map.h"
#include "config/window_position.h"
#include "core/animation.h"
#include "layout/layout.h"
#include "layout/layout_motion.h"
#include "layout/layout_settings.h"
#include "layout/tab_state.h"
#include "qos/policy.h"
#include "scene/appearance_settings.h"
#include "scene/node.h"
#include "scene/ssd_frame_geometry.h"
#include "util/tracked.h"
#include "view/agent_mark.h"
#include "view/chrome_attachment.h"
#include "view/commit_look.h"
#include "view/configure_state.h"
#include "view/decoration.h"
#include "view/deferred_activation.h"
#include "view/deferred_unfullscreen.h"
#include "view/drag_physics.h"
#include "view/effects.h"
#include "view/first_map_launch_receipt.h"
#include "view/floating.h"
#include "view/frame_limit.h"
#include "view/placement_state.h"
#include "view/presence.h"
#include "view/presentation.h"
#include "view/snap.h"
#include "view/view_visibility.h"
#include "view/window_rule.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <variant>
#include <vector>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}
struct wlr_ext_foreign_toplevel_handle_v1;
struct wlr_ext_image_capture_source_v1;
struct wlr_foreign_toplevel_handle_v1;
struct wlr_output;
struct wlr_scene;
struct wlr_scene_tree;
struct wlr_scene_rect;
struct wlr_subsurface;
struct wlr_surface;
struct wlr_xdg_popup;
struct wlr_xdg_dialog_v1;
struct wlr_xdg_toplevel;
struct wlr_xwayland_surface;
struct wlr_xwayland_surface_configure_event;

namespace andromeda {

  class CloseSnapshots;
  class Server;
  struct FadeFacts;
  class SsdFrame;
  class ScratchpadManager;
  class ColorManager;
  class Workspace;
  enum class LayoutAttachOrigin;
  struct WorkspaceLaunchAnchor;
  struct DisplacedWorkspace;
  struct SizeHints;
  struct ToplevelThumbnailSource;
  struct XwaylandRegion;

  // A float that opened maximized has no box from before: it returns to the size its client picks, placed as a new
  // float.
  struct ClientSizedRestore {};
  // What a float returns to when it leaves maximize or a snap.
  using FloatRestore = std::variant<wlr_box, ClientSizedRestore>;

  class View : public SceneNode, public Animatable, public Trackable {
  public:
    View(Server& server, wlr_xdg_toplevel* toplevel);
    View(Server& server, wlr_xwayland_surface* xsurface);
    ~View();

    View(const View&) = delete;
    View& operator=(const View&) = delete;

    // The shell role behind this window: exactly one of these is non-null.
    [[nodiscard]] wlr_xdg_toplevel* toplevel() const { return m_toplevel; }
    [[nodiscard]] wlr_xwayland_surface* xwaylandSurface() const { return m_xsurface; }
    [[nodiscard]] bool xwayland() const { return m_xsurface != nullptr; }
    // X pixels per layout unit in an X11 window: the scale of its output when X11 clients see outputs at their
    // physical resolution, else 1.
    [[nodiscard]] double xwaylandScale() const { return m_xScale; }
    [[nodiscard]] wlr_surface* rootSurface() const;
    // Null when the client has not set one. X11 windows report their WM_CLASS class as the app id.
    [[nodiscard]] const char* title() const;
    [[nodiscard]] const char* appId() const;
    // general.honor_restored_maximize, always on for our own apps (dev.andromeda.*): they restore their state.
    [[nodiscard]] bool honorsRestoredMaximize() const;
    // Role state. For xdg toplevels `scheduled` is what the next configure carries and `current` what the client
    // acknowledged; an X11 window has no acknowledgement, so both read the state last sent to it.
    [[nodiscard]] bool scheduledFullscreen() const;
    [[nodiscard]] bool currentFullscreen() const;
    [[nodiscard]] bool scheduledMaximized() const;
    [[nodiscard]] bool currentMaximized() const;
    [[nodiscard]] bool scheduledActivated() const;
    [[nodiscard]] bool acceptsKeyboardFocus() const;
    // An X11 utility window transient for another window whose WM_HINTS refuse keyboard input, such as a completion
    // list. It never takes the keyboard from its parent and opens where its client placed it.
    [[nodiscard]] bool passiveXwaylandUtility() const;
    void setActivatedState(bool activated);
    // Take X input focus back for an X11 window that stayed activated while one of its menus held it; a no-op for xdg
    // toplevels.
    void reclaimXwaylandFocus();
    // Tell the client nothing of it is visible, so it can stop drawing and animating; a no-op for X11 windows.
    void setSuspendedState(bool suspended);
    // True once the client has been sent the suspended state; always false for X11 windows and xdg clients older than
    // version 6, which cannot receive it.
    [[nodiscard]] bool suspended() const;
    // True while a mapped window owes the latest configure. Always false for X11 windows, which acknowledge nothing.
    [[nodiscard]] bool configureOutstanding() const { return configureOwed(m_configureState); }
    [[nodiscard]] ConfigureState configureState() const { return m_configureState; }
    // True while the shared scene draws the window: its frame and every ancestor are enabled.
    [[nodiscard]] bool presented() const;
    // True when every output the window overlaps is powered off, or, overlapping none, its current output is.
    [[nodiscard]] bool outputsOff() const;
    // True when the scene draws no pixel of the window or its popups (no buffer has an output) on live outputs.
    [[nodiscard]] bool culledOnScene() const;
    // True when holds is true for every output the window overlaps, or, overlapping none, for its current output.
    [[nodiscard]] bool everyOutputUnder(bool (*holds)(const Output&)) const;
    // True while a surface of the window waits for a wl_surface.frame callback.
    [[nodiscard]] bool framePending() const;
    // Recomputes the presence facts and suspends or resumes the window from them; QoS hears of a change. Callers
    // schedule it through Server::scheduleSuspensionSync.
    void syncPresence();
    // The facts syncPresence last found, for X11 windows too. Every visibility export reads these.
    [[nodiscard]] PresenceFacts presenceFacts() const { return mapped() ? m_presence : PresenceFacts{}; }
    [[nodiscard]] qos::Rule qosRule() const { return m_qosRule; }
    void setFullscreenState(bool fullscreen);
    void setMaximizedState(bool maximized);
    void requestClose();
    [[nodiscard]] std::expected<void, std::string> killClient();
    // The client's window geometry in surface-local coordinates.
    [[nodiscard]] wlr_box geometryBox() const;
    [[nodiscard]] SizeHints sizeHints() const;
    struct ClientSize {
      int width = 0;
      int height = 0;
    };
    // The size the compositor last configured (0 before any configure), and the size the client last committed to.
    [[nodiscard]] ClientSize scheduledSize() const;
    [[nodiscard]] ClientSize currentSize() const;
    using SurfaceIterator = void (*)(wlr_surface* surface, int sx, int sy, void* data);
    // Every surface of the window, and every xdg popup surface under it (X11 menus are separate windows).
    void forEachSurface(SurfaceIterator iterator, void* data) const;
    void forEachPopupSurface(SurfaceIterator iterator, void* data) const;
    [[nodiscard]] const std::optional<std::string>& xdgTag() const { return m_xdgTag; }
    // The themed icon name from xdg-toplevel-icon; empty without one.
    [[nodiscard]] const std::string& iconName() const { return m_iconName; }
    [[nodiscard]] ContentType contentType() const { return m_contentType; }
    // The view's frame: it carries the position, parent, stacking order, and visibility of the whole window. Its
    // content tree (surfaces, borders, backdrop, blur, and animation effects) sits at (0, 0) inside it, above the
    // shadow.
    [[nodiscard]] wlr_scene_tree* sceneTree() const { return m_sceneTree; }
    // Refreshes the animation and persistent effect slots on the view's own trees, or on an overview card's `target`,
    // `border`, and `surface`, gated by `gate` and driven by `cardOutput`.
    void syncAnimationEffects(
        wlr_scene_tree* target = nullptr, wlr_scene_node* border = nullptr, wlr_scene_node* surface = nullptr,
        const BorderEffectGate* gate = nullptr, Output* cardOutput = nullptr, float scale = 1.0F
    );
    [[nodiscard]] ViewEffects& effects() { return m_effects; }
    // True when a border or window effect that follows the clock can be on this window.
    [[nodiscard]] bool persistentEffects() const;
    [[nodiscard]] EffectSlot& effectSlot(EffectKind kind) { return m_effects.slot(kind); }
    [[nodiscard]] const EffectSlot& effectSlot(EffectKind kind) const { return m_effects.slot(kind); }
    [[nodiscard]] bool effectSelectionPending() const { return m_effectSelectionIdle != nullptr; }
    void refreshEffectSelection();
    [[nodiscard]] wlr_scene_tree* captureTree() const;
    // The bounded sources of andromeda_toplevel_thumbnail_manager_v1 on this window's capture tree.
    void addThumbnailSource(ToplevelThumbnailSource* source) { m_thumbnailSources.push_back(source); }
    void removeThumbnailSource(ToplevelThumbnailSource* source) { std::erase(m_thumbnailSources, source); }
    // `source` is this window's full-size source or one of its thumbnail sources.
    [[nodiscard]] bool capturesFrom(const wlr_ext_image_capture_source_v1* source) const;
    // Hides the capture tree behind a black rectangle of the window's size, so a window capture shows no content,
    // while any mapped surface of the window (its subsurfaces and popups included) is secure (dsk_surface_v1.set_secure).
    void refreshCaptureHidden();
    struct ChangeReport {
      struct Popup {
        wlr_box box{}; // in the content box, which it can leave
        bool changed = false;
      };
      agent::Changes changes;
      std::vector<Popup> popups;
      int width = 0;
      int height = 0;
      uint32_t quietMs = 0;
    };
    // What changed in the content box since the `rev` of an earlier report; 0 for the first look.
    [[nodiscard]] ChangeReport observeChanges(uint64_t since);
    // Whether places in the window still mean what a reader saw at `rev`: nobody resized it, no menu or popup of it
    // opened, moved or closed, and no dialog of it opened or closed since. A change of its content does not count.
    [[nodiscard]] bool placesHoldSince(uint64_t rev);
    // dsk_surface_v1.set_capture_excluded: output captures leave the window and its shadow out.
    void setCaptureExcluded(bool excluded);
    // The last refreshCaptureHidden result; IPC windows report it as capture_blocked (the share picker's lock tile).
    [[nodiscard]] bool captureBlocked() const { return m_captureBlocked; }
    // Watches a popup's surface tree, so a subsurface that maps or unmaps in it refreshes the capture.
    void watchPopupSurfaceTree(wlr_surface* popup) {
      watchViewSurfaceTree(popup);
      noteChanges(nullptr);
    }
    [[nodiscard]] bool mapped() const { return m_lifecycle != Lifecycle::Unmapped; }
    // The pid of the application process, or -1 when it is unknown (an X11 client that sets no _NET_WM_PID).
    [[nodiscard]] pid_t pid() const;
    // An attached dialog reports its placement root's workspace, output, visibility, and pinned state.
    [[nodiscard]] Workspace* workspace() const {
      return m_attachedTo != nullptr ? m_attachedTo->workspace() : m_workspace;
    }
    // The output currently presenting this view. Unassigned views follow the
    // preferred output until they are attached to a workspace.
    [[nodiscard]] Output* currentOutput() const;
    // Buffers the client committed on `surface` of this window since it was mapped: the client's own frame rate.
    [[nodiscard]] uint64_t clientFrames(const wlr_surface* surface) const;
#ifdef ANDROMEDA_TEST_IPC
    // Commits that laid the frame around the content out again.
    [[nodiscard]] uint64_t commitPresentations() const { return m_commitPresentations; }
#endif
    // The last frames of a game, of its surface that draws the most. None for other windows.
    [[nodiscard]] const FrameTimes* frameTimes() const;
    // Frames a second this window may draw at most; 0: no limit. One set for this window goes before the rule's.
    [[nodiscard]] double frameLimit();
    // A window rule sets one, whichever goes first.
    [[nodiscard]] bool frameLimitRuled();
    // nullopt: the rule's again.
    void setFrameLimit(std::optional<double> framesPerSecond) { m_frameLimit = framesPerSecond; }
    // Shows a fullscreen window smaller, in `box` on its output, without telling it; nullopt: over the whole output.
    void setAside(const std::optional<wlr_box>& box);
    [[nodiscard]] bool aside() const { return m_aside.has_value(); }
    // Effective optional window-rule override used by tearing diagnostics.
    [[nodiscard]] std::optional<bool> tearingRuleOverride();
    // Whether the window is a game (view/game_identity.h). The process and the desktop entry are read once per app id.
    [[nodiscard]] bool game();
    [[nodiscard]] bool confinePointer();
    // What a window rule multiplies a touchpad's scrolling by; without one the app's own scale applies (FingerScroll).
    [[nodiscard]] std::optional<double> touchpadScrollFactor();
    [[nodiscard]] bool allowsShortcutsInhibit();
    // A `background_render` rule applies, or the window declares the `game` content type: while hidden, the window
    // stays unsuspended and gets frame callbacks at its output's refresh rate. So does one that an agent works in.
    [[nodiscard]] bool backgroundRender() const {
      return m_backgroundRender || m_agentWorks || m_contentType == ContentType::Game;
    }
    void setAgentWorks(bool works);
    // The mark of a window shared with an agent; none takes it away.
    void setAgentMark(const std::optional<AgentMark::Look>& look);
    [[nodiscard]] AgentMark* agentMark() const { return m_agentMark.get(); }
    [[nodiscard]] bool onActiveWorkspace() const {
      return m_attachedTo != nullptr ? m_attachedTo->onActiveWorkspace() : m_onActiveWorkspace;
    }
    [[nodiscard]] bool tiled() const { return m_placement.arrangement == Arrangement::Tiled; }
    [[nodiscard]] bool floating() const { return !tiled(); }
    [[nodiscard]] bool layoutFloated() const {
      return m_placement.arrangement == Arrangement::LayoutFloated
          || (m_placement.arrangement == Arrangement::Pinned && m_placement.unpinTo == Arrangement::LayoutFloated);
    }
    [[nodiscard]] bool isAloneInLayout() const;
    [[nodiscard]] bool isOnlyWindowOnWorkspace() const;
    [[nodiscard]] const std::optional<std::string>& namedScrollingColumnName() const {
      return m_namedScrollingColumnName;
    }
    [[nodiscard]] std::optional<int> namedScrollingColumnOrder() const { return m_namedScrollingColumnOrder; }
    [[nodiscard]] bool pinned() const {
      return m_attachedTo != nullptr ? m_attachedTo->pinned() : m_placement.arrangement == Arrangement::Pinned;
    }
    // True when unpinning puts the window back in the tiled layout, because
    // that is where it was pinned from.
    [[nodiscard]] bool restoresTiledOnUnpin() const { return m_placement.unpinTo == Arrangement::Tiled; }
    [[nodiscard]] bool maximizedToEdges() const { return m_placement.fit == Fit::EdgeMaximized; }
    [[nodiscard]] bool floatingMaximized() const {
      return m_placement.fit == Fit::FloatMaximized || (m_placement.fit == Fit::EdgeMaximized && floating());
    }
    // Fullscreen for layout purposes follows the state already scheduled for the next configure.
    [[nodiscard]] bool layoutFullscreen() const;
    [[nodiscard]] bool urgent() const { return m_urgent; }
    // This window or a dialog attached to it is urgent.
    [[nodiscard]] bool wantsAttention() const;
    // The mapped window the client named as this one's parent (xdg parent or X11 WM_TRANSIENT_FOR), or null.
    [[nodiscard]] View* shellParent() const;
    // Modal dialog attachment. An attached dialog has no placement of its own: it lives inside the window it is
    // attached to, which holds its workspace, output, and visibility.
    [[nodiscard]] bool attached() const { return m_attachedTo != nullptr; }
    // The dialogs attached to this window, oldest first.
    [[nodiscard]] std::span<View* const> attachments() const { return m_attachments; }
    // The window at the bottom of this one's attachment chain, which is where its placement lives; itself when it is
    // not attached.
    [[nodiscard]] View* placementRoot();
    [[nodiscard]] const View* placementRoot() const;
    // The window that takes this one's input: its topmost attached dialog, recursively; itself when none is attached.
    [[nodiscard]] View* inputDelegate();
    // A window with a dialog attached is shaded and gets no input of its own.
    [[nodiscard]] bool blocked() const { return !m_attachments.empty(); }
    // The toplevel's xdg-dialog-v1 object. Its modality can change or go away while the window is mapped.
    void setDialog(wlr_xdg_dialog_v1* dialog);
    // The window id the ext-foreign-toplevel protocol hands to clients, which the IPC surface reuses verbatim for its
    // own window identity. Null only while no ext handle exists (the handle lives for the whole map lifetime).
    [[nodiscard]] const char* extForeignIdentifier() const {
      return m_extForeign != nullptr ? m_extForeign->identifier : nullptr;
    }
    // The dock icon box (layout coordinates) minimize shrinks into and restore grows from; nullopt forgets it.
    void setDockIconBox(std::optional<wlr_box> box) { m_dockIconBox = box; }
    // Seat-global activation, tracked independently of the per-workspace focus
    // state the IPC `focused` field reports.
    [[nodiscard]] bool activated() const { return m_activated; }
    // Grows each time the view takes seat focus; the largest value is the most recently focused view.
    [[nodiscard]] std::uint64_t focusSerial() const { return m_focusSerial; }
    // Window-geometry box the client has pixels for: its committed geometry, widened towards the size this view was
    // configured to when the surface already holds those pixels. A tiled client that acks a configure and redraws
    // without updating set_window_geometry would otherwise be presented, and cropped, at its old size.
    [[nodiscard]] wlr_box committedContentBox() const;
    [[nodiscard]] int presentedWidth(const wlr_box& target) const;
    [[nodiscard]] int presentedHeight(const wlr_box& target) const;
    // Canonical box currently presented by this view. The normal scene and overview cards both project this state, so
    // position and size transitions cannot diverge between the two render paths.
    [[nodiscard]] const wlr_box& presentedBox() const { return m_presentedBox; }
    [[nodiscard]] float presentedOpacity() const { return effectiveOpacity(); }
    // The drop shadow the scene draws for this view, and whether it sits in the workspace's tile shadow layer rather
    // than under the view's own frame. Overview cards mirror it so they match the window they swap with.
    [[nodiscard]] const wlr_scene_shadow* shadowNode() const { return m_decoration.shadowNode(); }
    [[nodiscard]] bool shadowPooled() const { return m_decoration.shadowPooled(); }
    // Border colors after this window's rule overrides; overview cards draw with the same ones.
    [[nodiscard]] const ColorSettings::Border& borderColors() const { return m_decoration.borderColors(); }
    // Border widths and corner_radius after this window's rule overrides; overview cards draw with the same ones.
    void setXdgDecorationPreference(std::optional<bool> serverSide);
    void setLegacyDecorationPreference(std::optional<bool> serverSide);
    [[nodiscard]] int titleBarHeight() const;
    void syncSsdFrame();
    [[nodiscard]] SsdFramePoint ssdFramePointAt(double lx, double ly) const;
    // A title-bar button's cell in layout coordinates; empty without a server-side title bar or that button.
    [[nodiscard]] std::optional<wlr_box> ssdButtonBox(TitleBarButton button) const;
    [[nodiscard]] SsdFrame* ssdFrame() const { return m_ssdFrame.get(); }
    // The title bar that belongs to this window's own picture, drawn under `parent` as the window shows it at rest;
    // null without one.
    [[nodiscard]] std::unique_ptr<ViewChromeAttachment> makeStillTitleBar(wlr_scene_tree* parent, float scale) const;
    // Radius of the window's corners inside its border.
    [[nodiscard]] int contentCornerRadius() const { return surfaceRadius(); }
    [[nodiscard]] int decorationBorderWidth() const { return m_decoration.borderWidth(); }
    [[nodiscard]] int decorationOuterBorderWidth() const { return m_decoration.outerBorderWidth(); }
    [[nodiscard]] int decorationCornerRadius() const { return m_decoration.cornerRadius(); }
    // Padding of this window's border preset, 0 without one.
    [[nodiscard]] int borderEffectPadding() const { return m_effects.borderPadding(); }
    // Opacity multiplier the overview applies to windows it leaves on screen (pinned ones) while it opens and closes.
    void setOverviewOpacity(float opacity);
    // Peek (dsk_shell_v1 peek): fades this window out while the shell shows other windows over the desktop, and back in
    // when the peek ends. A window that is not shown snaps, so it never wakes frames on a hidden workspace.
    void setPeekHidden(bool hidden);
    // The peek fade reached its target: the window's glass follows its final opacity.
    void peekFadeSettled();
    // The window an attached dialog sits in, or nullptr.
    [[nodiscard]] View* attachedTo() const { return m_attachedTo; }
    [[nodiscard]] wlr_scene_tree* homeTree() const;
    // The toplevel view owning `surface` after walking xdg popup parents, or
    // nullptr when the surface is not under a view (layer surfaces, cursors).
    static View* fromSurface(wlr_surface* surface);

    // Mechanism only: applies seat keyboard, activation chrome, and raise. Policy lives in Server::focusView; do not
    // call from input/event code. `withKeyboard` is false while overview owns the seat: chrome and activation still
    // update, the keyboard enter is deferred to the close.
    // `raise` lifts the view to the top of its stack; a hover that only focuses passes false so the visual order
    // keeps the window the pointer swept across underneath.
    void applySeatFocus(bool withKeyboard = true, bool raise = true);
    void setForeignActivated(bool activated);
    // The X screen moved relative to the layout: send an X11 window its geometry again.
    void resyncXwaylandGeometry();
    // The shell role is gone: tears the view down and removes it from the server, which deletes it.
    void roleDestroyed();
    void setUrgent(bool urgent);
    // Tells the workspace and the tab bar that hold this window, or the one it is attached to, that its urgency changed.
    void announceUrgency();
    // Activation can arrive after the XDG role exists but before its first buffer. Preserve its provenance until map,
    // when the window's final metadata is available for rule matching.
    void deferActivation(bool trusted, ActivationContext origin);
    // For a request that an agent's input made, before the window is mapped.
    void deferBackgroundActivation();
    // Focus ring only. Public alongside setForeignActivated because both are
    // activation chrome the focus manager drives from outside.
    void setBorderFocused(bool focused);
    // Jump the focus border color and unfocused dim to their targets. For views revealed after focus changed while
    // they were hidden, so the reveal does not replay the transition.
    void settleFocusChrome();
    void setWorkspace(Workspace* workspace, bool attachToLayout = true);
    void setWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin);
    // A move the user asked for: the view belongs where it lands, and any displaced home is dropped.
    void moveToWorkspace(Workspace* workspace, bool attachToLayout = true);
    void moveToWorkspace(Workspace* workspace, bool attachToLayout, LayoutAttachOrigin origin);
    void detachWorkspace();

    // The output, workspace, and layout member to restore after output loss.
    // A still-live refuge output records its native members before displaced
    // windows enter, so its own layout cannot be polluted by the evacuation.
    // The snapshot itself never owns a View pointer.
    struct DisplacedHome {
      std::string outputName;
      std::string workspaceName;
      size_t workspaceIndex = 0;
      bool workspaceNamed = false;
      std::shared_ptr<const LayoutSnapshot> layoutSnapshot;
      LayoutMemberId layoutMember = 0;
      bool ownsNamedScrollingColumnExtent = false;
      // A late owner width can settle while this window is temporarily attached
      // to another output. Replay it after restoring the captured home layout.
      std::optional<int> pendingNamedScrollingColumnExtentPx;
      std::optional<double> pendingNamedScrollingColumnExtent;
      std::optional<LayoutMode> layoutModeOverride;
      // Position relative to the full logical output. Unlike the ordinary
      // usable-area memory, this stays stable while a returning panel has not
      // recreated its exclusive zone yet.
      std::optional<std::array<double, 2>> floatingOutputPosition;
      uint64_t configGeneration = 0;
      // True while this view is still at home and only carries a clean
      // snapshot taken before foreign refugees entered its layout.
      bool layoutProtectionOnly = false;
      std::shared_ptr<const DisplacedWorkspace> workspaceOrigin;
    };
    [[nodiscard]] const std::optional<DisplacedHome>& displacedHome() const { return m_displacedHome; }
    void markDisplaced(DisplacedHome home) { m_displacedHome = std::move(home); }
    void clearDisplaced() { m_displacedHome.reset(); }

    void setOnActiveWorkspace(bool active);
    // A member of a tabbed column other than the one it shows. It keeps its layout slot and stays mapped and configured
    // at that size, but its frame stays disabled whatever else asks to enable it.
    void setTabHidden(bool hidden);
    [[nodiscard]] bool tabHidden() const { return m_tabHidden; }
    // Minimized: hidden, but keeping its workspace, floating box, stacking slot, and taskbar entries. Focusing the
    // window shows it again.
    [[nodiscard]] bool minimized() const { return m_minimized; }
    [[nodiscard]] bool notResponding() const noexcept { return m_notResponding; }
    void setNotResponding(bool notResponding);
    // Pings the client; a missed ping marks the window not responding (windows IPC, Activity, session end).
    void ping();
    // Only a mapped, unattached window on a workspace can be minimized; pinned and scratchpad windows cannot. A tiled
    // window leaves its layout while minimized and returns to the same place.
    [[nodiscard]] bool minimizable() const;
    // Hide or show without checking eligibility. Hiding the focused window hands focus to a replacement.
    void setMinimized(bool minimized);
    // Minimize when eligible and not fullscreen or grabbed. True when the window is minimized afterwards.
    bool requestMinimize();
    // Orders minimized windows by when they were hidden; larger is more recent.
    [[nodiscard]] uint64_t minimizeSerial() const { return m_minimizeSerial; }
    // True while nothing may show the frame: a tiled opener waiting for the arrange that places it, a hidden tab, or a
    // minimized window.
    [[nodiscard]] bool presentationSuppressed() const {
      return m_lifecycle == Lifecycle::OpeningDeferred || m_tabHidden || m_minimized;
    }
    [[nodiscard]] Lifecycle lifecycle() const { return m_lifecycle; }
    // Whether the frame draws; the node is enabled exactly when this holds.
    [[nodiscard]] bool shown() const { return visibility().shown(); }
    // Chrome carried beside the borders, its scene nodes under chromeParent(). Replacing it destroys the previous one.
    void setChromeAttachment(std::unique_ptr<ViewChromeAttachment> attachment);
    [[nodiscard]] ViewChromeAttachment* chromeAttachment() const { return m_chromeAttachment.get(); }
    [[nodiscard]] wlr_scene_tree* chromeParent() const { return m_contentTree; }
    // Scratchpad membership: selects the scratchpad border palette and animation event, and matches is_scratchpad.
    void setInScratchpad(bool scratchpad);
    void animateTo(int x, int y);
    // Continues a running animateTo on `spring` at this speed, px per second.
    void carryPosition(const SpringConfig& spring, double speedX, double speedY);
    void setPosition(int x, int y);
    // The on-screen keyboard's lift (KeyboardLift): the frame is shown this many pixels higher than its place. It is an
    // offset of the scene node alone: layoutX() and layoutY(), what is saved and what the client is told keep the place.
    [[nodiscard]] bool liftable() const;
    void setLift(int pixels);
    [[nodiscard]] int lift() const { return m_liftShift; }
    [[nodiscard]] bool liftSettled() const { return !m_lift.animating(); }
    // Makes the place shown the window's place and ends the lift, for a move by hand. Returns how far it was lifted.
    int adoptLift();
    // True once a placement has put the node somewhere; an unpositioned tile is opening and has no `from` box.
    [[nodiscard]] bool positioned() const { return m_positioned; }
    // Record the authoritative layout slot origin without moving the node. An established view's workspace motion or an
    // opening lifecycle presentation carries the scene node there.
    void setLayoutTarget(int x, int y);
    // Per-frame presentation of a layout-assigned tiled slot. Remembers the unscaled logical box underneath an
    // opening popin or zoom.
    void presentTiledBox(const wlr_box& box);
    // Present `box` carrying whatever opening inset is running: position the node, adopt the presented size, refresh
    // the derived chrome. Width and height are clamped to at least 1.
    void presentBox(const wlr_box& box);
    // Keep a fresh tiled opener invisible from map until the admitting arrange places it. Resuming starts a fresh
    // windows_in at that slot.
    void deferTiledOpening();
    void resumeTiledOpening();
    // Reveal a fresh tiled opener without windows_in: the layout motion slides it in from the side its slot opens on.
    void slideTiledOpening();
    [[nodiscard]] bool tiledOpeningDeferred() const { return m_lifecycle == Lifecycle::OpeningDeferred; }
    // windows_move owns this view's box until endLayoutMotion, which draws the client buffer 1:1 cropped to the box.
    // `direction` feeds its custom shader. `arrives`: the motion brings the view onto its output from outside it.
    void beginLayoutMotion(float direction, MotionAnchor anchor, bool arrives);
    // Finish at the workspace target without falling back to an older committed client buffer. If the configure that
    // supplies the target buffer is still outstanding, compositor presentation remains authoritative until it lands.
    void completeLayoutMotion(const wlr_box& target);
    void endLayoutMotion();
    // Show the frame on screen now in place of the live surfaces while the box goes from `from` to `to`.
    void holdFrameForResize(const wlr_box& from, const wlr_box& to, bool waits);
    void startResizeSlide();
    // Show the redrawn frame once the box is as good as at rest, not only after the slide's long still tail.
    void handOverHeldFrame(const wlr_box& box, const wlr_box& target);
    void releaseHeldFrame();
    // A held frame hides the surfaces from the scene, which then stops pacing their client.
    void paceBehindHeldFrame(timespec* now) const;
    // The pointer let go of a tiled resize: keep the box until the client has drawn at its size.
    void finishTiledResize();
    // Where the frame is now in layout coordinates, mid-animation included, without the workspace slide offset. Frames
    // sit directly under trees anchored at the layout origin (a workspace tree moves only by its slide offset), so this
    // is the frame node's own position; an attached dialog's frame sits at an offset inside its parent's.
    [[nodiscard]] int layoutX() const;
    [[nodiscard]] int layoutY() const;
    // The authoritative layout position: where the window's slot is, not where its scene node happens to be
    // mid-animation. Workspace slides and arrange reflows move nodes without touching the animation targets, so window
    // listings that order by position must read these instead.
    [[nodiscard]] int layoutTargetX() const;
    [[nodiscard]] int layoutTargetY() const;
    // The box this window is headed for: the output when fullscreen, its presented slot when tiled, which is the usable
    // area when maximized to edges, else its own position at the size it is resizing to. Valid ahead of the animation
    // that carries the node there and of the client's resize, and settles a pending arrange to get there.
    [[nodiscard]] wlr_box targetBox() const;
    // Track the pointer directly. Floating workspace moves also update the authoritative position; other drags keep
    // their layout target until release.
    void setDragPosition(int x, int y, bool updateTarget);
    // Keep at least clamp(size / 4, 10, 75) pixels per axis on-screen.
    void clampFloatingPosition();
    // keepTitleBarReachable of clampFloatingOrigin for this frame: the origin a floating placement must land at so
    // the window stays grabbable inside `usable`. Restores computed from remembered fractions go through here.
    [[nodiscard]] FloatingPoint grabbableOrigin(FloatingPoint origin, const wlr_box& usable) const;
    // The settle every drag ending runs, released or abandoned: clamp the last
    // position into the grabbable margin, animate there, remember it. Returns
    // where the window landed.
    FloatingPoint settleFloatingDrop(int x, int y);
    // clampFloatingPosition for a requested but uncommitted size, snapping an axis the size fills to the usable edge.
    // Animates, settling with the presented size.
    void clampFloatingPositionForSize(int width, int height);
    // Send a floating size configure; the pending request is the resize-action basis until committed.
    void requestFloatingSize(int width, int height);
    // The pending compositor request, else the committed geometry.
    [[nodiscard]] std::array<int, 2> floatingSize() const;
    // The current floating size and usable output extent on one axis, as
    // {size, extent}. Detached scratchpads use their assigned output.
    [[nodiscard]] std::optional<std::array<int, 2>> floatingAxisBasis(bool width) const;
    // The current floating size as a fraction of its usable output axis.
    [[nodiscard]] std::optional<double> floatingFraction(bool width) const;
    // Resize a floating view by usable-area fractions. An omitted axis keeps
    // its current pending or committed size.
    bool
    resizeFloatingFractions(const std::optional<double>& widthFraction, const std::optional<double>& heightFraction);
    // Edge-anchored floating resize: `edges` names the moving edge and the
    // opposite one stays put, so a positive `delta` (a fraction of the usable
    // extent on that axis) grows the window until the usable extent or the
    // client's size hints stop it. A fullscreen view is left alone.
    void resizeFloatingEdge(uint32_t edges, double delta);
    // The size a float episode lands on: the remembered floating size, else the
    // last size the client acked, was configured with, or was assigned.
    [[nodiscard]] std::array<int, 2> floatingRestoreSize() const;
    // The home output's areas: where a float keeps its place, and what a maximized one fills.
    [[nodiscard]] wlr_box floatingUsableArea() const;
    [[nodiscard]] wlr_box maximizedUsableArea() const;
    // `usable` less the margin a maximized tile keeps (struts, then gap and border), so the border stays on screen.
    // A client capped below that box by its maximum size keeps the capped size, centered in it. `titleBar` stands in
    // for titleBarHeight() before map, when the window's title bar mode and workspace are not set yet.
    [[nodiscard]] wlr_box floatingMaximizedBox(
        const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr, std::optional<int> titleBar = std::nullopt
    ) const;
    // The usable area inside the layout struts and the gap plus border margin; `usable` when that leaves nothing.
    [[nodiscard]] wlr_box floatingMarginArea(const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    // Put a maximized float back in the box its settings give it now, after a layout, border, strut, or usable area
    // change. Does nothing unless that box moved, so every arrange can ask.
    void refitFloatingMaximized();
    [[nodiscard]] std::optional<SnapSpot> snapSpot() const { return m_placement.snap; }
    [[nodiscard]] std::optional<wlr_box>
    floatingSnappedBox(const SnapSpot& spot, const wlr_box& usable, const ResolvedLayoutConfig* layout = nullptr) const;
    [[nodiscard]] bool canSnap() const;
    // A pointer drop can preserve its normal restore origin without moving the frame away from the release point.
    bool snapTo(const SnapSpot& spot, std::optional<FloatingPoint> restoreOrigin = std::nullopt);
    void unsnap(bool animate = true);
    void clearSnapState();
    void refitFloatingSnapped();
    // The usable area an opening window is sized against: the target output's,
    // then its full layout box, then whatever sits under the cursor. A hotplug
    // race can leave an output with no usable area computed yet.
    // `floats`: for a window that opens floating and not maximized.
    [[nodiscard]] wlr_box openingUsableArea(Output* targetOutput, bool floats) const;
    // Record the floating position as a fraction of the current usable area,
    // so a cross-output move can land the window proportionally. No-op when tiled.
    void rememberFloatingPosition();
    // Re-anchor into the (new) workspace output's usable area. Temporary fallback placement can preserve the saved
    // fraction so a displaced view still remembers its real home geometry. No-op when tiled.
    void restoreFloatingPosition(bool rememberRestored = true);
    // Moves the maximize and fullscreen restore boxes from one area to the same fraction of another, kept inside it.
    void remapRestoreBoxes(const wlr_box& from, const wlr_box& to);
    // Center the floating window on its output's usable area. False when not floating.
    bool centerFloating();
    // Place the floating window at an anchored position in its output's usable area. False when not floating.
    bool moveFloatingTo(const WindowPosition& position);
    // Shift the floating window by logical pixels, clamped to its output's usable area. False when not floating.
    bool moveFloatingBy(int deltaX, int deltaY);
    // Move the floating window to one edge of its output's usable area, inside the layout struts, gap and borders, and
    // keep its position on the other axis. False when not floating or already there.
    bool moveFloatingToEdge(wlr_edges edge);
    // Animate the presented size toward a layout-assigned size. Called by Workspace::arrange when it configures the
    // client, so the animation owns the presented size before the clip can report the final size.
    void beginResizeAnimation(int width, int height, bool allowFullscreen = false);
    // Apply the presentation state derived from the view's layout box `target`: fullscreen backdrop, presented size and
    // surface crop, borders, shadow and blur. Containment on the view's own output is the job of the output's clipped
    // scene roots, so nothing here depends on where the output edges are.
    void applyPresentation(const wlr_box& target);
    // Re-derive the surface clip from committed state alone (tile geometry when tiled, none otherwise), for the paths
    // that leave presentation-driven cropping behind: map, drag entry, drag drop.
    void resetSurfaceClip();
    void setFadeAlpha(float alpha);
    void cancelFadeAnimation();
    void cancelPositionAnimation();
    void snapPosition(int x, int y);
    void animateFadeTo(float toAlpha, int durationMs, const AnimationCurve& curve);
    [[nodiscard]] const ViewPresentation& presentation() const { return m_presentation; }
    // Size/position to the full output and drop tile clips (exclusive zones do not apply).
    void applyFullscreenLayout(bool animate = false);
    // Compositor-driven fullscreen toggle (keybind); client requests use handleRequestFullscreen.
    void toggleFullscreen();
    void applyDeferredUnfullscreen();
    void setMaximizedToEdges(bool maximized, bool animate = true);
    void toggleMaximizedToEdges();
    // Compositor-driven maximize toggle (keybind). A floating window fills its
    // output's usable area and restores to the box it had before; tiled windows
    // toggle their column's full-width state.
    void toggleMaximized();
    // Apply the maximize state a client request would carry (what a titlebar
    // double-click produces): a tiled window honors the workspace's
    // client_maximize, and a floating window keeps the default behavior
    // whatever it says. handleRequestMaximize ends here too, so the gesture and
    // a client request pick the same target. The direction is explicit because
    // the gesture computes the opposite of the current state at its second
    // press.
    void setMaximizedLikeClientRequest(bool maximized);
    // Restore a floating maximized window to its saved box before a pointer
    // move takes ownership of its position.
    void restoreMaximizedForMove(bool animate);
    // Leave maximized or edges-maximized state without restoring the pre-maximize
    // box: the caller assigns its own size next. Floating windows only; tiled
    // windows clear their full-width state through the layout.
    void dropMaximizedForResize();
    void restoreFloat(const FloatRestore& restore, bool animate);
    // The floating size a window rule gives, 0 on an axis the rule leaves to the client.
    [[nodiscard]] std::array<int, 2> ruleFloatingSize(const ResolvedWindowRule& rule, const wlr_box& usable) const;
    // Detach from the scrolling layout (float) or re-insert as a tiled column.
    // `Detached` re-tiles without inserting into the layout, for a caller that
    // places the window itself (an interactive drag drops it at its own target).
    enum class TilePlacement : uint8_t { Layout, Detached };
    void setFloating(bool floating, bool focus = true, TilePlacement placement = TilePlacement::Layout);
    void toggleFloating(bool focus = true);
    void floatForLayout();
    void adoptLayoutFloat();
    void togglePinned();
    // Restore the global pinned scene layer after temporary drag reparenting.
    void restorePinnedSceneParent();
    // Apply the pinned state: reparent to the global pinned layer, resync presentation, and notify the overview.
    void applyPinnedState();
    // Records whether the window's place shows it; the frame, and its shadow when a tile has lent it to the workspace,
    // then follow shown().
    void setNodeEnabled(bool placeShows);
    // Applies one lifecycle event; false when the transition is rejected.
    bool transitionLifecycle(LifecycleEvent event);
    // Applies one configure event with what wlroots reports now; entering a settled state wakes waiting settle requests.
    bool transitionConfigure(ConfigureEvent event);
    // Applies one placement event; false when the transition is rejected.
    bool transitionPlacement(PlacementInput input);
    // Pinned in its own placement; pinned() follows the window an attached dialog sits in.
    [[nodiscard]] bool placedPinned() const { return m_placement.arrangement == Arrangement::Pinned; }
    void syncShown();
    [[nodiscard]] WindowVisibility visibility() const {
      return {.lifecycle = m_lifecycle, .tabHidden = m_tabHidden, .minimized = m_minimized, .placeShows = m_placeShows};
    }
    void raiseToTop();
    // The only way to move the frame to another tree: a tile's shadow joins the workspace's tile shadow layer, and
    // any other window's shadow stays in the frame.
    void setSceneParent(wlr_scene_tree* parent);
    // Advances this view's animations; returns true while any is still running.
    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Views; }
    bool tickAnimations(double nowMsec) override;
    [[nodiscard]] bool hasActiveAnimations() const override;
    [[nodiscard]] bool animatesOn(const Output* output) const override;

  private:
    [[nodiscard]] CloseSnapshotId captureSnapshot(bool held);
    friend class Cursor;
    friend class ScratchpadManager;
    friend class ColorManager;
    friend class Output;
    friend class Server;
    friend class Popup;
    // Ends a move or resize by the pointer of this window where it is: one that fills the screen or takes a slot in the
    // layout no longer follows the pointer.
    void leaveGrab();
    // Size and place a maximized float in `box`, sliding there when `animate`, and remember it as its maximized box.
    void placeFloatingMaximized(const wlr_box& box, bool animate);
    friend class Overview;
    friend class Workspace;
    friend class XwaylandWindow;

    // Move the frame, and a lent shadow with it.
    void setScenePosition(int x, int y);
    [[nodiscard]] wlr_box homeArea(bool floats) const;
    // Move the frame node by the part of the lift it does not carry yet; applyLift() presents the window there too.
    void moveLift();
    void applyLift();
    // Ends the lift at once, for a window that leaves the screen or its own placement.
    void dropLift();
    // Shared by both constructors once the role pointer is set.
    void initCommon();
    // Role mechanism behind the opening and configure paths.
    [[nodiscard]] bool requestedFullscreen() const;
    // The output the client asked to be fullscreen on; null when it left the choice to the compositor.
    [[nodiscard]] Output* requestedFullscreenOutput() const;
    [[nodiscard]] bool requestedMaximized() const;
    // Send a size configure and return its serial; X11 configures carry none and return 0.
    uint32_t configureSize(int width, int height);
    // Take a size the client chose as the scheduled one, without sending a configure.
    void adoptScheduledSize(int width, int height);
    [[nodiscard]] bool configureSettled(uint32_t serial) const;
    // Retire the floating size request once the client has answered it.
    [[nodiscard]] bool retireFloatingSizeRequest();
    [[nodiscard]] bool roleInitialized() const;
    [[nodiscard]] bool openingConfigurePending() const;
    // Resend the current role state, answering a client request the compositor declined.
    void reassertRoleState();
    void setTiledState(uint32_t edges);
    // xdg resizing: an interactive resize runs (set by the cursor's resize grabs).
    void setResizingState(bool resizing);
    [[nodiscard]] bool shellParentRequested() const;
    // A window without a parent or dialog-like X11 window type opens tiled unless it has a fixed size and does not
    // request fullscreen.
    [[nodiscard]] bool looksTiled() const;
    // X11 windows are positioned by the compositor: the X server must know where the window is on screen, because
    // override-redirect menus place themselves relative to it. Deduplicated, so animation frames cost nothing.
    void sendXwaylandConfigure(int width, int height);
    void syncXwaylandConfigure();
    // How the X11 window's output maps into X coordinates.
    [[nodiscard]] XwaylandRegion xwaylandRegion() const;
    // Draws the X11 window's surface at `scale` X pixels per layout unit.
    void applyXwaylandScale(double scale);
    // Reproject the X11 bounding shape after a buffer crop, scale, commit, or ShapeNotify.
    void syncXwaylandShape();
    // An X11 length in layout units, rounded as the scene rounds the drawn surface.
    [[nodiscard]] int xToLayoutLength(int length) const;
    void handleXwaylandRequestConfigure(const wlr_xwayland_surface_configure_event* event);
    void handleXwaylandRequestActivate();
    void handleXwaylandSetHints();
    static void onXwaylandRequestConfigure(wl_listener* listener, void* data);
    static void onXwaylandRequestActivate(wl_listener* listener, void* data);
    static void onXwaylandSetHints(wl_listener* listener, void* data);
    static void onXwaylandShapeChanged(wl_listener* listener, void* data);
    // Lend the shadow to the workspace's tile shadow layer while the frame is in the tiled layer, or take it back.
    void syncShadowPool();

    enum class FullscreenExitLayout {
      Immediate,
      DeferToCaller,
    };

    struct ObservedPopup {
      const wlr_surface* surface = nullptr;
      wlr_box box{};
      uint64_t rev = 0;
    };

    struct ObservedChanges {
      agent::ChangeMap map;
      std::vector<ObservedPopup> popups;
      std::vector<const View*> dialogs; // only compared
      uint64_t placedRev = 0;           // of the last popup or dialog that opened, moved or closed
      uint64_t askedNs = 0;
      uint64_t changedNs = 0;
    };

    struct ViewSurfaceWatch {
      View* view = nullptr;
      wlr_surface* surface = nullptr;
      wlr_subsurface* subsurface = nullptr;
      ContentType contentType = ContentType::None;
      uint64_t frames = 0;
      // Where the change map last saw it, in the content box; empty while it is not mapped.
      wlr_box noted{};
      std::unique_ptr<FrameTimes> times;  // of a game
      std::unique_ptr<FrameLimit> limit; // while the window has one
      wl_listener commit{};
      wl_listener newSubsurface{};
      wl_listener subsurfaceDestroy{};
      wl_listener map{};
      wl_listener unmap{};
      wl_listener destroy{};
    };

    void paceFrame(ViewSurfaceWatch& watch);
    // Writes what `committed` drew (null: only what moved, showed or hid) to the change map, if someone observes.
    void noteChanges(wlr_surface* committed);
    void noteSurfaceBoxes();
    void notePopups(const wlr_surface* drawn);
    void noteDialogs();

    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static int onLaunchPlacementTimeout(void* data);
    static void onRootSurfaceDestroy(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onRequestMove(wl_listener* listener, void* data);
    static void onRequestResize(wl_listener* listener, void* data);
    static void onRequestMaximize(wl_listener* listener, void* data);
    static void onRequestMinimize(wl_listener* listener, void* data);
    static void onRequestWindowMenu(wl_listener* listener, void* data);
    static void onAcceptClientMaximizeRequests(void* data);
    static void onEffectSelectionIdle(void* data);
    static void onRequestFullscreen(wl_listener* listener, void* data);
    static void onSetParent(wl_listener* listener, void* data);
    static void onDialogSetModal(wl_listener* listener, void* data);
    static void onDialogDestroy(wl_listener* listener, void* data);
    static void onSetTitle(wl_listener* listener, void* data);
    static void onConfigure(wl_listener* listener, void* data);
    static void onPingTimeout(wl_listener* listener, void* data);
    static void onSetAppId(wl_listener* listener, void* data);
    static void onForeignActivate(wl_listener* listener, void* data);
    static void onForeignClose(wl_listener* listener, void* data);
    static void onForeignMinimize(wl_listener* listener, void* data);
    static void onForeignRectangle(wl_listener* listener, void* data);
    static void onForeignDestroy(wl_listener* listener, void* data);
    static void onExtForeignDestroy(wl_listener* listener, void* data);
    static void onViewSurfaceCommit(wl_listener* listener, void* data);
    static void onViewSurfaceMap(wl_listener* listener, void* data);
    static void onViewSurfaceUnmap(wl_listener* listener, void* data);
    static void onViewSurfaceNewSubsurface(wl_listener* listener, void* data);
    static void onViewSubsurfaceDestroy(wl_listener* listener, void* data);
    static void onViewSurfaceDestroy(wl_listener* listener, void* data);

    static void onCaptureSourceDestroy(wl_listener* listener, void* data);
    void handleMap();
    void handleUnmap(bool animateClose = true);
    void handleCommit(bool reconfigureOpeningState = false);
    // True while the frame waits for the client, or follows its buffer: each commit can move it then.
    [[nodiscard]] bool presentationOwed() const;
    [[nodiscard]] CommitLook::Role committedRole() const;
    void setXdgTag(std::string_view tag);
    void setIconName(std::string_view name);
    void syncContentType(wlr_surface* committedSurface = nullptr);
    void handleRequestMove(void* data);
    void handleRequestResize(void* data);
    void handleRequestMaximize();
    void handleRequestMinimize(void* data);
    void handleRequestWindowMenu(void* data);
    void setMaximized(bool maximized, bool animate = true);
    void handleRequestFullscreen();
    void recordOpeningParentRequest(bool parentRequested);
    [[nodiscard]] bool openingParented() const;
    void handleSetParent();
    void setFullscreen(bool fullscreen, FullscreenExitLayout exitLayout = FullscreenExitLayout::Immediate);
    void handleSetTitle();
    void handleSetAppId();
    void handleForeignActivate();
    void handleForeignClose();
    void handleForeignMinimize(void* data);
    void handleForeignRectangle(void* data);
    // Drop the minimized state of a window that can no longer be minimized, and offer the client and the title bar
    // minimize only while it can be.
    void syncMinimizeEligibility();
    void handleForeignDestroy();
    void handleExtForeignDestroy();
    void handleCaptureSourceDestroy();
    void dropThumbnailSources();
    void updateBorderGeometry();
    void updateBorderGeometry(int contentWidth, int contentHeight);
    [[nodiscard]] ClientSize chromeContentSize() const;
    // Lay the chrome attachment out around content of that size, which is remembered for later relayouts.
    void layoutChromeAttachment(int contentWidth, int contentHeight);
    // The title bar, tab bar and shadow at the current focus level.
    void applyFocusLevel();
    [[nodiscard]] float chromeAlpha() const {
      return (fadeComposited() ? 1.0F : m_fadeAlpha) * static_cast<float>(m_dragOpacity.current()) * overlayOpacity();
    }
    // The opacity the overview and a peek apply over everything else.
    [[nodiscard]] float overlayOpacity() const {
      return m_overviewOpacity * static_cast<float>(m_peekFade.current());
    }
    void applyCornerRadius();
    void reloadBackdropColor() { m_presentation.reloadBackdropColor(); }
    void refreshConfigChrome();
    void updateBlur();
    void updateBlur(int contentWidth, int contentHeight);
    // Backdrop probe for the window glass density (ViewDecoration::pollDensity). Returns the recheck delay in ms.
    int pollBackdrop();
    // The client's dsk glass shape over its own content (ViewDecoration::updateShapeGlass), on every commit and resize.
    void updateShapeGlass();
    [[nodiscard]] const DskSurfaceManager::State* shapeGlassState() const;
    [[nodiscard]] bool shapeGlassAnimating() const;
    [[nodiscard]] SurfaceBlurOptions blurOptions() const { return m_decoration.blurOptions(); }
    [[nodiscard]] SurfaceBlurOptions popupBlurOptions() const { return m_decoration.popupBlurOptions(); }
    // The ext-background-effect blur region a client set on `surface` (one of its popups), or null.
    [[nodiscard]] const pixman_region32_t* clientBlurRegion(wlr_surface* surface) const;
    void updateShadow();
    void updateShadow(int contentWidth, int contentHeight);
    // Show the borders and refresh everything derived from them. The four steps are always wanted together: a ring that
    // exists but was never given a geometry draws at 0x0, and the surface radius and effects follow the ring.
    void showDecorations(bool enabled);
    // Record the dimensions currently rendered by the scene. Client geometry can lag a layout configure, so
    // presentation consumers must not infer their size independently from the committed geometry.
    void trackPresentedSize(int width, int height);
    // Re-apply compositor-owned opacity to surface buffers. With opaque_fullscreen, fullscreen bypasses window-rule
    // opacity, while fades, drag opacity, focus dimming, and client-provided alpha remain active.
    [[nodiscard]] float effectiveOpacity() const;
    // A fullscreen window in this state hides everything behind it: it draws over the backdrop and skips blur. Without
    // opaque_fullscreen, rule opacity below 1, client alpha below 1, or an opaque region short of the window geometry
    // lets the desktop show through instead.
    [[nodiscard]] bool fullscreenOpaque() const;
    // The lifecycle fade runs through a whole-window shader, so buffers and borders stay opaque under it.
    [[nodiscard]] FadeFacts fadeFacts() const;
    [[nodiscard]] bool fadeComposited() const;
    [[nodiscard]] bool fadeInPlace() const;
    // Whether every output that shows the window can draw `surface` and the glass behind it at once.
    [[nodiscard]] bool joinsGlass(wlr_surface* surface) const;
    [[nodiscard]] float opacityWithoutFade() const;
    [[nodiscard]] bool shapeCoversSurface() const;
    [[nodiscard]] bool contentOpaque() const;
    void applyEffectiveOpacity();
    void watchViewSurfaceTree(wlr_surface* root, wlr_subsurface* attachment = nullptr);
    void watchViewSurface(wlr_surface* surface, wlr_subsurface* attachment);
    void clearViewSurfaceWatches();
    [[nodiscard]] CloseSnapshotId beginCloseAnimation();
    // A frozen copy of what this view shows now, held over it until CloseSnapshots::release.
    [[nodiscard]] CloseSnapshotId captureHeldSnapshot();
    // The windows_in fade (and popin or zoom scale) from transparent, as at map.
    // `from`: the launch icon's layout box a popin or zoom open grows from (rulebook P15).
    void startOpenAnimation(std::optional<wlr_box> from = std::nullopt);
    // Minimize flies a snapshot into the dock icon, when a dock set one, and leaves the window at rest behind it. A
    // restore takes a snapshot still on its way over, box, alpha and speed, else grows out of the icon.
    void minimizeIntoDock();
    void restoreFromDock();
    // The box an opening ends in, and how fast the box on screen moves (x, y, width, height, px per second).
    [[nodiscard]] wlr_box openingRestBox() const;
    [[nodiscard]] std::array<double, 4> shownSpeed() const;
    // The running m_fade fades from what a minimize snapshot still showed, not from nothing.
    [[nodiscard]] bool restoresAlpha() const {
      return m_restoreTransition != 0 && m_restoreTransition == m_fade.transitionId();
    }
    // The alpha of the opening at `nowMsec`, after m_fade ticked.
    [[nodiscard]] float openingAlpha(double nowMsec);
    void fadeDragOpacity(double opacity);
    // True while the drag opacity still moves.
    bool tickDragOpacity(double nowMsec);
    // A floating window's open tween of its own box: from `icon`, else from its centre at `scale`.
    void growFloatingOpen(std::optional<wlr_box> icon, double scale);
    void applyPresentedSize();
    // Refresh presentation through whichever owner currently holds the view.
    // Scratchpads are detached from workspaces but still need animated crop
    // and chrome updates.
    void syncOwnedPresentation();
    // Presentation for a window held by an interactive move: derived from the
    // presented size at the node's current position, so a drag that changes the
    // window's target size keeps its chrome and crop while the layout stays out
    // of it.
    void applyDragPresentation();
    // Scale-then-crop presentation of the primary buffer during a size
    // animation; surfaceClip is the visible presented region in surface coords.
    void applyPresentedCrop(const wlr_box& content, const wlr_box& surfaceClip);
    // True while the presented size is programmed into the buffers rather than clipped 1:1.
    [[nodiscard]] bool programsPresentedBuffers() const;
    // The client buffer draws 1:1 in the presented box (a layout motion, an edge resize) instead of scaling to it.
    [[nodiscard]] bool cropsPresentedSize() const;
    [[nodiscard]] wlr_box presentedSurfaceClip(const wlr_box& content) const;
    // A subsurface's own commit resets its buffer to its natural size; put it back at the presented scale.
    void refreshSubsurfaceCrop();
    // Undo applyPresentedCrop/size-anim buffer state when the animation ends.
    void resetPresentedSurface();
    // Refresh a finished/cancelled resize, retaining layout and pending floating frame ownership.
    void finishSizeAnimation();
    [[nodiscard]] bool sizeAnimating() const {
      return m_presentation.animating() || m_layoutMotion || tiledOpeningActive() || fullscreenOpeningActive();
    }
    [[nodiscard]] bool layoutPresentationOwned() const { return sizeAnimating() || m_layoutPresentationHeld; }
    // No size animation and no workspace switch: the window draws 1:1 on the output.
    [[nodiscard]] bool presentationSettled() const;
    void requestTiledSize(int width, int height);
    [[nodiscard]] bool settleTiledSizeRequest();
    // A layout size configure the client has not yet answered with a commit at that size.
    [[nodiscard]] bool tiledSizeRequestPending() const { return m_tiledSizeRequest.has_value(); }
    // The last layout size configure is not acknowledged by a commit yet.
    [[nodiscard]] bool tiledSizeRequestInFlight() const {
      return m_tiledSizeRequest && !configureSettled(m_tiledSizeRequest->serial);
    }
    // While windows_in owns a freshly admitted tiled view, presentation follows its final layout slot rather than the
    // client's possibly stale committed geometry. A later arrange can move its cached logical box independently.
    [[nodiscard]] bool tiledOpeningActive() const;
    // The same for a window that opens fullscreen: the layout owns the output box it rests in, windows_in owns the
    // scaled box it is presented at until the fade ends.
    [[nodiscard]] bool fullscreenOpeningActive() const;
    [[nodiscard]] bool scaleOnlyOpening() const;
    // A built-in popin, zoom, or slide open offsets the presented box inside the box the layout assigned it, until
    // the fade that drives it reaches rest.
    [[nodiscard]] bool openingInsetPending() const {
      return m_openingScale < 1.0 || m_openingSlide != 0 || m_openingFrom.has_value();
    }
    [[nodiscard]] bool openingInsetActive() const {
      return openingInsetPending() && (tiledOpeningActive() || fullscreenOpeningActive());
    }
    // `box` with that inset applied, else `box` itself. Both extents are at least 1.
    [[nodiscard]] wlr_box openingInsetBox(const wlr_box& box) const;
    // The output box a fullscreen view rests in, carrying the scrolling column offset its workspace applies.
    [[nodiscard]] wlr_box fullscreenLayoutBox() const;
    // Position the node at `box` with any opening inset applied and adopt that presented size, without refreshing the
    // chrome derived from it.
    void placePresentedBox(const wlr_box& box);
    // Unscaled logical box underneath an active tiled windows_in presentation. Once another layout change arrives, the
    // view can retain its lifecycle effect while this box participates independently in windows_move.
    [[nodiscard]] std::optional<wlr_box> openingLayoutBox() const;
    // Drop the opening inset and put the node back on its resting origin; the caller settles the presented size.
    void dropOpeningInset();
    // True while the border ring exists and is showing. Fullscreen keeps the
    // tree but disables it, so the pointer alone does not answer this.
    [[nodiscard]] bool decorated() const;
    // Border thickness actually being drawn, 0 when undecorated. Follows the window's own border_width rule when it
    // sets one, the global appearance.border_width otherwise.
    [[nodiscard]] int borderInset() const;
    // Radius to round the surface itself by: a fullscreen window is square even
    // though its borders are only hidden, not destroyed.
    [[nodiscard]] int surfaceRadius() const;
    // True while an interactive grab owns this view's size, so the layout must
    // not animate it (the drag tracks the pointer 1:1).
    [[nodiscard]] bool sizeGrabActive() const;
    // True while that grab is a resize, which drives the size from the pointer
    // itself. A move grab does not: it may retarget the size once, and the
    // presented size animates there like any other size change.
    [[nodiscard]] bool sizeGrabTracksPointer() const;
    // A tiled resize grab steps through held switches (windows_resize.wait_for_redraw) instead of stretching buffers.
    [[nodiscard]] bool tiledResizeWaitsForClient() const;
    // Cursor owns when a drag starts and ends; View owns the scene invariants
    // for the temporary global presentation and its resting presentation.
    void enterDragPresentation();
    // Keeps the dragged window over a fullscreen window it passes, and under the panels elsewhere.
    void syncDragStacking();
    void restoreHomePresentation();
    // Drag physics follows the pointer grab: the grabbed point in frame-local coordinates, then pointer deltas. The
    // sheet keeps settling after the release. False when the sheet did not take the grab (physics off, or nothing
    // drawn); the drag then makes none of the calls below.
    [[nodiscard]] bool beginDragPhysics(double localX, double localY);
    // The grabbed point moved within the frame (a retarget resized the window under the pointer).
    void setDragPhysicsGrab(double localX, double localY);
    void moveDragPhysics(double dx, double dy);
    void endDragPhysics();
    // Refits the sheet to the content tree's drawn bounds when they changed, or when the grab moved.
    void fitDragPhysics(bool grabMoved);
    struct DragFit {
      wlr_box bounds;
      std::array<float, 2> grab;
    };
    // The content tree's drawn bounds and the grab as fractions of them; empty when the tree draws nothing.
    [[nodiscard]] std::optional<DragFit> dragPhysicsFit() const;
    // The drag slot's expand: the sheet's displacement bound plus a filtering margin.
    [[nodiscard]] int dragPhysicsExpand() const;
    // True when the drag slot's drawn box reaches `output`.
    [[nodiscard]] bool dragPhysicsOn(const Output* output) const;
    // Kick the owning output so an animation started outside a frame gets ticked.
    void scheduleFrame();
    void cancelSizeAnimation();
    void updateFullscreenPresentation(int width, int height);
    void syncOverBlack();
    // Apply subsurface clip to the toplevel surface only, not xdg popup children.
    void setSurfaceTreeClip(const wlr_box* clip);
    void unconstrainPopup(wlr_xdg_popup* popup);
    // Push the current output's scale to every surface of this toplevel (fractional-scale + preferred buffer scale,
    // popups included). Scale-aware clients size and map pointer coordinates by this, so it must follow the view across
    // outputs and track scale changes.
    void notifyOutputScale();
    // Keep floats visually at the last requested size while client geometry lags.
    void syncFloatingSurfaceClip();
    void beginFloatingResize(uint32_t edges);
    void resizeFloating(const wlr_box& box);
    void finishFloatingResize();
    void sendFloatingSize(int width, int height);
    // Spots a client that redraws at a new size and leaves its window geometry at the old one (Electron).
    void trackDeclaredGeometry();
    void commitFloatingSize();
    void clearFloatingSizeRequest();
    bool openingAnimationActive() const;
    void releaseOpeningPresentation(bool completed = false, bool pointerTakeover = false);
    void syncFloatingResizePosition();
    void adoptFloatingClientSize();
    // Moves a floating window that its client grows from `before` to `after`, as floatingOriginAfterGrowth says.
    void keepGrownFloatInside(const ClientSize& before, const ClientSize& after, bool animate);
    // Where `origin` has to move to satisfy the clamp, or nullopt if it already does. `resize` selects
    // clampFloatingOriginForResize over clampFloatingOrigin.
    [[nodiscard]] std::optional<FloatingPoint>
    floatingClampTarget(FloatingPoint origin, int width, int height, bool resize);
    // Where a window with no floating geometry of its own floats: its rule's size and place, else two thirds of the
    // usable area, centred.
    [[nodiscard]] std::optional<wlr_box> defaultFloatingBox();
    std::optional<FloatingPoint> getFloatingPosition(
        const wlr_box usable, const std::optional<WindowPosition>& position = std::nullopt,
        const std::optional<std::array<int, 2>> size = std::nullopt
    );
    void placeInUsableArea(const std::optional<WindowPosition>& position = std::nullopt);
    // The output box a fullscreen window covers: its workspace's output, else the one under it.
    [[nodiscard]] wlr_box fullscreenArea() const;
    void setPinned(bool pinned, bool focus);
    [[nodiscard]] View* transientParent() const;
    // A modal dialog attaches to its shell parent: one marked modal through xdg-dialog-v1, or one another client
    // parented through xdg-foreign, which is how a portal parents its dialogs. `general.attach_modal_dialogs` and the
    // `attach_to_parent` rule action opt out.
    [[nodiscard]] bool wantsAttach();
    // Attach or detach to match wantsAttach(). The only caller of attach() and detach().
    void reconcileAttachment();
    // Re-check the dialogs this window parents, whose `attach_to_parent` can come from this window's rules.
    void reconcileDialogAttachments();
    // Leave whatever placement this view has, then hang its frame in `parent`'s attachment tree.
    void attach(View* parent);
    // Leave the parent and become an ordinary float where the dialog showed.
    void detach();
    // Remove this view from its parent's attachments, keeping the frame where it shows, and return the old parent.
    View* unlinkAttachment();
    // This view is going away: hand its attachments to its own parent, or let them go as floats.
    void releaseAttachments();
    // Centre every attachment on this view's presented box, kept on its output, and present it there.
    void layoutAttachments();
    // Fade the shade in while a dialog is attached and out once none is; animation.dialogs times it.
    void retargetModalShade();
    void syncModalShade();
    void releaseDialog();
    [[nodiscard]] bool inheritScratchpadFromParent(bool restoreTiled);
    void syncTransientSceneParent();
    void raiseTransientTree();
    void updateForeignIdentity(bool titleOnly = false);
    void updateForeignState();
    void enterForeignOutput();
    void enterForeignOutput(Output* output);
    void leaveForeignOutput();
    bool assignLaunchOrigin(
        std::string_view token, std::shared_ptr<WorkspaceLaunchAnchor> workspace, uint32_t timeoutMsec,
        std::string_view scratchpad
    );
    bool consumeLaunchActivation(std::string_view token);
    using FirstMapReceipt = FirstMapLaunchReceipt<View, Workspace, Output>;
    // Server-only observer, installed after claiming the exact root's Open
    // grant; the broker owns the one-shot reply mailbox.
    bool watchVerifiedLaunchPlacement(
        FirstMapReceipt::Origin origin, const std::shared_ptr<FirstMapPlacementReply>& reply
    );
    // The first launch token a never-mapped view names (activation or environment) is the launch it ends on map.
    void noteLaunchToken(std::string_view token) {
      if (!m_hasEverMapped && !m_launchBusyToken) {
        m_launchBusyToken = std::string(token);
      }
    }
    bool cancelLaunchOrigin(std::string_view token);
    void clearLaunchPlacement(bool reconcile, bool clearToken);
    void applyOpeningRestore(ResolvedWindowRule& rule, OpeningRestorePhase phase);
    void applyWindowRules();
    bool attachToAvailableWorkspace(const ResolvedWindowRule& rule, LayoutAttachOrigin origin);
    // `resolved` lets a caller that already resolved the rules pass them in, avoiding a second regex pass.
    void applyDynamicRules(const ResolvedWindowRule* resolved = nullptr);
    void refreshStartupRuleEffects();
    // Applies or undoes the alone size effect after the workspace's tiled set changes.
    bool notifyAloneStateChanged();
    // Resolves the rules with `alone` forced, so the alone effect can compare both outcomes, and so the opening paths
    // can read the alone rules before the view is in the layout.
    [[nodiscard]] ResolvedWindowRule resolveRulesWithAlone(bool alone) const;
    [[nodiscard]] ResolvedWindowRule
    aloneRuleDiff(const ResolvedWindowRule& alone, const ResolvedWindowRule& other) const;
    bool applyAloneRuleEffects(const ResolvedWindowRule& delta);
    void revertAloneRuleEffects();
    // Releases a maximize or scrolling extent this window owns on a shared column before it leaves the layout.
    void releaseColumnWideAloneEffect();
    // Hands the state the opening configure seeded from the alone rules to the alone effect, or drops it when the
    // window did not open alone after all.
    void settleOpeningAloneState();
    // Adopts a named scrolling column that only the alone rules select, before the opening attach looks for it.
    void registerOpeningAloneColumn();
    // Re-applies dynamic effects after a float, pin, scratchpad, or alone transition, because those states select
    // rules. A transition that also moved focus has already refreshed them, so this is a no-op there. Also keeps the
    // minimized state and the client's minimize capability in line with the new state.
    void refreshStateRuleEffects();
    // The live window state the `match.is_*` selectors test.
    [[nodiscard]] WindowRuleState ruleState() const;
    // Window rules, resolved at most once per (config, app-id, title, XDG tag, content type, window state).
    // Resolution runs every rule's regexes, and it is reached on focus changes and on every identity change; a
    // terminal that retitles per command would otherwise pay the whole rule set on each one. Window state is part of
    // the key because `match.is_focused` and its siblings make it a matching criterion, not just a consumer of the
    // result.
    [[nodiscard]] const ResolvedWindowRule& resolvedRules();

    // What game() read for this app id.
    std::optional<double> m_frameLimit; // set for this window alone
    void dropAside();
    bool tickAside(double nowMsec); // true while it moves
    void applyAside();
    // Where a fullscreen window of this size shows now, from its own top-left corner.
    [[nodiscard]] wlr_box asideBox(int width, int height) const;
    wlr_box m_presentedTile{};      // the box of the last applyPresentation(), whole
    std::optional<wlr_box> m_aside; // until it covers its output again
    AnimatedValue m_asideProgress;  // 0 over the output, 1 in the box
    std::optional<std::string> m_gameAppId;
    bool m_launchedAsGame = false;
    bool m_desktopEntryGame = false;
    // Cache for resolvedRules(); m_rulesGeneration 0 means never resolved.
    ResolvedWindowRule m_rules;
    uint64_t m_rulesGeneration = 0;
    std::optional<std::string> m_rulesAppId;
    std::optional<std::string> m_rulesTitle;
    std::optional<std::string> m_rulesXdgTag;
    ContentType m_rulesContentType = ContentType::None;
    WindowRuleState m_rulesState;
    // The state applyDynamicRules last applied effects for. Any resolvedRules() caller refreshes the cache above, so
    // only this tells a transition whether the effects on screen still match the window's state.
    WindowRuleState m_appliedRuleState;
    // Alone effects: one of the four size effects applies while the window is alone, and the window remembers which
    // one to undo once it is not alone anymore.
    bool m_aloneEffectsActive = false;
    enum class AloneAction {
      None,
      Fullscreen,
      MaximizeToEdges,
      Maximize,
      Width,
    };
    AloneAction m_aloneAction = AloneAction::None;
    ResolvedWindowRule m_lastAloneDelta;
    std::optional<double> m_aloneSavedWidthFrac;
    // What the opening configure seeded from an alone-only rule, so map can hand that state to the alone effect.
    enum class AloneSeed : uint8_t {
      None,
      Fullscreen,
      MaximizeToEdges,
      Maximize,
    };
    AloneSeed m_aloneOpeningSeed = AloneSeed::None;
    // Latest settled opening rules, plus every earlier resolution considered. The history keeps an earlier one-shot
    // value from replaying when independent identity signals temporarily remove and then restore it.
    ResolvedWindowRule m_initialRules;
    std::vector<ResolvedWindowRule> m_initialRuleHistory;
    WindowRuleState m_initialRuleState;
    std::optional<std::string> m_initialRulesAppId;
    std::optional<std::string> m_initialRulesTitle;
    std::optional<std::string> m_initialRulesXdgTag;
    ContentType m_initialRulesContentType = ContentType::None;
    std::optional<std::string> m_namedScrollingColumnName;
    std::optional<int> m_namedScrollingColumnOrder;
    // True for the member that created its current named scrolling column.
    // Its own late width rule still applies after peers have joined.
    bool m_ownsNamedScrollingColumnExtent = false;
    // The display the column this window opens in takes, from its opening rules.
    std::optional<ColumnDisplay> m_ruleColumnDisplay;

    Server* m_server = nullptr;
    CloseSnapshots& m_closeSnapshots;
    wlr_xdg_toplevel* m_toplevel = nullptr;
    wlr_xwayland_surface* m_xsurface = nullptr;
    // The state last sent to an X11 window, which has no configure acknowledgement to read it back from.
    struct {
      bool fullscreen = false;
      bool maximized = false;
      bool activated = false;
    } m_xState;
    // The X11 window geometry last configured, in X coordinates.
    struct {
      int x = INT_MIN;
      int y = INT_MIN;
      int width = 0;
      int height = 0;
    } m_xConfigured;
    double m_xScale = 1.0;
    // The window has the size of its output in X pixels without being fullscreen.
    bool m_xCoversOutput = false;
    // A game that covers its output while only games are drawn at physical resolution (Xwayland::gamesOnly).
    bool m_xNativeGame = false;
    // The size the compositor wants an X11 window at (0 = the client's own), the counterpart of xdg's scheduled size.
    ClientSize m_xScheduled;
    // The size of the emulated RandR mode a fullscreen X11 window switched to, in X pixels, while it fills the output
    // that way.
    std::optional<ClientSize> m_xFullscreenSize;
    // The X output region the emulated size was requested on; it means nothing on another.
    wlr_box m_xFullscreenRegion{};
    // One delivered configure. FloatingGeometry keeps the latest desired size.
    std::optional<FloatingSizeConfigure> m_floatingSizeConfigure;
    // True only inside resizeFloating: the pointer step sends one Xwayland configure after it has placed the box.
    bool m_deferXwaylandConfigure = false;
    // A pointer-resize size configure that Xwayland must still receive, although the request throttles others.
    bool m_xwaylandResizeConfigurePending = false;
    std::optional<std::string> m_xdgTag;
    std::string m_iconName;
    ContentType m_contentType = ContentType::None;
    wlr_scene_tree* m_sceneTree = nullptr;
    wlr_scene_tree* m_contentTree = nullptr;
    // The last child of the frame, so attached dialogs draw above everything else of this window.
    wlr_scene_tree* m_attachmentTree = nullptr;
    // Shades this window while a dialog is attached: above its content and borders, below the attachment tree.
    wlr_scene_rect* m_modalShade = nullptr;
    // 0 to 1 of animation.dialogs.dim.
    AnimatedValue m_modalShadeAlpha{0.0};
    // A separate scene containing only client-owned surfaces. Window capture
    // must never sample the composited desktop behind translucent content.
    wlr_scene* m_captureScene = nullptr;
    // In m_captureScene; enabled while refreshCaptureHidden hides the window's surfaces.
    wlr_scene_rect* m_captureBlank = nullptr;
    bool m_captureBlocked = false;
    void sizeCaptureBlank();
    ViewDecoration m_decoration;
    std::optional<bool> m_cardFrame;
    std::unique_ptr<ViewChromeAttachment> m_chromeAttachment;
    std::unique_ptr<SsdFrame> m_ssdFrame;
    std::unique_ptr<AgentMark> m_agentMark;
    std::optional<bool> m_xdgDecorationPreference;
    std::optional<bool> m_legacyDecorationPreference;
    std::optional<TitleBarMode> m_titleBarMode;
    [[nodiscard]] bool wantsTitleBar(TitleBarMode mode) const;
    // A window rule's mode, else the global one, with Auto resolved for `workspace`.
    [[nodiscard]] static TitleBarMode titleBarModeFor(std::optional<TitleBarMode> rule, const Workspace* workspace);
    void refreshTitleBar();
    // A window rule's title_bar_buttons, which replaces [appearance.title_bar] buttons.
    std::optional<std::vector<TitleBarButton>> m_titleBarButtons;
    // Hand the frame the configured buttons this window can use now: minimize only while it can minimize.
    void syncTitleBarButtons();
    int m_chromeContentWidth = 0;
    int m_chromeContentHeight = 0;
    bool m_tabHidden = false;
    bool m_minimized = false;
    // Set while a minimized tile is out of its layout: where it sat, valid only on that workspace.
    struct HiddenTile {
      const Workspace* workspace = nullptr;
      TileSlot slot;
    };
    std::optional<HiddenTile> m_hiddenTile;
    uint64_t m_minimizeSerial = 0;
    ViewEffects m_effects;
    ViewPresentation m_presentation;
    DragPhysics m_dragPhysics;
    double m_dragPhysicsMsec = 0; // animation clock at the sheet's last tick
    // The frame-local grab and the content tree's drawn bounds the sheet was last fitted to.
    double m_dragGrabX = 0;
    double m_dragGrabY = 0;
    wlr_box m_dragBounds{};
    bool m_dragSlotBound = false; // the content tree carries the drag slot
    // The last sync of the view's own trees found nothing in motion, so their animation slots are empty.
    bool m_effectsAtRest = false;
    wlr_box m_presentedBox{};
    // Last committed content size considered for the windows event stream.
    ClientSize m_ipcContentSize;
    // Last unscaled box supplied by the workspace. A tiled popin or zoom presents an inset inside this logical box,
    // so a later layout change must animate from the logical box rather than scaling the inset a second time.
    wlr_box m_presentedTiledBox{};
    wlr_foreign_toplevel_handle_v1* m_foreign = nullptr;
    wlr_ext_foreign_toplevel_handle_v1* m_extForeign = nullptr;
    wlr_output* m_foreignOutput = nullptr;
    wlr_ext_image_capture_source_v1* m_captureSource = nullptr;
    std::vector<ToplevelThumbnailSource*> m_thumbnailSources;
    wlr_xdg_dialog_v1* m_dialog = nullptr;
    Workspace* m_workspace = nullptr;
    // The window whose attachment tree holds this one, and the dialogs attached to this one, oldest first: the last is
    // topmost and takes the input.
    View* m_attachedTo = nullptr;
    std::vector<View*> m_attachments;
    std::optional<DisplacedHome> m_displacedHome;

    Lifecycle m_lifecycle = Lifecycle::Unmapped;
    ConfigureState m_configureState = ConfigureState::Unmapped;
    bool m_placeShows = false;
    bool m_hasEverMapped = false;
    bool m_launchPlacementPending = false;
    std::shared_ptr<WorkspaceLaunchAnchor> m_launchWorkspace;
    std::string m_launchScratchpad;
    std::optional<std::string> m_launchToken;
    // The launch this view ends on its first map; activation and token destroy clear m_launchToken before map.
    std::optional<std::string> m_launchBusyToken;
    std::string m_launchWorkspaceId;
    wl_event_source* m_launchPlacementTimer = nullptr;
    struct LaunchReceiptWatch {
      FirstMapReceipt receipt;
      std::weak_ptr<FirstMapPlacementReply> reply;
    };
    std::optional<LaunchReceiptWatch> m_launchReceipt;
    // Sticky for the exact fresh document root: it is not a crash/session recovery on later remaps either.
    bool m_guardedOpening = false;
    // The raw pre-map set_parent request. wlroots discards an unmapped target,
    // but its presence still determines the window's opening layout policy.
    bool m_openingParentRequested = false;
    // Saved client state commonly requests maximization while the surface is
    // opening. Layout policy owns that transition; later requests are valid.
    bool m_acceptClientMaximizeRequests = false;
    // With honor_restored_maximize off, suppress a restored maximize re-assert
    // only through the first root commit after the opening gate.
    bool m_consumeRestoredMaximizeRequest = false;
    bool m_openingTile = false;
    bool m_openingSplitTile = false;
    wl_event_source* m_acceptClientMaximizeIdle = nullptr;
    wl_event_source* m_effectSelectionIdle = nullptr;
    // Configure serial whose acknowledgement opens the gate when one was outstanding after the map dispatch.
    std::optional<uint32_t> m_acceptClientMaximizeSerial;
    // False until the first setPosition/animateTo places the node; the initial
    // placement snaps (avoids animating from the default (0,0) world origin).
    bool m_positioned = false;
    // The workspace's layout motion currently drives the presented box.
    bool m_layoutMotion = false;
    // That motion brings the view onto its output, so it is about to show even while no pixel of it does.
    bool m_arriving = false;
    void stopLayoutMotion();
    // A completed layout motion keeps its final logical size until the client commit for that configure arrives.
    bool m_layoutPresentationHeld = false;
    struct ContentCover {
      const wlr_surface* surface = nullptr;
      bool covers = false;
    };
    // Whether subsurface `of` covers the window geometry; for nullptr, the largest one that does.
    [[nodiscard]] ContentCover contentCover(const wlr_surface* of) const;
    struct TiledSizeRequest {
      uint32_t serial = 0;
      int width = 0;
      int height = 0;
      // The committed content and buffer size when the request went out.
      ClientSize base;
      ClientSize baseBuffer;
      // The subsurface that draws the window's content, only ever compared; nullptr when the root draws it.
      const wlr_surface* contentSurface = nullptr;
    };
    std::optional<TiledSizeRequest> m_tiledSizeRequest;
    // The last frame drawn before a resize, shown for the live surfaces; it exists only while m_layoutMotion is set.
    struct HeldFrame {
      enum class Until : uint8_t {
        SlideStart, // the slide waits for the client
        Redraw,     // the slide runs without the client, over a backdrop
        Beside,     // the client redrew smaller on one axis; the frame fills only that strip
        SlideEnd,   // the frame covers the whole slide
      };
      struct Buffer {
        wlr_scene_buffer* node = nullptr;
        float opacity = 1.0F; // without the window's own opacity
      };
      wlr_scene_tree* tree = nullptr;
      std::vector<Buffer> buffers;
      wlr_scene_rect* backdrop = nullptr;
      ClientSize size;
      // The surfaces' place in the window's content when it was captured.
      int offsetX = 0;
      int offsetY = 0;
      Until until = Until::SlideStart;
    };
    std::optional<HeldFrame> m_heldFrame;
    void captureFrame(HeldFrame::Until until);
    void setHeldUntil(HeldFrame::Until until);
    void addHeldBackdrop();
    void revealRedraw();
    void syncHeldFrame();
    // The declared geometry a redraw at another size left behind; void once the client declares another.
    std::optional<wlr_box> m_staleGeometry;
    // The window geometry and surface size of the last commit.
    wlr_box m_declaredGeometry{};
    ClientSize m_drawnSize{};
    float m_layoutMotionDirection = 1.0F;
    MotionAnchor m_layoutMotionAnchor{};
    // Inset a built-in windows_in style starts an opener at, interpolated to rest by the fade: a popin or zoom scale
    // (1.0 = none) and a slide offset in logical pixels (0 = none).
    double m_openingScale = 1.0;
    // A float's presented size while windows_in runs; the client's first commits do not resize the opening frame.
    std::optional<std::array<int, 2>> m_openingFloatingSize;
    // The size the client last drew as a plain float; unset once the compositor asks for another size.
    std::optional<ClientSize> m_ownFloatSize;
    int m_openingSlide = 0;
    // Rulebook P15: the launch icon's layout box a popin or zoom open grows from instead of its own centre.
    std::optional<wlr_box> m_openingFrom;
    // The launch icon's box from the first map, until the opening takes it.
    std::optional<wlr_box> m_launchIconBox;
    // The dock icon a taskbar set for this window (foreign-toplevel set_rectangle), in layout coordinates: minimize
    // shrinks into it and restore grows out of it.
    std::optional<wlr_box> m_dockIconBox;
    CloseSnapshotId m_minimizeSnapshot = kInvalidCloseSnapshot;
    AnimatedValue m_restoreAlpha{1.0};
    uint64_t m_restoreTransition = 0;
    // Changed only through transitionPlacement.
    Placement m_placement;
    std::optional<FloatRestore> m_snapRestore;
    wlr_box m_snappedBox{};
    std::optional<wlr_box> m_fullscreenRestoreBox;
    // The toplevel's fullscreen state as of its last commit, so the commit that leaves fullscreen can be detected.
    bool m_committedFullscreen = false;
    CommitLook m_commitLook;
#ifdef ANDROMEDA_TEST_IPC
    uint64_t m_commitPresentations = 0;
#endif
    // Inactive client unfullscreen requests wait briefly for xdg or foreign activation. Any later client request or
    // compositor-driven fullscreen change clears the parked request.
    DeferredUnfullscreen m_deferredUnfullscreen;
    // An X11 window entered through the compositor toggle stays fullscreen until another compositor action releases
    // it. This prevents Wine from immediately undoing the explicit user action with a contradictory EWMH request.
    bool m_xCompositorFullscreen = false;
    bool m_onActiveWorkspace = false;
    bool m_inScratchpad = false;
    bool m_urgent = false;
    bool m_activated = false;
    std::uint64_t m_focusSerial = 0;
    // nullopt means no pre-map request, false means untrusted, true means trusted. A trusted request wins if both
    // arrive before map. Window-rule policy is deliberately resolved only after the window maps.
    DeferredActivation m_deferredActivation;
    AnimatedValue m_posX;
    AnimatedValue m_posY;
    AnimatedValue m_lift;
    int m_liftShift = 0; // the part of m_lift the frame node carries
    AnimatedValue m_fade;
    bool m_customFade = false;
    AnimatedColor m_borderColorAnim;
    AnimatedValue m_focusDim{1.0};
    // 1 with focus, 0 without: what the title bar, tab bar and shadow cross on.
    AnimatedValue m_focusLevel;
    float m_fadeAlpha = 1.0F;
    bool m_borderFocusedState = false;
    bool m_focusDimInitialized = false;
    // Opening identity can settle independently. The first title and first
    // non-none content type each get one chance to add one-shot rule effects.
    bool m_initialTitleRulesSettled = false;
    bool m_initialContentTypeRulesSettled = false;
    float m_ruleOpacity = 1.0F;
    bool m_backgroundRender = false;
    bool m_agentWorks = false;
    PresenceFacts m_presence;
    qos::Rule m_qosRule = qos::Rule::Normal;
    bool m_allowShortcutsInhibit = true;
    AnimatedValue m_dragOpacity{1.0};
    float m_overviewOpacity = 1.0F;
    AnimatedValue m_peekFade{1.0};
    std::vector<std::unique_ptr<ViewSurfaceWatch>> m_viewSurfaceWatches;
    // Exists while an agent observes the window.
    std::unique_ptr<ObservedChanges> m_observed;
    uint64_t m_observedRev = 0;
    std::optional<FloatRestore> m_maximizeRestore;
    // Set by a ClientSizedRestore and cleared by the next size request: the client's answer places the float.
    bool m_placeWhenClientSized = false;
    // The box a maximized float was last placed in, so a refit acts only when its settings moved it.
    wlr_box m_floatingMaximizedBox{};
    FloatingGeometry m_floating;
    // Unapplied floating defaults stay in their configured units until the first float transition.
    std::optional<int> m_pendingFloatingWidthPx;
    std::optional<int> m_pendingFloatingHeightPx;
    std::optional<double> m_pendingFloatingWidth;
    std::optional<double> m_pendingFloatingHeight;
    std::optional<WindowPosition> m_pendingFloatingPosition;
    // The scrolling extent to restore when returned to tiled. A pixel rule stays pixel-based until first use.
    std::optional<int> m_savedScrollingExtentPx;
    std::optional<double> m_savedScrollingExtent;

    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_rootSurfaceDestroy{};
    wl_listener m_commit{};
    wl_listener m_destroy{};
    wl_listener m_requestMove{};
    wl_listener m_requestResize{};
    wl_listener m_requestMaximize{};
    wl_listener m_requestMinimize{};
    wl_listener m_requestWindowMenu{};
    wl_listener m_requestFullscreen{};
    wl_listener m_setParent{};
    wl_listener m_setTitle{};
    wl_listener m_configure{};
    wl_listener m_pingTimeout{};
    // The client missed a ping (sent on a button or key press and on close); its next commit or pong clears it.
    bool m_notResponding = false;
    wl_listener m_setAppId{};
    wl_listener m_foreignActivate{};
    wl_listener m_foreignClose{};
    wl_listener m_foreignMinimize{};
    wl_listener m_foreignRectangle{};
    wl_listener m_foreignDestroy{};
    wl_listener m_extForeignDestroy{};
    wl_listener m_captureSourceDestroy{};
    wl_listener m_xRequestConfigure{};
    wl_listener m_xRequestActivate{};
    wl_listener m_xSetHints{};
    wl_listener m_xShapeChanged{};
    wl_listener m_setDecorations{};
    static void onSetDecorations(wl_listener* listener, void* data);
    void handleSetDecorations();
    wl_listener m_dialogSetModal{};
    wl_listener m_dialogDestroy{};
  };

} // namespace andromeda
