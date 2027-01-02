#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"
#include "protocols/glass_material.h"
#include "protocols/glass_role.h"
#include "render/core/render_styles.h"
#include "render/core/wallpaper_types.h"
#include "render/render_target.h"
#if defined(__APPLE__)
#include "render/backend/native_egl_window.h"
#endif

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

class AnimationManager;
class FrameStatsSink;
class NativeEglWindow;
class Node;
class RenderContext;
class Surface;

struct InputRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool operator==(const InputRect&) const = default;
};

// Surface-local logical px; fractional, so a rotated card turns about its exact centre.
struct GlassRect {
  float x = 0.0F;
  float y = 0.0F;
  float width = 0.0F;
  float height = 0.0F;

  static GlassRect from(const InputRect& r) {
    return {static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.width), static_cast<float>(r.height)};
  }
  bool operator==(const GlassRect&) const = default;
};

// Per-corner glass radii, px; a negative one is a concave flare of that size outside the card rect. The two flares of a
// left or right side run along that side, any other along its top or bottom edge; `flareAcross` turns each one.
struct GlassCorners {
  Radii radii;
  bool flareAcross = false;

  bool operator==(const GlassCorners&) const = default;
};

// GlassCorners of a shape drawn with CornerShapes: a concave corner becomes a flare. Each radius stops at `maxRadius`.
[[nodiscard]] GlassCorners glassCorners(const CornerShapes& shapes, const Radii& radii, float maxRadius, bool flareAcross);

// One radius at every corner, or GlassCorners. A rotated card takes one radius.
using GlassRadius = std::variant<float, GlassCorners>;

// A rounded glass card in surface-local logical px.
struct GlassCard {
  GlassRect rect;
  GlassRadius radius = 0.0F;
  // Radians clockwise about the centre of `rect`, which stays unrotated.
  float rotation = 0.0F;
  // What a compositor without glass roles draws, its tint in the palette tone of `node`.
  glass::Material material;
  float opacity = 1.0F; // of the whole glass
  const Node* node = nullptr;
  // The role of the glass. The compositor draws it from the role table and picks the ink that `inkRoot` shows. Cards with
  // one `inkGroup` id share an ink, across surfaces.
  std::optional<glass::Role> role;
  // The compositor draws the role's shadow (glass::shadowLevel). Without glass roles the client draws its own.
  bool shadow = false;
  std::uint32_t inkGroup = 0;
  Node* inkRoot = nullptr;
};

// The glass a new surface will show once its content is drawn, in surface-local logical px. The compositor picks its ink
// from what lies there while the content is prepared.
struct OpeningGlass {
  glass::Role role = glass::Role::Panel;
  InputRect rect{};
  // The surface goes on showing the glass of this one and looks the same. Read only while the new surface initializes.
  const Surface* goesOnFrom = nullptr;
};

struct SurfaceIdleProfileEntry {
  std::string label;
  std::uint64_t requestUpdate = 0;
  std::uint64_t requestUpdateOnly = 0;
  std::uint64_t requestLayout = 0;
  std::uint64_t requestRedraw = 0;
  std::uint64_t requestPlacement = 0;
  std::uint64_t queuedFrameWork = 0;
  std::uint64_t processedFrameWork = 0;
  std::uint64_t queuedRenders = 0;
  std::uint64_t processedQueuedRenders = 0;
  std::uint64_t prepareCallbacks = 0;
  std::uint64_t frameTicks = 0;
  std::uint64_t animationTicks = 0;
  std::uint64_t updateCallbacks = 0;
  std::uint64_t renders = 0;
  double prepareMs = 0.0;
  double frameTickMs = 0.0;
  double animationMs = 0.0;
  double updateMs = 0.0;
  double renderMs = 0.0;
};

struct SurfaceIdleProfileSnapshot {
  SurfaceIdleProfileEntry total;
  std::vector<SurfaceIdleProfileEntry> surfaces;
};

// The surfaces one source file owns.
struct SurfaceUse {
  std::string_view file;
  std::uint64_t frames = 0; // drawn since the start, those of closed surfaces too
  std::size_t drawable = 0; // surfaces with buffers now
  std::size_t bytes = 0;    // one full picture of each
};

