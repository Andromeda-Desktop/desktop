#pragma once

#include "protocols/glass_material.h"
#include "protocols/glass_role.h"

#include <string>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

struct wl_surface;
struct dsk_surface_manager_v1;
struct dsk_surface_v1;
struct dsk_tracker_v1;
struct dsk_shape_v1;
struct dsk_shape_v1_listener;
struct wl_region;
struct wl_compositor;
struct GlassShape;
struct InputRect;
struct wl_shm;
struct dsk_surface_v1_listener;
struct dsk_tracker_v1_listener;

// Client side of dsk_surface_v1 (protocol/dsk-surface-v1.xml): the compositor draws the surface's elevation shadow and
// runs its animations and gestures. Requests apply on the surface's next wl_surface.commit. Exists only on our
// compositor: create it when WaylandConnection::dskSurfaceManager() is not null.
class DskSurfaceClient {
public:
  // Values match the protocol enums.
  enum class Property : uint32_t {
    Translate, Scale, Opacity, Clip, Radius, Elevation, Liquid, Stroke, Tint, Join, Fill, FillDense, Blur, Solo, Rotation, Corners, Glass,
    SoftRim, Role, Group
  };
  static constexpr std::size_t kPropertyCount = static_cast<std::size_t>(Property::Group) + 1;
  enum class Curve : uint32_t { None, SpringStandard, SpringSnappy, SpringBouncy, EaseFast, EaseNormal, EaseSlow, SpringOpen, SpringClose, SpringIslandExpand, SpringIslandCollapse, SpringPage, SpringPress, SpringRelease, SpringEffects, SpringEffectsFast, SpringAdapt };
  // A compositor that binds protocol version < 3 knows only the first seven curves, < 30 not SpringAdapt: use the
  // closest one.
  [[nodiscard]] static Curve compatCurve(Curve curve, uint32_t version);
  // Values 1 and 2 are the protocol levels e1 and e2; they draw tokens elevation.e2 (float) and e3 (over).
  enum class Elevation : uint32_t { None, E2, E3 };
  enum class EndReason : uint32_t { Finished, Retargeted, Cancelled };
  using Value = std::array<double, 4>;
  using DoneCallback = std::function<void(EndReason)>;
  // CLOCK_MONOTONIC ms of the animation's first presented frame; the curve and start value give every later value.
  using StartedCallback = std::function<void(uint32_t timeMs)>;

  DskSurfaceClient(dsk_surface_manager_v1* manager, wl_surface* surface);
  ~DskSurfaceClient();

  DskSurfaceClient(const DskSurfaceClient&) = delete;
  DskSurfaceClient& operator=(const DskSurfaceClient&) = delete;

  void watchFrame(bool contentCard, std::function<void(int)> changed);
  // Protocol version 31: marks the toplevel as needing attention at once, with no focus, raise or workspace change.
  // False on an older compositor.
  bool requestAttention();
  // Only on a mapped root of an installed Player with compositor support.
  [[nodiscard]] bool registerDocumentReceiver(std::function<void(std::string)> reply);
  enum class DocumentOffer : uint32_t { Rejected = 0, GuardedFresh = 2 };
  [[nodiscard]] bool supportsDocumentOpen() const noexcept;
  [[nodiscard]] bool offerDocumentOpen(
      const std::string& token, const std::string& registration, std::function<void(DocumentOffer)> reply
  );
  [[nodiscard]] bool observeDocumentOpen(
      const std::string& token, std::function<void(bool)> armed, std::function<void(bool)> reply
  );


