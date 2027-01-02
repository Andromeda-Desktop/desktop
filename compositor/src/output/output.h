#pragma once

#include "core/dirty.h"
#include "core/precise_timer.h"
#include "layout/keyboard_room.h"
#include "model/still_port.h"
#include "output/color_profile.h"
#include "output/configured_commit.h"
#include "output/cursor_plane_pace.h"
#include "output/direct_scanout.h"
#include "output/frame_pace.h"
#include "output/frame_schedule.h"
#include "output/hdr_metadata.h"
#include "output/hdr_transition.h"
#include "output/held_frame.h"
#include "output/held_frame_phase.h"
#include "output/late_latch.h"
#include "output/output_frame.h"
#include "output/stall_probe.h"
#include "output/zoom.h"
#include "scene/effect_audio.h"
#include "scene/effect_screens.h"
#include "scene/effect_selection.h"
#include "scene/role_inks.h"
#include "settings/value_parse.h"
#include "util/listener.h"
#include "util/tracked.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wayland-server-core.h>

struct fx_backdrop_probe;
struct wlr_buffer;
struct wlr_gamma_control_v1;
struct wlr_output;
struct wlr_output_state;
struct wlr_buffer;
struct wlr_output_layout_output;
struct wlr_scene_rect;
struct wlr_scene_output;
struct wlr_scene_node;
struct wlr_scene_optimized_blur;
struct wlr_scene_tree;
struct wlr_surface;

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  enum class FormatTier : uint8_t;
  enum class HdrMode;
  enum class SdrTransfer;
  class DskSurfaceManager;
  class OutputContent;
  class ScreenFreeze;
  class View;
  class WorkspaceGroup;
  struct ModelContext;
  struct OutputIdentity;
  struct OutputRule;
  struct TearingWindow;

  class Output final : public Trackable, public OutputFrame, public EffectScreen {
  public:
    static constexpr uint32_t kLayerCount = 4;

    Output(const ModelContext& model, wlr_output* output);
    ~Output();

    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    [[nodiscard]] wlr_output* wlr() const override { return m_output; }
    // The inks the role glass on this output shares across surfaces.
    [[nodiscard]] InkGroups& inkGroups() { return m_inkGroups; }
    enum class FrameSample : std::uint8_t { Started, Busy, None };
    // Measures the layout `box` in the last committed frame with `probe`, which fx_backdrop_probe_poll then reads.
    // Busy: the render thread holds the GL context or the frame's buffer lacks a window there, ask again. None: no
    // frame that reads as brightness.
    [[nodiscard]] FrameSample sampleLastFrame(fx_backdrop_probe* probe, const wlr_box& box) const;
    // Polls every backdrop sample of this output again in `ms`, or sooner when something asked for that.
    void pollBackdropsIn(int ms);
    // Re-resolves what lies under a still pointer when the scene's hit serial moved since this output last did. A
    // check the cursor defers (a grab, a held button, moving content) stays owed to a later call.
    void refreshPointerOnHitChange();
    // Frees the frame-log GPU timers; call before their renderer is destroyed.
    void dropFrameTimers();
    [[nodiscard]] OutputIdentity identity() const override;
    [[nodiscard]] wlr_scene_output* sceneOutput() const override { return m_sceneOutput; }
    // Create an opaque scene mask matching a pending configured state. The
    // caller owns the returned node and must keep it through the commit.
    [[nodiscard]] wlr_scene_rect* createConfiguredFrameMask(const wlr_output_state& state) const;
    [[nodiscard]] wlr_scene_tree* layerTree(uint32_t layer) const;
    [[nodiscard]] wlr_scene_tree* desktopCoverTree() const { return m_desktopCoverTree; }
    // Popups stack above regular surfaces within the same shell layer.
    [[nodiscard]] wlr_scene_tree* layerPopupTree(uint32_t layer) const;
    // Clipped roots for this output's window content. Every descendant is scissored to the output's layout box, which
    // is what keeps a scrolled or animating view from rendering on, or entering, a neighbouring output. Positioned at
    // the layout origin, so root-local coordinates are layout coordinates.
    [[nodiscard]] wlr_scene_tree* viewRoot() const { return m_viewRoot; }
    [[nodiscard]] wlr_scene_tree* fullscreenRoot() const { return m_fullscreenRoot; }
    [[nodiscard]] wlr_scene_tree* pinnedRoot() const { return m_pinnedRoot; }
    // Full logical box at the live layout origin, or the last arranged origin while temporarily removed.
    [[nodiscard]] wlr_box layoutBox() const override;
    // Whether any of `box`, in layout coordinates, is on this output.
    [[nodiscard]] bool overlaps(const wlr_box& box) const;
    [[nodiscard]] wlr_box usableArea() const;
    // The usable area as if the on-screen keyboard reserved nothing: floating windows keep their places in it.
    [[nodiscard]] wlr_box floatingArea() const;
    // The usable area under an on-screen keyboard that windows make room for one by one, with keyboardRoom().
    // usableArea() is what a maximized window keeps of it.
    [[nodiscard]] wlr_box tilingArea() const;
    // What that keyboard takes, in layout coordinates.
    [[nodiscard]] KeyboardRoom keyboardRoom() const;
    [[nodiscard]] OutputZoom& zoom() { return m_zoom; }
    [[nodiscard]] const OutputZoom& zoom() const { return m_zoom; }
    [[nodiscard]] OutputContent& content() const { return *m_content; }
    [[nodiscard]] WorkspaceGroup* workspaceGroup() const;
    // True from the moment any view starts entering fullscreen until its client
    // has committed the exit. Output-wide fullscreen policies such as HDR and
    // VRR must cover both transitions.
    [[nodiscard]] bool hasFullscreenView(const View* ignored = nullptr) const;
    // The fullscreen window that covers this output now; null while the only one is scrolled out of view.
    [[nodiscard]] const View* fullscreenViewShowing() const;
    // The app id of the active workspace's fullscreen window (empty when it has none), as last published to
    // dsk_output_manager_v1 clients; nullopt: no fullscreen window.
    [[nodiscard]] const std::optional<std::string>& fullscreenApp() const { return m_fullscreenApp; }
    // What a frame limit lines up with.
    [[nodiscard]] FramePace::Display paceDisplay() const { return {.refreshNs = m_refreshNs, .vblankNs = m_lastPresentNs}; }
    // The client surface whose buffer the display reads directly, or null.
    [[nodiscard]] wlr_surface* scannedOutSurface() const;
    [[nodiscard]] const LateLatch& lateLatch() const { return m_lateLatch; }
    // Frames held until just before their vblank.
    [[nodiscard]] uint64_t lateLatchFrames() const { return m_lateLatchFrames; }
#ifdef ANDROMEDA_TEST_IPC
    // When each frame that changed something was committed, in ns, since the last call; the first call begins it. From
    // then on a frame is held, for a moment at most, until `ready`: a recorder that has asked for it.
    [[nodiscard]] std::vector<std::int64_t> takeFrameTimes(std::function<bool()> ready) {
      m_recorderReady = std::move(ready);
      return std::exchange(m_frameTimes, std::vector<std::int64_t>{}).value_or(std::vector<std::int64_t>{});
    }
#endif
    // Client frames committed ahead of their callbacks.
    [[nodiscard]] uint64_t earlyFrames() const { return m_earlyFrames; }
    [[nodiscard]] bool fullscreenShown() const { return m_fullscreenApp.has_value(); }
    // The game that fills this output's active workspace, or null.
    [[nodiscard]] View* fullscreenGame() const;

    void arrangeLayers();
    // Runs a layer arrange a mode change recorded for the next frame now, so the usable area matches the mode.
    void flushLayerArrange();
    // Record that something on this output became stale; flushed at the top of the next frame. Schedules that frame, so
    // recording is always enough on its own: marking work that nothing then asks for would simply never happen.
    void markDirty(Dirty what);
    // The one frame request from outside Output. Skips the idle wakeup when no frame can follow: wlroots drops frame
    // events of a disabled or powered-off output, handleFrame those of an inactive session or a stopping server.
    void requestFrame() override;
    // A frame event at the next refresh, for motion and frame callbacks. Unlike requestFrame it commits nothing when
    // nothing on screen changed, so the display can stay in self refresh.
    void requestTick();
    // requestFrame for the Output behind a wlr_output; a wlr_output no Output owns (a card bake's) is scheduled
    // directly.
    static void requestFrameOn(wlr_output* output);
    // requestTick, likewise.
    static void requestTickOn(wlr_output* output);
    // From when a frame built for the surface shows no earlier than `targetNs`. On several outputs the one that paces it
    // decides.
    [[nodiscard]] static uint64_t frameForTargetOf(const wlr_surface* surface, uint64_t targetNs, uint64_t nowNs);
    // Start of the refresh that `nowNs` lies in; `nowNs` itself without a fixed refresh rate.
    [[nodiscard]] uint64_t refreshStartNs(uint64_t nowNs) const;
    // Asks for a frame on behalf of persistent effects.
    void scheduleEffectFrame();
    void scheduleAudioFrame() override;
    // Pushes the effect capture policy and the screen and cursor presets to this output's scene. Detached while
    // effects are suspended; the instances are visible only while the output is enabled.
    void applyOutputEffects() override;
    [[nodiscard]] EffectSlot& screenEffectSlot() override { return m_screenEffectSlot; }
    [[nodiscard]] const EffectSlot& screenEffectSlot() const { return m_screenEffectSlot; }
    // Captures are released only by a built frame: asks for one when the last frame kept effects out of a capture.
    void scheduleEffectCaptureRelease();
    // Drawn frames that advanced persistent effects' time.
    [[nodiscard]] uint64_t effectFrames() const { return m_effectFrames; }
    // When the newest frame began, on CLOCK_MONOTONIC. The render thread may still hold it.
    [[nodiscard]] uint64_t lastFrameNs() const { return m_lastFrameNs; }
    // Seconds persistent effects on this output draw at. Advances on effect frames, follows the clock while nothing
    // here needs them, and holds the frozen instant while the clock is frozen.
    [[nodiscard]] float effectSeconds() const { return m_effectSeconds; }
    // Effect instances on this output that need frames of their own.
    [[nodiscard]] unsigned effectEligible() const;
    // Nothing asks for effect frames any more, but one asked for earlier is still to come.
    [[nodiscard]] bool effectFrameLeft() const {
      return effectEligible() == 0 && (m_effectFrameDue || m_effectFrameArmed);
    }
    void onGammaChanged(wlr_gamma_control_v1* control);
    [[nodiscard]] bool applyOutputState();
    // Re-applies the output state only when the refresh cap changes the automatic mode.
    void applyRefreshCap();
    // Whether the refresh cap holds this output below the fastest mode at its preferred resolution right now: a
    // configured or user-picked mode overrides the cap.
    [[nodiscard]] bool refreshCapLimits() const;
    // Adopt a successfully committed wlr-output-management state in two
    // phases. Logical state changes first so callbacks cannot revive a
    // disabled output, then layout membership changes after transient UI has
    // been closed safely.
    void adoptOutputManagerEnabled(bool enabled);
    void applyOutputManagerLayout(int x, int y);
    // DPMS power is independent of logical enablement. A powered-off output
    // stays in the logical layout with its workspace and windows intact.
    [[nodiscard]] bool setPowered(bool powered);
    // With a new renderer: the modeset again that failed because the GPU context was lost. After a sleep that is what
    // lights the screen, and nothing else would try it.
    void relightAfterReset();
    // A closed lid powers a built-in panel off on top of the DPMS request; opening it restores that request.
    [[nodiscard]] bool setLidDark(bool dark);
    // Going to sleep powers every output off before user processes are frozen; resume restores the other requests.
    [[nodiscard]] bool setSleepDark(bool dark);
    // Nothing is left to wait for before a sleep: the panel is off, or its power-off ran and failed.
    [[nodiscard]] bool darkForSleep() const;
    // Powered off now, by DPMS, the lid or sleep.
    [[nodiscard]] bool dpmsOff() const { return m_dpmsOff || m_lidDark || m_sleepDark; }
    [[nodiscard]] bool lidDark() const { return m_lidDark; }
    // The transform the display's user set. While the panel is turned with the computer (output/auto_rotate.h) the
    // output shows another one, which is never saved.
    [[nodiscard]] wl_output_transform chosenTransform() const {
      return m_turn ? m_chosenTransform : m_output->transform;
    }
    [[nodiscard]] bool turned() const { return m_turn.has_value(); }
    // Records a committed turn away from `chosen`, or its end (nullopt).
    void setTurn(std::optional<wl_output_transform> turn, wl_output_transform chosen);
    // How far a turned panel beside it moved this output from the place its user gave it.
    [[nodiscard]] std::array<int, 2> turnShift() const { return m_turnShift; }
    void setTurnShift(std::array<int, 2> shift) { m_turnShift = shift; }
    [[nodiscard]] bool configuredEnabled() const;
    [[nodiscard]] bool desktopEnabled() const { return m_desktopEnabled; }
    // A configured-state run is queued or waits for its render-thread submit.
    [[nodiscard]] bool configuredWorkPending() const;
    // The login screen's last picture covers this output: its cross into the desktop has not begun.
    [[nodiscard]] bool holdsLoginPicture() const { return heldFrameTimerArmed(m_heldFramePhase); }
    // The pointer the login screen left here, with the scale and transform this output has or is about to have.
    struct HandedPointer {
      LoginPointer pointer;
      double scale = 1.0;
      wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
    };
    [[nodiscard]] std::optional<HandedPointer> loginPointer() const;
    // Part of the desktop and powered: a target for windows, focus, and rules.
    [[nodiscard]] bool onDesktop() const;
    // Theme switch (dsk_shell_v1 freeze_frame / thaw_frame): what the output does with the snapshot for `serial`.
    void onThemeFreeze(uint32_t serial);
    void onThemeThaw(uint32_t serial);
    // True while this output owes the shell its frame copy.
    [[nodiscard]] bool themeCapturing() const noexcept;
    // The frame freeze a theme switch or a capture still holds this output with.
    [[nodiscard]] ScreenFreeze& freeze() const { return *m_freeze; }
    // The buffer-pixel boxes of every secure surface or secure copy on this output in a frame drawn now; `zoom`: set
    // when the frame is magnified.
    [[nodiscard]] std::vector<wlr_box> secureFrameBoxes(const DskSurfaceManager& dsk, const ZoomFrame* zoom) const;
    // Draws `frame` into `copy`, of the same size, with `boxes` painted black; false when it cannot.
    [[nodiscard]] bool paintRedacted(wlr_buffer* frame, wlr_buffer* copy, const std::vector<wlr_box>& boxes) const;
    // A mirroring output leaves the desktop and follows `source`'s power, showing its frames letterboxed.
    [[nodiscard]] Output* mirrorSource() const { return m_mirrorSource; }
    // `applyState` false leaves the backend alone, for callers that already committed the output's power state.
    void setMirrorSource(Output* source, bool applyState = true);
    // Ends the mirror link without touching the backend or clients, so teardown can destroy outputs in any order.
    void dropMirrorSource();
    [[nodiscard]] HdrMode hdrMode() const;
    [[nodiscard]] bool hdrRequested() const;
    [[nodiscard]] bool hdrActive() const override;
    // The transform from desktop content to this display's colors, or null. An HDR display takes standard colors and
    // corrects them itself.
    [[nodiscard]] wlr_color_transform* displayTransform(bool hdr) const override;
    [[nodiscard]] bool automaticHdrAvailable() const;
    [[nodiscard]] bool bitDepthActive() const;
    [[nodiscard]] const std::string& hdrFallbackReason() const { return m_hdrFallbackReason; }
    [[nodiscard]] float configuredSdrWhite() const;
    [[nodiscard]] float sdrWhite() const;
    [[nodiscard]] SdrTransfer configuredSdrTransfer() const;
    void setRuntimeSdrWhite(float nits);
    [[nodiscard]] int configuredBitDepth() const;
    [[nodiscard]] const std::string& bitDepthFallbackReason() const { return m_bitDepthFallbackReason; }
    [[nodiscard]] bool configuredDirectScanoutEnabled() const;
    [[nodiscard]] bool configuredTearingAllowed() const;
    // Whether a workspace step wraps around the ends of this output's inventory.
    [[nodiscard]] bool configuredCyclicWorkspaces() const;
    [[nodiscard]] bool tearingRequested() const;
    [[nodiscard]] bool lastCommitTearing() const { return m_lastCommitTearing; }
    [[nodiscard]] const std::optional<uint32_t>& lastPresentationFlags() const { return m_lastPresentationFlags; }
    [[nodiscard]] const std::optional<bool>& lastPresentationPresented() const { return m_lastPresentationPresented; }
    [[nodiscard]] std::optional<bool> lastPresentationVsync() const;
    [[nodiscard]] const std::string& tearingFallbackReason() const { return m_tearingFallbackReason; }
    // The latest scene buffer accepted by the backend, independently of the log's settling interval.
    [[nodiscard]] const DirectScanoutState& directScanout() const { return m_directScanout.current(); }
    [[nodiscard]] const DirectScanoutTracker& directScanoutTracker() const { return m_directScanout; }
    // Why the latest composited frame kept its nodes off overlay planes, or null. Live, never settled: it can change
    // every frame.
    [[nodiscard]] const char* overlayRefusal() const;
    // Capture listeners read the commit event's buffer. For the commits of one state, onFirst runs first in the commit
    // signal and points the event at a copy with every secure surface (dsk_surface_v1.set_secure) painted black;
    // onLast, connected at construction, points it back before any listener connected later.
    class CaptureRedaction {
    public:
      // `zoom`: set when `state.buffer` is magnified; captures then get the frame before magnifying.
      CaptureRedaction(Output& output, const wlr_output_state& state, const ZoomFrame* zoom = nullptr);
      ~CaptureRedaction();
      CaptureRedaction(const CaptureRedaction&) = delete;
      CaptureRedaction& operator=(const CaptureRedaction&) = delete;

    private:
      static void onFirst(wl_listener* listener, void* data);
      static void onLast(wl_listener* listener, void* data);
      Output& m_output;
      wlr_buffer* m_buffer = nullptr;
      const ZoomFrame* m_zoom = nullptr;
      wl_listener m_first{};
      wl_listener m_last{};
      wlr_buffer* m_redacted = nullptr;
    };
    // Observe only the scene state submitted by this attempt. Commit events also cover successful child commits
    // when a grouped output transaction later fails on another backend.
    // What made a frame a client buffer alone on the primary plane: the layout on this output and the kind of buffer.
    struct PlainScanout {
      uint64_t layoutSerial = 0;
      uint32_t format = 0;
      uint64_t modifier = 0;
      int width = 0;
      int height = 0;
      bool operator==(const PlainScanout&) const = default;
    };
    class SceneCommit {
    public:
      // `grouped`: stay connected for the whole wlr_backend_commit; its later events for this buffer are not commits.
      SceneCommit(
          Output& output, const wlr_output_state& state, bool grouped = false, const ZoomFrame* zoom = nullptr
      );
      ~SceneCommit();
      SceneCommit(const SceneCommit&) = delete;
      SceneCommit& operator=(const SceneCommit&) = delete;
      // The built frame is a client buffer alone on the primary plane.
      [[nodiscard]] bool plainScanout() const { return m_plain.has_value(); }

    private:
      static void onCommit(SceneCommit* self, void* data);
      Output& m_output;
      wlr_buffer* m_buffer = nullptr;
      std::optional<PlainScanout> m_plain;
      CaptureRedaction m_redaction;
      bool m_grouped = false;
      bool m_counted = false;
      std::shared_ptr<const DirectScanoutState> m_state;
      Listener m_commit;
    };
    [[nodiscard]] bool tearingEligible(View* view) const;
    [[nodiscard]] bool tearingAllowed(const TearingWindow& window) const;
    void resetTearingState();
    void applyDirectScanoutConfig() override;
    // Zoom, a mirror and the theme fade read the frame back, so everything on screen has to be composited into it.
    [[nodiscard]] bool frameRead() const;
    // Loads the configured color profile when the setting or the file changed, and says whether it did.
    bool applyColorProfileConfig();
    [[nodiscard]] const ColorProfile& colorProfile() const { return m_colorProfile; }
    // A pixel (R G B) of the last frame as the display gets it, in buffer coordinates; nullopt without one.
    [[nodiscard]] std::optional<std::array<uint8_t, 3>> displayPixelForTest(int x, int y) const;
    // Whether the display describes its own colors, for color_profile = "display".
    [[nodiscard]] bool describesColors() const;
    void applyCursorConfig();
    // Compare the live hardware cursor against the snapshot and, when it
    // changed and a cursor-metadata consumer wants it, damage the box it left
    // and the box it entered, so the transition reaches a delivered frame.
    // Called once per frame, before the needs_frame test, so the frame already
    // running commits the damage. Single-threaded, non-blocking, bounded per
    // output.
    bool paceCursorPlaneTransition();
    // Zoom, a mirror, a capture or a mode change draws the cursor in software, which keeps direct scanout off. Once per
    // frame: some frames after the last lock ends, the cursor goes back to its plane.
    void restoreCursorPlane();
#ifdef ANDROMEDA_TEST_IPC
    // Harness-only: a headless output has no picture of a login screen to hold. False when it could not make one.
    // `onPlanes` holds one of two planes: a red strip along the top of a picture that is black below it, where the
    // other plane is green.
    bool holdLoginPictureForTest(std::optional<LoginPointer> pointer, bool onPlanes);
    void releaseLoginPictureForTest() { advanceHeldFrame(HeldFrameEvent::TimerFired); }
    // Harness-only: synthesize the plane sample a headless backend cannot produce.
    void setSyntheticPlaneCursorForTest(
        double x, double y, bool visible, std::uintptr_t image, int width, int height, int hotspotX, int hotspotY
    );
    // Harness-only: headless outputs report the refresh their frame timer runs at.
    static void setHeadlessRefreshForTest(bool on) { s_headlessRefreshNs = on ? 16'000'000 : 0; }
    // Harness-only: the next frame of an output fails at its commit.
    static void failNextFrameCommitForTest() { s_failNextFrameCommit = true; }
    // Harness-only: no frame is drawn, committed or due, so no frame event is on its way that would end a pretend flip.
    [[nodiscard]] bool frameIdleForTest() const {
      return m_frameState == FrameState::Idle && !m_output->frame_pending && m_output->idle_frame == nullptr;
    }
#endif
    // True only for sessions needing separate cursor metadata
    [[nodiscard]] bool needsCursorCapturePacing() const;
    // Re-evaluate fullscreen-controlled VRR after a view or workspace changes.
    void updateVrr();
    // Adds the wanted VRR value to a frame commit when the backend accepts it; the value it adds, if any.
    std::optional<bool> addVrrChange(wlr_output_state& state);
    // Re-evaluate automatic HDR after surface color, fullscreen, visibility,
    // or output membership changes.
    void updateHdr();
    // Re-evaluate HDR after `view` left; the view has already invalidated its refs, so an auto owner is gone.
    void onViewRemoved(const View* view);
    // A background layer surface mapped: the login held frame crosses to the session 300 ms later.
    void backgroundMapped();
    void scheduleFullFrame();
    // Resume redraws every shown output once; resumeStall then names the frame state of one that presented nothing.
    void noteResume();
    [[nodiscard]] std::optional<std::string> resumeStall() const;
    // Ends the wait for a page flip whose event a sleep lost: every later frame waits behind it, so the screen stays
    // on its last picture. False when the output waits for no flip.
    bool restartFlips();
    // Commit this custom mode and arrange around it. `refreshMHz` paces frames; 0 keeps the backend's default.
    void applyMode(int width, int height, int refreshMHz = 0);
    void handleExternalConfigChange();
    // Tell one surface this output's scale (fractional + integer preferred buffer scale). Both wlroots calls dedup
    // internally, so re-notifying is free. Shaped as a wlr_surface_iterator_func_t so shell for_each helpers can walk a
    // whole surface tree with it; `data` is the Output*.
    static void notifySurfaceScaleIter(wlr_surface* surface, int sx, int sy, void* data);

  private:
    [[nodiscard]] bool audioPending() const;
    // Flushed at the top of handleFrame, in Dirty declaration order: layer arrange defines the usable area, which the
    // layout depends on, which the chrome over it depends on.
    void flushDirty();

    Dirty m_dirty = Dirty::None;

    static void onFrame(Output* self, void* data);
    // Runs handleFrame and reports a stall.
    void runFrame();
    // Holds this frame event until just before the next vblank, for a scanned-out fullscreen client that overtakes the
    // display or has no new frame yet (late_latch.h). False: draw now, with the callbacks held or not.
    bool holdForLateLatch();
    // The callbacks and the barriers that a frame taken early left for later.
    void sendHeldCallbacks();
    // The committed frame has its content: updates that waited for that apply, and show in the next one.
    void releaseLatched();
    // Whether a round of frame callbacks may go out now: one per refresh, so a client that draws a frame per callback
    // draws one per refresh, and one for each frame that asks to tear. Counts the round as sent. Always true without a
    // fixed refresh rate.
    bool frameDoneRoundDue(uint64_t nowNs, bool tearing);
    static void onLateLatch(void* data);
    enum class LateLatchWait { None, Frame, Callbacks };
    // Sets the timer for `wait` to an absolute CLOCK_MONOTONIC instant. False, and nothing waits, without a timer.
    bool armLateLatch(LateLatchWait wait, uint64_t untilNs);
    // Ends a wait for a frame event that takes its frame itself. Callbacks that wait never get lost with it.
    void endLateLatchWait();
    // Whether the scanned-out surface's newest frame still has a callback or a barrier to answer. Not the surfaces it
    // covers: theirs are never answered.
    [[nodiscard]] bool clientWaitsForUs(const wlr_surface* surface) const;
    static void onRequestState(Output* self, void* data);
    static void onPresent(Output* self, void* data);
    // An output that turns off shows nothing: its last frame goes.
    static void onCommitted(Output* self, void* data);
    static void onDestroy(Output* self, void* data);
    static int onFrameRetryTimer(void* data);
    // After a submit: the frame that something asked for while it was in flight.
    void submitEnded(bool dirty);
    [[nodiscard]] bool tickDue() const;
    static int onTickTimer(void* data);
    static void onTickIdle(void* data);
    static int onBackdropTimer(void* data);
    // Reads finished backdrop samples of liquid layers on this output; re-checks in 16 ms while one is in flight.
    void pollBackdrops();
    static int onEffectFrameTimer(void* data);
    static int onDirectScanoutTimer(void* data);
    // Once this output has shown no new frame for kSettleQuiet: finishes the stored backdrop, and takes a window that
    // stopped changing off its own plane.
    static int onSettleTimer(void* data);

    void handleFrame();
    // Commits the frame handleFrame built, once the render thread ran its GPU submits (`submitted` false when one
    // failed), then does the post-commit work.
    void completeFrame(bool submitted);
    void completeMirrorFrame(bool submitted);
    static void onFrameSubmitted(void* data, bool ok);
    static void onRendererHome(void* data, bool ok);
    void handleRequestState(void* data);
    void handlePresent(void* data);
    void handleDestroy();
    // Full configuration stages geometry. Frame-bound HDR transitions reuse
    // the live geometry and carry a freshly rendered scene buffer.
    // `restore` is the power state a failed commit returns to.
    // Where a configured-state run started: its submit completes what that caller did after it.
    enum class ConfiguredOrigin : uint8_t { Request, SceneFrame, MirrorFrame };
    // What finishConfiguredState records once the configured state committed or failed.
    struct ConfiguredFinishData {
      bool enabled = false;
      bool hdrRequested = false;
      bool stageGeometry = false;
      bool usedModeFallback = false;
      bool scaleStaged = false;
      bool hdrRejected = false;
      std::optional<double> configuredScale;
      float previousScale = 0.0F;
      int bitDepth = 0;
      std::string pendingHdrFail;
      std::string pendingSdr10Fail;
    };
    // A configured state built under deferred submits; completeConfiguredSubmit commits it after the kick.
    struct ConfiguredSubmit {
      ConfiguredRun run{};
      ConfiguredOrigin origin = ConfiguredOrigin::Request;
      ConfiguredFinishData finish;
      wlr_output_state state{};
      wlr_scene_rect* secureMask = nullptr;
    };
    // Pending also when the run waits for the render thread; m_configuredSubmit then holds it.
    [[nodiscard]] CommitResult applyConfiguredState(
        PowerState restore, bool stageGeometry = true, ConfiguredOrigin origin = ConfiguredOrigin::Request
    );
    [[nodiscard]] CommitResult runConfiguredState(const ConfiguredRun& run, ConfiguredOrigin origin);
    // Nothing when the chosen state was built and waits for the render thread (m_configuredSubmit).
    [[nodiscard]] std::optional<CommitOutcome>
    commitConfiguredState(const ConfiguredRun& run, ConfiguredOrigin origin, std::string_view& failure);
    [[nodiscard]] bool submitConfiguredState(ConfiguredSubmit&& submit);
    [[nodiscard]] CommitOutcome finishConfiguredState(
        const ConfiguredFinishData& data, wlr_output_state& state, bool committed, bool busy, std::string_view& failure
    );
    [[nodiscard]] CommitResult finishConfiguredRun(const ConfiguredRun& run, CommitOutcome outcome, std::string_view failure);
    static void onConfiguredSubmitted(void* data, bool ok);
    // Runs the configured run that waited for the render thread (ConfiguredWait::Render).
    static void onConfiguredRenderReady(void* data, bool ok);
    // Runs a run that waits for the render thread once no frame is in flight and the GL context is home.
    void resumeConfiguredRun();
    // The mode output-create asked for wins over the output section's; nothing when neither sets one.
    [[nodiscard]] const OutputMode* requestedMode(const OutputRule* rule) const;
    // No frame or configured state is in flight and the render thread does not hold the GL context.
    [[nodiscard]] bool renderIdle() const;
    void completeConfiguredSubmit(bool submitted);
    [[nodiscard]] PowerState powerState() const { return {.desktopEnabled = m_desktopEnabled, .dpmsOff = m_dpmsOff}; }
    [[nodiscard]] bool configuredPowered() const;
    // Commits a power change from `previous` and refreshes what follows the panel's power.
    [[nodiscard]] bool applyPowerChange(PowerState previous);
    [[nodiscard]] bool configuredVrrEnabled() const;
    [[nodiscard]] bool vrrMayBlank(bool enabled) const;
    [[nodiscard]] bool vrrRejected(bool enabled) const;
    void setHdrFallbackReason(std::string_view reason);
    void setBitDepthFallbackReason(std::string_view reason);
    void updateSceneSdrWhite();
    void updateSceneHdrWhitePoint(wlr_gamma_control_v1* control);
    void armFrameRetry(int delayMs);
    // Shared and rebuilt only on change: it is read on every scene commit.
    [[nodiscard]] std::shared_ptr<const DirectScanoutState> builtDirectScanout();
    void recordDirectScanout(const DirectScanoutState& state, uint32_t commitSeq);
    void absorbGroupedCommit(uint32_t commitSeq) { m_directScanout.absorbGroupedCommit(commitSeq); }
    void armEffectFrame(uint64_t nowMsec);
    // Render locks other than this output's animation lock.
    [[nodiscard]] int externalRenderLocks() const;
    // The screencopy and image-copy share of `externalLocks`: export-dmabuf frames do not count.
    [[nodiscard]] int captureRenderLocks(int externalLocks) const;
    // A capture holding `captureLocks` must see frames without in-place effects.
    [[nodiscard]] bool effectCapturePending(int captureLocks) const;
    void disarmEffectFrame();
    wlr_output_layout_output* addToLayout();
    void arrangeLayer(wlr_scene_tree* tree, const wlr_box* fullArea, wlr_box* usableArea, bool exclusive);
    void updateOptimizedBlur(const wlr_box& fullArea);
    void attachMirrorTarget();
    void detachMirrorTarget();
    // `frame` was committed. `zoom`: set when it is magnified.
    void noteFrame(wlr_buffer* frame, const ZoomFrame* zoom);
    void forgetFrame();
    // The buffer pixels an output-local logical `box` covers in a frame; `view`: seen through the magnifier.
    [[nodiscard]] wlr_box framePixels(const wlr_box& box, const ZoomPlacement* view) const;
    // A locked opaque black buffer of `width` x `height`.
    [[nodiscard]] wlr_buffer* lockedBlackBuffer(int width, int height);
    // A locked copy of `frame` with `boxes` painted black, or a locked all-black buffer when drawing it fails.
    [[nodiscard]] wlr_buffer* redactFrame(wlr_buffer* frame, const std::vector<wlr_box>& boxes);
    // A locked copy of this output's `frame` for captures, with every secure surface painted black; null when the
    // captures read the frame as it is. A mirror target redacts the source frame it shows.
    wlr_buffer* redactedCaptureFrame(wlr_buffer* frame, const ZoomFrame* zoom);
    // A capture of this screen, or of an output that mirrors it, has surfaces to leave out.
    [[nodiscard]] bool captureExclusionWanted() const;
    // Around a scene build: whether it is to leave them out of the capture copy, then what it did.
    [[nodiscard]] bool prepareCaptureExclusion();
    void noteCaptureExclusion(bool asked);
    void updateHdrAvailability(bool activationRejected = false);

    const ModelContext& m_model;
    wlr_output* m_output = nullptr;
    float m_defaultScale = 1.0F;
    std::optional<HdrStaticMetadata> m_hdrStaticMetadata;
    std::optional<float> m_runtimeSdrWhite;
    wlr_scene_output* m_sceneOutput = nullptr;
    OutputZoom m_zoom{m_model, *this, *this};
    wlr_scene_tree* m_layerTrees[kLayerCount]{};
    wlr_scene_tree* m_desktopCoverTree = nullptr; // see Server::desktopCoverTree
    wlr_scene_tree* m_layerPopupTrees[kLayerCount]{};
    wlr_scene_tree* m_viewRoot = nullptr;
    wlr_scene_tree* m_fullscreenRoot = nullptr;
    wlr_scene_tree* m_pinnedRoot = nullptr;
    wlr_scene_optimized_blur* m_optimizedBlur = nullptr;
    // Blur was on at the last arrange, so its buffers are still to be freed when it goes off.
    bool m_blurWasOn = false;
    std::unique_ptr<OutputContent> m_content;
    wlr_box m_localUsableArea{};
    wlr_box m_localTilingArea{};
    KeyboardRoom m_localKeyboard;
    int m_keyboardZone = 0; // what the on-screen keyboard reserves at the bottom of the usable area
    int m_arrangedKeyboardZone = 0;
    wlr_box m_arrangedUsableArea{};
    wlr_box m_arrangedTilingArea{};
    KeyboardRoom m_arrangedKeyboard;
    uint64_t m_keyboardMovedMs = 0;
    int m_arrangedLayoutX = 0;
    int m_arrangedLayoutY = 0;

    bool m_handlingFrame = false;
    // Idle -> Submitting (handleFrame kicked the render thread) -> Idle (completeFrame). A frame event while
    // Submitting makes it SubmittingDirty, which schedules one more frame on completion.
    // WaitingContext: another output's submit holds the GL context; the frame is scheduled again when it returns.
    enum class FrameState : uint8_t { Idle, WaitingContext, Submitting, SubmittingDirty };
    FrameState m_frameState = FrameState::Idle;
    uint64_t m_presentCount = 0;
    uint64_t m_presentsAtResume = 0;
    // What handleFrame passes to completeFrame across the render thread's submit.
    struct PendingFrame {
      timespec now{};
      uint64_t nowMsec = 0;
      bool requestTearing = false;
      bool effectsEligible = false;
      bool animationsActive = false;
      // Counts in m_effectFrames once a configured state this frame submitted is applied.
      bool effectFrame = false;
      bool rendered = false;
      bool built = false;
      bool gammaPending = false;
      bool commitFailed = false;
      bool busyRetry = false;
      // The frame's round of callbacks is settled before the render: sent, or left to the next refresh. A round after
      // the commit would answer the callbacks clients asked for meanwhile within the same refresh.
      bool frameDoneSettled = false;
      // Its callbacks and barriers belong to the late latch, which may answer them before this frame is committed.
      bool callbacksHeld = false;
      // A mirror frame: completeMirrorFrame commits it.
      bool mirror = false;
      wlr_output_state state{};
      std::optional<ZoomFrame> zoom;
      // A still's buffers for this frame.
      std::unique_ptr<StillTake> still;
      // It composes a held still, so it is not what the desktop looks like.
      bool showsStill = false;
    };
    std::optional<PendingFrame> m_pendingFrame;
    std::optional<ConfiguredSubmit> m_configuredSubmit;
    // output-create's mode (refresh included, which paces frames); a virtual output keeps it.
    std::optional<OutputMode> m_createdMode;
    StallProbe m_stallProbe;
    ConfiguredCommit m_configuredCommit;
    bool m_gammaDirty = false;
    ColorProfile m_colorProfile;
    bool m_colorProfileWaits = false; // HDR was on at the last commit
    bool m_softwareCursorLocked = false;
    bool m_hadCursorPlane = false;
    // Frames until the cursor tries for a plane again. A new output starts with one try due: until its first modeset it
    // has no CRTC, and the backend refuses the cursor a plane.
    static constexpr int kCursorPlaneRetryFrames = 30;
    std::optional<int> m_cursorPlaneFrames = kCursorPlaneRetryFrames;
    bool m_animationRenderLocked = false;
    // EBUSY page flips per one-second log window.
    struct {
      std::chrono::steady_clock::time_point since;
      int busy = 0;
      int retriedOk = 0;
      int gaveUp = 0;
    } m_busyStats;
    int m_busyRetries = 0;
    uint64_t m_pointerSceneSerial = 0;
    CursorPlaneState m_lastCursorPlane{};
#ifdef ANDROMEDA_TEST_IPC
    std::optional<CursorPlaneState> m_syntheticPlaneCursor;
    inline static int s_headlessRefreshNs = 0;
    inline static bool s_failNextFrameCommit = false;
#endif
    bool m_desktopEnabled = true;
    bool m_dpmsOff = false;
    bool m_unlit = false; // off because its modeset failed, not because something asked for it
    bool m_lidDark = false;
    bool m_sleepDark = false;
    bool m_modeFallbackWarned = false;
    std::optional<FormatTier> m_vrrDroppedTier;
    bool m_fullscreenHdrRequested = false;
    HdrTransition m_hdrTransition;
    // Retain an activation rejection until an explicit output reconfiguration
    // probes support again. Ordinary SDR frames must not re-advertise it.
    bool m_hdrAvailable = false;
    // VRR value the backend refused; not retried until the wanted value changes, or until a modeset may help.
    std::optional<bool> m_vrrRejected;
    bool m_vrrRejectedWithMode = false;
    bool m_vrrPending = false; // a VRR change waiting for the next frame commit
    std::optional<std::string> m_fullscreenApp;
    bool m_lastCommitTearing = false;
    bool m_trackingPresentation = false;
    // Cadence of the last presented frame, which places this output's animation samples on its vblanks. 0 while
    // unknown, including under adaptive sync, whose refresh varies.
    uint64_t m_lastPresentNs = 0;
    uint64_t m_refreshNs = 0;
    uint64_t m_flipNs = 0; // the vblank the last committed frame takes; 0 while unknown
    FrameDoneRounds m_frameDoneRounds;
    uint64_t m_lastPresentSeq = 0;
    uint64_t m_lastPresentHandledNs = 0;
    bool m_appliedConfiguredScale = false;
    std::optional<wl_output_transform> m_turn;
    wl_output_transform m_chosenTransform = WL_OUTPUT_TRANSFORM_NORMAL;
    std::array<int, 2> m_turnShift{};
    wl_event_source* m_frameRetryTimer = nullptr;
    LateLatch m_lateLatch;
    PreciseTimer m_lateLatchTimer{onLateLatch, this};
    LateLatchWait m_lateLatchWait = LateLatchWait::None;
    uint64_t m_heldRoundVblankNs = 0; // the refresh whose callbacks wait
    uint64_t m_lateLatchFrames = 0;
    uint64_t m_earlyFrames = 0;
    bool m_frameRetryArmed = false;
    wl_event_source* m_tickTimer = nullptr;
    bool m_tickArmed = false;
    bool m_tickWanted = false;  // asked for while a submit was in flight
    uint64_t m_lastFrameNs = 0; // the last frame event handled
    wl_event_source* m_backdropTimer = nullptr;
    // When m_backdropTimer fires; unset while it is idle.
    std::optional<std::chrono::steady_clock::time_point> m_backdropDue;
    InkGroups m_inkGroups;
    Output* m_mirrorSource = nullptr;
    int m_mirrorTargets = 0;
    // A mirror target draws only when its source delivered a new frame or a full redraw was asked for; every commit
    // produces another frame event, so drawing on each would redraw at the refresh rate forever.
    bool m_mirrorDirty = false;
    // Last committed frame, for the outputs that mirror this one and for glass that opens. Locked only for mirrors: a
    // lock takes the buffer out of rotation, and a glance at it for opening glass may as well see the frame after it.
    wlr_buffer* m_lastFrame = nullptr;
    bool m_lastFrameHeld = false;
    Listener m_lastFrameGone;
    // The magnifier's view when m_lastFrame is magnified as a whole; a lens leaves most of it as it is.
    std::optional<ZoomPlacement> m_lastFrameView;
    // The buffer-pixel boxes of the secure surfaces m_lastFrame shows; mirror targets redact their captures with them.
    // Measured only while a capture listens on a mirror target and a surface is secure; nullopt: not measured.
    std::optional<std::vector<wlr_box>> m_lastFrameSecure;
    // What the last scene build's capture copy did about excluded surfaces, and the same for m_lastFrame; nullopt:
    // the build was not asked to leave them out, so no capture may read its frame while any are.
    std::optional<wlr_scene_capture_exclusion> m_exclusion;
    std::optional<wlr_scene_capture_exclusion> m_lastFrameExclusion;
    // One opaque black frame, reused while redaction fails; this output holds one lock on it.
    wlr_buffer* m_blackFrame = nullptr;
    wl_event_source* m_effectFrameTimer = nullptr;
    wl_event_source* m_directScanoutTimer = nullptr;
    static constexpr std::chrono::milliseconds kSettleQuiet{2000};
    wl_event_source* m_settleTimer = nullptr;
    bool m_settleArmed = false;
    std::chrono::steady_clock::time_point m_lastCommit{};
    // Login cross (output/held_frame.h): the greeter's frame until the shell's wallpaper commits (+300 ms for the bar)
    // or 3 s pass.
    std::unique_ptr<HeldFrame> m_heldFrame;
    std::optional<LoginPointer> m_loginPointer;
    std::vector<ForeignPlane> m_foreignPlanes; // until the first present
    bool m_awaitingFirstFrame = false;
    wl_event_source* m_heldFrameTimer = nullptr;
    int m_heldFrameLooks = 0; // looks past kHeldFrameMs that found the desktop empty
    std::unique_ptr<ScreenFreeze> m_freeze;
    HeldFramePhase m_heldFramePhase = HeldFramePhase::Gone;
    // The frame clock at the login cross's last step, ms; empty before its first.
    std::optional<double> m_heldFrameStepMs;
    void advanceHeldFrame(HeldFrameEvent event);
    [[nodiscard]] bool greeterShowsNothing() const;
    void dropHeldFrame() { advanceHeldFrame(HeldFrameEvent::Dropped); }
    // The CRTC frame is in panel pixels: it maps 1:1 only onto an unrotated output of the same mode.
    [[nodiscard]] bool heldFrameFits(const wlr_output_state* staged) const;
    [[nodiscard]] double stagedScale(const wlr_output_state* staged) const;
    void placeHeldFrame(const wlr_output_state* staged);
    void stepHeldFrame(double nowMsec);
    static int onHeldFrameTimer(void* data);
    DirectScanoutTracker m_directScanout;
    uint64_t m_lastEffectFrameMsec = 0;
    bool m_effectFrameDue = false;
    bool m_effectFrameArmed = false;
    EffectSlot m_screenEffectSlot;
    EffectAudio m_effectAudio{}; // bands and availability latched at the last effect frame
    uint64_t m_effectFrames = 0;
    // ANDROMEDA_FRAME_LOG: GPU timer queries, read two frames later so the GPU is done (tests/glass-bench.sh).
    struct FrameTimers;
    std::unique_ptr<FrameTimers> m_frameTimers;
    float m_effectSeconds = 0.0F;
    bool m_outputEffectsTimed = false; // a visible screen or cursor instance here reads andromeda_time
    char m_cursorEffectOwner{};        // ledger identity of the cursor slot; the screen slot uses `this`
    bool m_effectCaptureBuilt = false; // the last built frame had an effect capture pending
    std::string m_hdrFallbackReason;
    std::string m_tearingFallbackReason;
    std::string m_bitDepthFallbackReason;
    std::optional<bool> m_lastPresentationPresented;
    std::optional<uint32_t> m_lastPresentationFlags;
    uint32_t m_trackedPresentationCommitSeq = 0;
#ifdef TRACY_ENABLE
    const char* m_tracyIntervalPlot = nullptr;
    const char* m_tracyVblankPlot = nullptr;
    int64_t m_tracyLastPresentNs = 0;
    unsigned m_tracyLastPresentSeq = 0;
#endif
    TearingCommitRecovery m_tearingRecovery;
    std::shared_ptr<const DirectScanoutState> m_builtScanout = std::make_shared<const DirectScanoutState>();
    // `buffer` as a plain scanout in the scene as it is now; unset for a buffer no plane can take.
    [[nodiscard]] std::optional<PlainScanout> plainScanoutOf(const wlr_scene_buffer* buffer) const;
    // Of the last frame the backend accepted; unset when that frame was drawn or sits on an overlay plane.
    std::optional<PlainScanout> m_plainScanout;
    // Buffer layout of the last passed async page-flip test, reused while the layout stays the same.
    struct TearingTest {
      uint32_t format = 0;
      uint64_t modifier = 0;
      int width = 0;
      int height = 0;
      uint32_t committed = 0;
      size_t layers = 0;
      bool operator==(const TearingTest&) const = default;
    };
    std::optional<TearingTest> m_tearingTest;

    Listener m_frame;
    Listener m_requestState;
    Listener m_present;
    Listener m_committed;
#ifdef ANDROMEDA_TEST_IPC
    [[nodiscard]] bool holdForRecorder();
    std::optional<std::vector<std::int64_t>> m_frameTimes;
    std::function<bool()> m_recorderReady;
    uint64_t m_heldSinceNs = 0;
#endif
    Listener m_destroy;
  };

} // namespace andromeda