// What the user can see of a toplevel window, from the compositor (dsk_surface_v1.presence). Off: the session is
// locked or every output the window is on is off. Hidden: minimized, on another workspace or a background tab.
// Occluded: opaque windows cover all of it. Layer surfaces get only Shown or Off. Other surfaces, and compositors
// without the event, stay Shown.
enum class SurfacePresence : std::uint8_t { Shown, Occluded, Hidden, Off };

// A window-system surface that draws a scene: render target, frame pacing, scale and damage. A platform subclass
// (WaylandSurface) owns the native surface and implements the protected hooks.
class Surface {
public:
  using ConfigureCallback = std::function<void(std::uint32_t width, std::uint32_t height)>;
  // Both false: only requestPlacement() asked.
  using PrepareFrameCallback = std::function<void(bool needsUpdate, bool needsLayout)>;
  using UpdateCallback = std::function<void()>;
  using FrameTickCallback = std::function<void(float deltaMs)>;
  // EveryRedraw: each redraw asks for a tick on the next frame callback, so a tick that redraws keeps ticking.
  // OnRequest: ticks run only after requestFrameTick(); a lone redraw then asks for no frame callback.
  enum class FrameTicks : std::uint8_t { EveryRedraw, OnRequest };
  using ScaleChangedCallback = std::function<void(float scale)>;
  using PresenceChangedCallback = std::function<void(SurfacePresence presence)>;

  Surface();
  virtual ~Surface();

  Surface(const Surface&) = delete;
  Surface& operator=(const Surface&) = delete;

  virtual bool initialize() = 0;
#if defined(__APPLE__)
  [[nodiscard]] virtual std::unique_ptr<NativeVideoPlane> createVideoPlane() { return {}; }
#endif

  // A popup of this surface needs keyboard focus while open; a keyboard-inert shell layer lends it until false.
  virtual void setPopupKeyboardFocus(bool /*lend*/) {}
  // A desktop-shell layer (bar, panel, dock), not an application window or popup.
  [[nodiscard]] virtual bool isShellLayer() const noexcept { return false; }

  [[nodiscard]] bool isRunning() const noexcept;
  [[nodiscard]] bool hasPresented() const noexcept { return m_presentedOnce; }