  void setElevation(Elevation level);
  // Protocol version 14: captures show the surface and its subsurfaces as black. False on an older compositor.
  bool setSecure(bool secure);
  // Protocol version 36: captures show what lies under the surface. Session shell only. False on an older compositor.
  bool setCaptureExcluded(bool excluded);
  // Protocol version 21: the compositor measures the backdrop under a surface with no glass (setOnLuminance). Layer-shell
  // surfaces only (another role is a protocol error). False on an older compositor.
  bool setBackdropProbe(bool enabled);
  // v25: scope probe-only measurement to a local rectangle without changing pixels or input.
  bool setBackdropProbeRect(const InputRect& rect);
  void set(Property property, const Value& value);
  // Runs from the property's current value; `onDone` fires once when it settles, is retargeted or is cancelled.
  void animate(Property property, Curve curve, const Value& to, DoneCallback onDone = {}, StartedCallback onStarted = {});
  // Protocol version 4: the shadow level (0 none, 1 e1, 2 e2, fractions between) is a property that set and animate move.
  [[nodiscard]] bool hasElevationProperty() const;
  // Protocol version 5: liquid glass strength (0..1) on the backdrop blur.
  [[nodiscard]] bool hasLiquidProperty() const;
  // The blur property (v15): the blur size apart from the liquid refraction.
  [[nodiscard]] bool hasBlurProperty() const;
  // Version 18: dsk_shape_v1 solo and a shape opacity that the compositor draws.
  [[nodiscard]] bool hasSoloProperty() const;
  // Version 22: a dsk_shape_v1 turns about its clip centre.
  [[nodiscard]] bool hasRotationProperty() const;
  // Version 23: a dsk_shape_v1 takes per-corner radii and concave flares (corners), and join c (flares across).
  [[nodiscard]] bool hasCornersProperty() const;
  // v32: the compositor draws the glass of a role (roleValue) and tells the client its ink (setOnInk).
  [[nodiscard]] bool hasGlassRoles() const;
  // Property::Role of glass that is `role`, or `progress` of the way from it to `to`.
  [[nodiscard]] static Value roleValue(glass::Role role) { return roleValue(role, role, 0.0); }
  [[nodiscard]] static Value roleValue(glass::Role role, glass::Role to, double progress) {
    return {static_cast<double>(role) + 1.0, static_cast<double>(to) + 1.0, progress, 0.0};
  }
  [[nodiscard]] bool hasPopupGlassMotion() const;
  // v24: Property::Glass turns the surface glass on in its clip with no blur region.
  [[nodiscard]] bool hasGlassProperty() const;
  // Protocol version 7: the compositor draws a 1 px hairline (rgba) inside the clip shape while a clip is set.
  [[nodiscard]] bool hasStrokeProperty() const;
  // Protocol version 9: liquid [2] = lens, and the tint property (the compositor adapts its density).
  [[nodiscard]] bool hasTintProperty() const;
  // Protocol version 10: glass shapes (DskShapeClient), and the join, fill and fill_dense properties.
  [[nodiscard]] bool hasShapes() const;
  // hasTintProperty for surfaces of `manager`, before a DskSurfaceClient exists.
  [[nodiscard]] static bool managerHasTint(dsk_surface_manager_v1* manager);
  // hasGlassRoles for surfaces of `manager`.
  [[nodiscard]] static bool managerHasGlassRoles(dsk_surface_manager_v1* manager);
  // The curve the compositor runs for `curve` on this connection's protocol version.
  [[nodiscard]] Curve effectiveCurve(Curve curve) const;
  // Sets Clip to `rect` (x, y, width, height) of `source`, another layer surface of this client, mapped by the
  // compositor into this surface's coordinates. False when the compositor lacks it (protocol version 1).
  bool setClipFrom(wl_surface* source, const Value& rect);
  // Protocol version 38: while a clip is set the compositor scales the buffers to cover it, from `rect` (where the
  // content rests, surface-local), the `edge` side of both kept together. None turns it off. False on an older compositor.
  enum class CoverEdge : uint32_t { None, Top, Right, Bottom, Left };
  bool setContentCover(CoverEdge edge, const Value& rect = {});
  // Protocol version 8: the surface-local area outside of which every pixel is transparent, shadows included; null
  // = the whole surface. Applies on the next commit. False when the compositor lacks it.
  bool setVisibleRegion(wl_region* region);
  // Protocol version 17: the surface-local area outside of which every pixel is transparent, without clipping drawing
  // or input; glass above the clear part may reuse a cached backdrop. Null = the whole surface. Applies on the next
  // commit. False when the compositor lacks it.
  bool setContentRegion(wl_region* region);
  // The same from rects; an empty list declares the whole surface clear.
  bool setContentRegion(wl_compositor* compositor, const std::vector<InputRect>& rects);
  // Protocol version 11: an app launch starts from the icon at this surface-local rect. Send it just before the
  // launch's activation token. False when the compositor lacks it.
  // dsk_surface_v1.window_icon (v19): the window's icon box on this surface; an empty box forgets it.
  bool windowIcon(const std::string& identifier, int x, int y, int width, int height);
  bool launchFrom(int x, int y, int width, int height);
  // Protocol version 13: the compositor draws glass in this shape over the surface; before version 35 without an edge.
  // An empty shape removes it. Applies on the next commit. False when the compositor lacks it or the buffer cannot be
  // made.
  bool setGlassMask(wl_shm* shm, const GlassShape& shape);
  // Version 35: the glass of a mask is the clock role's, readable with nothing under it.
  [[nodiscard]] bool shapesGlass() const noexcept;
  // Version 35: what stands in front of the mask, `alpha` of width x height stretched over its rect; empty = nothing.
  // It casts a soft shadow on the glass (glassFront); `scale`: pixels per surface px. Kept until replaced or the mask is
  // removed. Applies on the next commit, like the mask.
  bool setGlassMaskFront(wl_shm* shm, std::span<const std::uint8_t> alpha, int width, int height, float scale);
  // Version 37: how much of the mask's glass shows, 0 to 1. Kept until replaced. Applies on the next commit.
  bool setGlassMaskOpacity(float opacity);
  // Version 39: the mask's glass from 0, clear, to 1, frosted. Kept until replaced. Applies on the next commit.
  bool setGlassMaskFrost(float frost);
  // Version 41, for a lock surface: its last frame fades over the desktop when the session unlocks. False when the
  // compositor lacks it.
  bool fadeOutOnUnlock();
  // dsk_surface_v1.glass_mask_ink (v35): the ink of text beside the mask, white until the first call.
  void setOnGlassMaskInk(std::function<void(glass::Ink ink, bool animate)> callback) {
    m_onGlassMaskInk = std::move(callback);
  }
  // The clip the last setClipFrom computed, in this surface's coordinates; empty until the compositor reports it.
  [[nodiscard]] const std::optional<Value>& mappedClip() const noexcept { return m_mappedClip; }
  // Runs when the compositor reports the clip of the last setClipFrom.
  void setOnClipMapped(std::function<void(const Value&)> callback) { m_onClipMapped = std::move(callback); }
  // True while the last clip sent (set, animate target, setClipFrom or a tracker binding) is not empty.
  [[nodiscard]] bool hasClip() const noexcept { return m_hasClip; }
  // Runs when hasClip() changes.
  void setOnHasClip(std::function<void()> callback) { m_onHasClip = std::move(callback); }
  // dsk_surface_v1.density (v16): how much the compositor thickens this surface's tint, 0 to 1.
  void setOnDensity(std::function<void(float density)> callback) { m_onDensity = std::move(callback); }
  // dsk_surface_v1.presence (v20) of a toplevel's root surface: the protocol value, which matches SurfacePresence.
  void setOnPresence(std::function<void(uint32_t presence)> callback) { m_onPresence = std::move(callback); }
  // dsk_surface_v1.moving (v34): the toplevel moves with its workspace.
  void setOnMoving(std::function<void(bool moving)> callback) { m_onMoving = std::move(callback); }
  // dsk_surface_v1.backdrop_luminance (v21): the backdrop's mean luminance, 0 to 1, while the probe is on.
  void setOnLuminance(std::function<void(float luminance)> callback) { m_onLuminance = std::move(callback); }
  // dsk_surface_v1.backdrop_range (v42): its darkest and brightest part, each time before the mean that goes with it.
  void setOnBackdropRange(std::function<void(float darkest, float brightest)> callback) {
    m_onBackdropRange = std::move(callback);
  }
  // dsk_surface_v1.ink (v32) of the surface's own role glass; `animate` false on the first one: show it at once. An ink
  // told before the callback was set runs it now.
  void setOnInk(std::function<void(glass::Ink ink, bool animate)> callback);
  // Protocol version 33, before the first commit: the glass this surface is about to show, so that its ink can arrive
  // while the content is prepared. `rect` is surface-local. `goesOnFrom`: the surface whose glass it goes on showing.
  void announceGlass(glass::Role role, const InputRect& rect, const DskSurfaceClient* goesOnFrom);

  [[nodiscard]] dsk_surface_v1* resource() const noexcept { return m_surface; }
  [[nodiscard]] wl_surface* surface() const noexcept { return m_wlSurface; }

private:
  class MaskMemory;
  static const dsk_surface_v1_listener kListener;
  static void handleDocumentReceiver(void*, dsk_surface_v1*, const char*);
  static void handleDocumentOffer(void*, dsk_surface_v1*, uint32_t);
  static void handleDocumentObserver(void*, dsk_surface_v1*, uint32_t);
  static void handleDocumentPlacement(void*, dsk_surface_v1*, uint32_t);
  std::function<void(std::string)> m_documentRegistration;
  std::function<void(DocumentOffer)> m_documentOffer;
  std::function<void(bool)> m_documentArmed;
  std::function<void(bool)> m_documentPlacement;


  static void handleFrameRadius(void* data, dsk_surface_v1*, uint32_t radius);
  static void handleStarted(void* data, dsk_surface_v1* surface, uint32_t serial, uint32_t time);
  static void handleDone(void* data, dsk_surface_v1* surface, uint32_t serial, uint32_t reason);
  static void handleClipMapped(void* data, dsk_surface_v1* surface, int32_t x, int32_t y, int32_t width, int32_t height);
  static void handleBackdrop(void* data, dsk_surface_v1* surface, uint32_t tone);
  static void handleDensity(void* data, dsk_surface_v1* surface, int32_t density);
  static void handlePresence(void* data, dsk_surface_v1* surface, uint32_t presence);
  static void handleMoving(void* data, dsk_surface_v1* surface, uint32_t moving);
  static void handleBackdropLuminance(void* data, dsk_surface_v1* surface, int32_t luminance);
  static void handleBackdropRange(void* data, dsk_surface_v1* surface, int32_t darkest, int32_t brightest);
  static void handleShapeLuminance(
      void* data, dsk_surface_v1* surface, dsk_shape_v1* shape, int32_t mean, int32_t darkest, int32_t brightest
  );
  static void handleInk(void* data, dsk_surface_v1* surface, dsk_shape_v1* shape, uint32_t ink, uint32_t animate);
  static void handleGlassMaskInk(void* data, dsk_surface_v1* surface, uint32_t ink, uint32_t animate);
  friend class DskTrackerClient;
  void noteClip(bool set);