  void setConfigureCallback(ConfigureCallback callback);
  void setPrepareFrameCallback(PrepareFrameCallback callback);
  void setUpdateCallback(UpdateCallback callback);
  void setFrameTickCallback(FrameTickCallback callback, FrameTicks ticks = FrameTicks::EveryRedraw);
  void setScaleChangedCallback(ScaleChangedCallback callback);
  // The one visibility fact for content that only matters on screen (animations, polls, previews).
  [[nodiscard]] SurfacePresence presence() const noexcept { return m_presence; }
  // Frame ticks (animations, frame-tick widgets, decorative loops) run only while the presence is Shown; content
  // renders (configure, update, redraw) do not wait for it.
  [[nodiscard]] bool ticks() const noexcept { return m_presence == SurfacePresence::Shown; }
  // Runs when presence() changes.
  void setPresenceChangedCallback(PresenceChangedCallback callback) { m_presenceChangedCallback = std::move(callback); }
  // Emits right before the native surface goes: a popup of it that nobody else closes must go first.
  [[nodiscard]] Signal<>& ending() noexcept { return m_ending; }
  // Runs once, after the next render that swaps a new buffer.
  void callOnNextPresent(std::function<void()> callback) { m_nextPresentCallback = std::move(callback); }
  // Runs with a ready render target, before submitting this surface's frame. True: commit this frame even when the
  // scene drew nothing new, because a synchronized subsurface waits for that commit.
  void setBeforePresentCallback(std::function<bool()> callback) { m_beforePresentCallback = std::move(callback); }
  // Runs after a render submitted a frame or committed without a new buffer (for the before-present callback or
  // pending protocol state).
  void setPresentedCallback(std::function<void()> callback) { m_presentedCallback = std::move(callback); }
  virtual void setInputRegion(const std::vector<InputRect>& rects) = 0;
  virtual void setOpaqueRegion(const std::vector<InputRect>& rects) = 0;
  virtual void setBlurRegion(const std::vector<InputRect>& rects) = 0;
  // Declares the whole surface opaque, or not, from its next commit, so the compositor can skip what lies beneath it.
  virtual void setOpaque(bool opaque) = 0;
  virtual void clearBlurRegion() = 0;
  // The compositor draws each card as one glass shape where it can; otherwise it blurs the
  // rounded rects. With reduce transparency a shape gets no material. Cards from an earlier call that this one omits
  // disappear. Returns true when the compositor draws the material tint, so the client paints no fill.
  virtual bool setGlassCards(std::span<const GlassCard> cards);
  virtual bool supportsPopupGlassMotion() { return false; }
  // The compositor draws a card with a GlassCard::role from its role table.
  virtual bool supportsGlassRoles() { return false; }
  // Moves and fades the one card of setGlassCard without sending its material again (popup glass motion only).
  virtual void moveGlassCard(const GlassRect& /*rect*/, float /*radius*/, float /*opacity*/) {}
  bool setGlassCard(const GlassCard& card) { return setGlassCards({&card, 1}); }
  virtual void clearGlassCard() { clearBlurRegion(); }
  // An optional native material above this window's content, painting just the given subtree.
  // The subtree stays in the primary scene for input, layout and accessibility.
  virtual bool setInWindowGlass(Node& /*content*/, const GlassRect& /*rect*/, float /*radius*/, float /*opacity*/) {
    return false;
  }
  virtual void clearInWindowGlass() {}
  // Renders at this fraction of the output resolution, for a backdrop that is soft anyway. Needs viewport scaling;
  // without it the surface renders at full resolution.
  void setResolutionScale(float scale);
  // While held, the surface commits no buffer, so it stays unmapped; releasing it draws the next frame.
  void holdRender(bool held);
  // Makes the native target before the configure, for a size that is known ahead. It waits for the display server.
  void reserve(std::uint32_t width, std::uint32_t height);
  // By default the first frame waits up to 50 ms for pending content (image decodes), so the surface maps
  // complete. A surface that must show at once (the lock screen) skips the wait.
  void skipFirstFrameHold();
  void setDebugName(std::string name);
  // Counts its frames and pixels for the source file that calls; a surface without an owner counts under "".
  void setOwner(std::source_location where = std::source_location::current());
  // Window name for assistive technology; empty = derived from the debug name (layer namespace).
  void setAccessibleTitle(std::string title) { m_accessibleTitle = std::move(title); }

  // Approximates a rounded rectangle as a stack of horizontal axis-aligned strips
  // suitable for a region (which has no curve primitives). The four corner radii
  // are applied independently. `stripPx` is the strip height through the corner
  // bands; smaller is smoother but produces more rects.
  static std::vector<InputRect> tessellateRoundedRect(
      int x, int y, int w, int h, float tlRadius, float trRadius, float brRadius, float blRadius, int stripPx = 1
  );
  static std::vector<InputRect> tessellateRoundedRect(int x, int y, int w, int h, float radius, int stripPx = 1) {
    return tessellateRoundedRect(x, y, w, h, radius, radius, radius, radius, stripPx);
  }
  // Tessellates the same shape the rect shader rasterizes: per-corner Concave/Convex
  // curves around a logical body. (x, y, w, h) describes the BODY rect; the visual
  // rect is the body expanded outward by logicalInset (so callers don't need to
  // pre-compute the bounding box that hosts concave-corner bulges). Concave corners
  // extend outward into the inset margin; convex corners contract the body inward.
  static std::vector<InputRect> tessellateShape(
      int x, int y, int w, int h, const CornerShapes& corners, const RectInsets& logicalInset, const Radii& radii,
      int stripPx = 1
  );
  // The glass of GlassCorners on the clip (x, y, w, h), its flares included, as the compositor draws it.
  static std::vector<InputRect> tessellateCorners(int x, int y, int w, int h, const GlassCorners& corners);
  // The blur region of `cards`: the fallback of setGlassCards on a compositor without dsk shapes.
  static std::vector<InputRect> glassRegion(std::span<const GlassCard> cards);
  // Tessellates a rounded rectangle rotated by `rotationRad` around its center
  // (`centerX`, `centerY`) into axis-aligned horizontal strips. When `rotationRad`
  // is zero this reduces to a plain tessellateRoundedRect call.
  static std::vector<InputRect> tessellateRotatedRoundedRect(
      float centerX, float centerY, float width, float height, float radius, float rotationRad, int stripPx = 1
  );
  // True when any rect covers at least one pixel of a `width` x `height` surface.
  // Rects are surface-local, so they may legitimately sit partly or fully outside.
  static bool regionIntersectsBounds(const std::vector<InputRect>& rects, std::uint32_t width, std::uint32_t height);
  void requestUpdate();
  void requestUpdateOnly();
  void requestLayout();
  // Parts of the scene that are laid out already moved or changed size: the next prepare places them and lays out
  // nothing. An update or a layout due in the same frame places them too.
  void requestPlacement();
  void requestRedraw();
  void requestFrameTick();
  void renderNow();
  /// Discards an in-flight frame callback without losing queued work
  /// or the tick intent attached to that callback.
  void discardPendingFrameCallback();
  void setAnimationManager(AnimationManager* manager) noexcept { m_animationManager = manager; }
  void setSceneRoot(Node* root);
  // The compositor's backdrop density (0..1) of this window's glass: the scene root's ink lift glides to it, and with it
  // every dense fill (ColorSpec::dense) and the label ink. The first value applies at once.
  void setGlassDensity(float density);
  // Own: the window draws its own backdrop (a theme scene) under its content, so the compositor's density, which
  // describes the wallpaper, does not apply and the lift is 0.
  enum class GlassBackdrop : std::uint8_t { Compositor, Own };
  void setGlassBackdrop(GlassBackdrop backdrop);
  void setRenderContext(RenderContext* ctx);
  void setWallpaperMask(std::optional<WallpaperMaskDrawParams> mask);
  [[nodiscard]] RenderContext* renderContext() const noexcept { return m_renderContext; }
  [[nodiscard]] RenderTarget& renderTarget() noexcept { return m_renderTarget; }
  // Gave up its graphics buffers and has drawn nothing since; the next frame that draws makes new ones.
  [[nodiscard]] bool parked() const noexcept { return m_buffers == Buffers::Parked; }
  // Runs when the surface parks: its owner drops what only a redraw needs.
  void setParkedCallback(std::function<void()> callback) { m_parkedCallback = std::move(callback); }
  // Draws now what waited for the end of a workspace slide; input calls it.
  void land();
  [[nodiscard]] Node* sceneRoot() const noexcept { return m_sceneRoot; }
  [[nodiscard]] const std::string& debugName() const noexcept { return m_debugName; }
  [[nodiscard]] std::uint32_t width() const noexcept { return m_width; }
  [[nodiscard]] std::uint32_t height() const noexcept { return m_height; }
  [[nodiscard]] std::int32_t bufferScale() const noexcept { return m_bufferScale; }
  [[nodiscard]] float effectiveBufferScale() const noexcept;
  [[nodiscard]] std::uint32_t bufferWidthFor(std::uint32_t logicalWidth) const noexcept;
  [[nodiscard]] std::uint32_t bufferHeightFor(std::uint32_t logicalHeight) const noexcept;

  [[nodiscard]] static bool hasPendingFrameWork();
  // A first buffer was committed.
  [[nodiscard]] bool presentedOnce() const noexcept { return m_presentedOnce; }
  // A change waits to be drawn, or for the retry of a refused frame.
  [[nodiscard]] bool redrawPending() const noexcept;
  static void drainPendingFrameWork();
  [[nodiscard]] static bool hasPendingRenders();
  static void drainPendingRenders();
  [[nodiscard]] static SurfaceIdleProfileSnapshot takeIdleProfileSnapshot(bool reset);
  [[nodiscard]] static std::vector<SurfaceUse> uses();

protected:
  void applyGlassDensity(bool instant);
  // The platform layer reports the compositor's value; runs the callback only on a change.
  void setPresence(SurfacePresence presence);
  // Nothing shows the surface, live or as a preview.
  void setSuspended(bool suspended);
  void setFocused(bool focused);
  void setMoving(bool moving);
  // A new buffer went to the compositor at `at`; the rest delay runs from there.
  void framePresented(std::chrono::steady_clock::time_point at);
  // Platform hooks.
  [[nodiscard]] virtual bool hasNativeSurface() const noexcept = 0;
  [[nodiscard]] virtual std::unique_ptr<NativeEglWindow> createNativeWindow() = 0;
  [[nodiscard]] virtual bool frameCallbackPending() const noexcept = 0;
  // Asks for one frame callback with the next commit; it arrives as frameDone().
  virtual void requestFrameCallback() = 0;
  virtual void cancelFrameCallback() = 0;
  // Commits pending state without a new buffer.
  virtual void commitNative() = 0;
  virtual void prepareNativeOverlay() {}
  // True once per batch of protocol state that applies only on a commit and has not been committed yet.
  [[nodiscard]] virtual bool takeUncommittedState() noexcept { return false; }
  // Commits uncommitted state after this loop pass's renders, without waiting for a frame callback: the compositor
  // sends none to a surface it does not draw (off its output, culled, mid-reload), and an animation must still start.
  void queueStateCommit();
  // True when the platform scales the buffer to the logical size (fractional scale), so non-integer scales apply.
  [[nodiscard]] virtual bool scalesByViewport() const noexcept = 0;
  // Sends the buffer scale or viewport size for the current scale and logical size.
  virtual void applyNativeScale() = 0;
  [[nodiscard]] virtual FrameStatsSink* frameStats(bool create);