  dsk_surface_v1* m_surface = nullptr;
  wl_surface* m_wlSurface = nullptr;
  std::shared_ptr<MaskMemory> m_maskMemory;
  uint32_t m_nextSerial = 1;
  std::optional<Value> m_mappedClip;
  std::function<void(const Value&)> m_onClipMapped;
  bool m_hasClip = false;
  std::function<void()> m_onHasClip;
  float m_density = 0.0F;
  std::optional<std::array<int, 4>> m_backdropProbeRect;
  bool m_backdropProbe = false; // last set_backdrop_probe sent
  std::function<void(int)> m_frameChanged;
  std::function<void(float)> m_onDensity;
  std::function<void(uint32_t)> m_onPresence;
  std::function<void(bool)> m_onMoving;
  std::function<void(float)> m_onLuminance;
  std::function<void(float, float)> m_onBackdropRange;
  std::function<void(glass::Ink, bool)> m_onInk;
  std::optional<glass::Ink> m_ink;
  std::function<void(glass::Ink, bool)> m_onGlassMaskInk;
  std::unordered_map<uint32_t, DoneCallback> m_pending;
  std::unordered_map<uint32_t, StartedCallback> m_started;
};

// One glass shape of a surface (dsk_shape_v1, protocol version 10): its own clip, corners, tint, liquid, elevation,
// stroke and fill, with the surface's property enum and curves. Requests apply on the parent surface's next commit.
// Create it only when DskSurfaceClient::hasShapes().
class DskShapeClient {
public:
  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;
  using Value = DskSurfaceClient::Value;