  virtual void onConfigure(std::uint32_t width, std::uint32_t height);
  virtual void render();
  [[nodiscard]] bool holdFirstFrame();
  virtual void onFrameCallbackDone();
  // True while onFrameCallbackDone must run after the next frame, so that frame asks for a callback.
  [[nodiscard]] virtual bool wantsFrameDone() const { return false; }
  virtual void onScaleChanged();

  // The platform delivers a frame callback; `callbackMs` is its timestamp in 32-bit milliseconds.
  void frameDone(std::uint32_t callbackMs);
  // Creates the render target once the native surface exists.
  void attachRenderTarget();
  // Seed the surface-local configured scale (/120 numerator) from a known output
  // before first sizing, so explicit-output roles measure at the right scale.
  void setConfiguredScaleNumerator(std::uint32_t numerator) noexcept;
  void updateOutputScale(std::int32_t bufferScale, std::uint32_t configuredScaleNumerator);
  // The compositor's preferred scale for this surface (/120 numerator).
  void setPreferredScaleNumerator(std::uint32_t numerator);
  [[nodiscard]] std::uint32_t preferredScaleNumerator() const noexcept { return m_preferredScaleNumerator; }
  void requestFrame();
  [[nodiscard]] bool needsFrameCallback(std::chrono::steady_clock::time_point now) const;
  // Stops frame work and drops the render target; the platform then destroys the native surface.
  void releaseRenderState();
  void trace(std::string_view event) const;
  [[nodiscard]] static bool traceEnabled();

  void setRunning(bool running) noexcept { m_running = running; }
  void setBufferScale(std::int32_t bufferScale) noexcept { m_bufferScale = bufferScale; }
  [[nodiscard]] bool configured() const noexcept { return m_configured; }
  // The first queued render prepares its content, then lets the loop read once what the platform sent meanwhile.
  void readEventsBeforeFirstRender() noexcept { m_eventsBeforeFirstRender = true; }

private:
  struct InvalidationToken {};

  void preparePendingFrame();
  // Moves what this frame's preparation started by one step, so the frame does not show it at its start value.
  void stepNewAnimations();
  void kickFrameLoop();
  void queueFrameWork(bool runFrameTick = false, float deltaMs = 0.0F);
  void cancelQueuedFrameWork();
  void processQueuedFrameWork();
  void queueRenderIfNeeded();
  void continueAnimationFrameLoop();
  void queueRender();
  void cancelQueuedRender();
  void renderQueuedFrame();
  void retryRender();
  void cancelQueuedStateCommit();
  void commitQueuedState();
  bool ensureRenderTargetReady();
  void rest();
  void keepSpare();
  void drawSpare();
  void park();
  void resizeRenderTarget();

  RenderContext* m_renderContext = nullptr;
  RenderTarget m_renderTarget;
  AnimationManager* m_animationManager = nullptr;
  Node* m_sceneRoot = nullptr;
  // Last setGlassDensity value; none before the first.
  std::optional<float> m_glassDensity;
  GlassBackdrop m_glassBackdrop = GlassBackdrop::Compositor;
  std::uint32_t m_glassLiftAnimation = 0;
  std::optional<WallpaperMaskDrawParams> m_wallpaperMask;
  std::string m_debugName;
  std::string_view m_ownerFile;
  std::string m_accessibleTitle;
  std::shared_ptr<InvalidationToken> m_invalidationToken = std::make_shared<InvalidationToken>();
  ConfigureCallback m_configureCallback;
  PrepareFrameCallback m_prepareFrameCallback;
  UpdateCallback m_updateCallback;
  FrameTickCallback m_frameTickCallback;
  FrameTicks m_frameTicks = FrameTicks::EveryRedraw;
  ScaleChangedCallback m_scaleChangedCallback;
  PresenceChangedCallback m_presenceChangedCallback;
  SurfacePresence m_presence = SurfacePresence::Shown;
  Signal<> m_ending;
  std::function<void()> m_nextPresentCallback;
  std::function<bool()> m_beforePresentCallback;
  std::function<void()> m_presentedCallback;
  bool m_presentedOnce = false;
  // Waiting: no frame yet; Holding: the first frame waits for pending content until m_firstFrameDeadline;
  // Done: a frame presented, or the hold is off.
  enum class FirstFrameHold : std::uint8_t { Waiting, Holding, Done };
  FirstFrameHold m_firstFrameHold = FirstFrameHold::Waiting;
  std::chrono::steady_clock::time_point m_firstFrameDeadline;
  Timer m_firstFrameTimer;
  static constexpr std::chrono::milliseconds kFirstRetryDelay{100};
  std::chrono::milliseconds m_retryDelay = kFirstRetryDelay; // doubles with each failed frame on end
  Timer m_retryTimer;
  // The graphics buffers kept for the next frame, next to the one on screen.
  enum class Buffers : std::uint8_t {
    Live,   // all that recent frames used
    Spare,  // drew nothing for 10 s, has focus: one that holds the frame on screen, so a key draws only its change
    Waking, // drew again after Spare; the buffer of the frame after this one holds nothing yet
    Parked, // drew nothing for 10 s, no focus: none; the next frame repaints everything
  };
  Buffers m_buffers = Buffers::Live;
  Timer m_restTimer;
  std::function<void()> m_parkedCallback;
  bool m_suspended = false;
  bool m_focused = false;
  // A parked surface that moves in with its workspace: a full repaint of new buffers would cost the slide its frames.
  bool m_awaitsLanding = false;
  Timer m_landedHiddenTimer;
  std::optional<std::chrono::steady_clock::time_point> m_lastFrameAt;
  std::optional<std::chrono::steady_clock::time_point> m_lastPresentAt;
  // The last frame that reached the compositor, with new pixels or with protocol state alone: both are paced.
  std::optional<std::chrono::steady_clock::time_point> m_lastCommitAt;
  bool m_updateRequested = false;
  bool m_layoutRequested = false;
  bool m_placementRequested = false;
  bool m_redrawRequested = false;
  std::uint64_t m_accessibleGeneration = 0; // Node::accessibleGeneration() at the last AT-SPI mark
  bool m_renderHeld = false;
  bool m_running = false;
  float m_resolutionScale = 1.0F;
  bool m_configured = false;
  // A configure was acked since the last commit. The ack (a popup's new position, a toplevel's state) applies only on
  // a commit, so the next render commits even when it draws nothing new.
  bool m_configureUncommitted = false;
  bool m_inFrameHandler = false;
  bool m_inPrepareFrame = false;
  bool m_frameWorkQueued = false;
  bool m_frameTickPending = false;
  bool m_frameCallbackShouldTick = false;
  bool m_nextFrameCallbackShouldTick = false;
  bool m_renderQueued = false;
  bool m_eventsBeforeFirstRender = false;
  bool m_stateCommitQueued = false;
  float m_pendingFrameDeltaMs = 0.0F;
  std::optional<std::chrono::steady_clock::time_point> m_pendingFrameTime;
  std::uint32_t m_width = 0;
  std::uint32_t m_height = 0;
  std::int32_t m_bufferScale = 1;
  // Surface-local render scale (/120 numerators). effectiveBufferScale() prefers
  // the compositor override, then the output seed, then integer buffer scale.
  std::uint32_t m_configuredScaleNumerator = 0;
  std::uint32_t m_preferredScaleNumerator = 0;
};