  explicit DskShapeClient(const DskSurfaceClient& surface);
  ~DskShapeClient();

  DskShapeClient(const DskShapeClient&) = delete;
  DskShapeClient& operator=(const DskShapeClient&) = delete;

  void set(Property property, const Value& value);
  // dsk_surface_v1.ink (v32) of this shape's role glass; `animate` false on the first one: show it at once.
  void setOnInk(std::function<void(glass::Ink ink, bool animate)> callback) { m_onInk = std::move(callback); }
  void animate(
      Property property, Curve curve, const Value& to, DskSurfaceClient::DoneCallback onDone = {},
      DskSurfaceClient::StartedCallback onStarted = {}
  );
  // Values match dsk_shape_v1.wave.
  enum class Wave : uint32_t { Sine, Noise };
  // The compositor repeats the property between its current value and `high` every frame, with no client wake-up,
  // until a set or animate replaces it. False when it cannot (an older compositor, or motion off or reduced): the
  // caller shows a still state.
  [[nodiscard]] bool loop(Property property, Wave wave, uint32_t periodMs, uint32_t seed, const Value& high);

private:
  friend class DskSurfaceClient;
  static const dsk_shape_v1_listener kListener;
  static void handleStarted(void* data, dsk_shape_v1* shape, uint32_t serial, uint32_t time);
  static void handleDone(void* data, dsk_shape_v1* shape, uint32_t serial, uint32_t reason);

  dsk_shape_v1* m_shape = nullptr;
  wl_surface* m_wlSurface = nullptr;
  uint32_t m_nextSerial = 1;
  std::function<void(glass::Ink, bool)> m_onInk;
  std::unordered_map<uint32_t, DskSurfaceClient::DoneCallback> m_pending;
  std::unordered_map<uint32_t, DskSurfaceClient::StartedCallback> m_started;
};

// A compositor-owned gesture on a surface: the compositor tracks the input, runs inertia to a snap, and writes the
// position into bound properties without waking the client per frame.
class DskTrackerClient {
public:
  enum class Axis : uint32_t { Vertical, Horizontal, Pinch };
  struct Callbacks {
    std::function<void()> interacting;
    std::function<void(double target)> inertia;
    std::function<void(double position)> idle;
    // Only after watch(true): per-frame position, for client pixels that must follow the finger.
    std::function<void(double position)> position;
  };

  DskTrackerClient(dsk_surface_manager_v1* manager, wl_surface* surface, Callbacks callbacks);
  ~DskTrackerClient();

  DskTrackerClient(const DskTrackerClient&) = delete;
  DskTrackerClient& operator=(const DskTrackerClient&) = delete;

  // fingers: touchpad finger count; 0 is a pointer or touch drag. region: nullptr for the whole surface.
  void setSource(Axis axis, uint32_t fingers, wl_region* region);
  void setRange(double minimum, double maximum);
  void addSnap(double position);
  // Maps position p0..p1 to v0..v1 on one component (0..3) of a property of `target`.
  void bind(DskSurfaceClient& target, DskSurfaceClient::Property property, uint32_t component, double p0,
            double p1, double v0, double v1);
  void moveTo(double position, DskSurfaceClient::Curve curve);
  void watch(bool enabled);

private:
  static const dsk_tracker_v1_listener kListener;
  static void handleInteracting(void* data, dsk_tracker_v1* tracker, uint32_t time);
  static void handleInertia(void* data, dsk_tracker_v1* tracker, uint32_t time, int32_t target);
  static void handleIdle(void* data, dsk_tracker_v1* tracker, int32_t position);
  static void handlePosition(void* data, dsk_tracker_v1* tracker, uint32_t time, int32_t position);

  dsk_tracker_v1* m_tracker = nullptr;
  wl_surface* m_wlSurface = nullptr;
  Callbacks m_callbacks;
};
