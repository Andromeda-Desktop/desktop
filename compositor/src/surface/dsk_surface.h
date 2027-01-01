#pragma once

#include "protocols/glass_role.h"
#include "surface/surface_motion.h"
#include "surface/tracker_motion.h"
#include "surface/presence.h"
#include "surface/first_map_launch_receipt.h"

#include <string>
#include <string_view>
#include <pixman.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/addon.h>
#include <wlr/util/box.h>
}

struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_surface;
struct dsk_surface_manager_v1_interface;
struct dsk_surface_v1_interface;
struct dsk_tracker_v1_interface;
struct dsk_shape_v1_interface;

namespace andromeda {

  // Serves dsk_surface_manager_v1 (protocol/dsk-surface-v1.xml): shape, elevation and compositor-run animations of
  // our own clients' surfaces. Requests are double-buffered and apply on the surface's next commit.
  class DskSurfaceManager {
  public:
    struct ShapeMotion : SurfaceMotion {
      uint64_t identity = 0;
    };

    // dsk_surface_v1.set_glass_mask_shape (v35), surface-local lengths; spread 0 = the mask is plain coverage.
    struct GlassMaskShape {
      float spread = 0.0F;
      float thickness = 0.0F;
    };

    // dsk_surface_v1.announce_glass (v33): `box` is surface-local.
    struct AnnouncedGlass {
      glass::Role role = glass::Role::Panel;
      wlr_box box{};
      std::optional<float> over{}; // State::openedOver of the surface it goes on from; empty: it looks for itself
    };

    struct State {
      SurfaceMotion motion;
      std::optional<float> openedOver; // RoleInks::openedOver, from the surface's owner
      std::optional<AnnouncedGlass> announced; // until its owner takes it
      std::optional<bool> cardFrame;
      int frameRadius = -1;
      float density = -1.0F; // last dsk_surface_v1.density sent, -1 = none yet
      std::optional<wlr_box> probeRect; // v25: surface-local, measurement only
      bool probe = false; // dsk_surface_v1.set_backdrop_probe (v21)
      std::optional<Presence> presence; // last dsk_surface_v1.presence sent (v20)
      bool moving = false;              // last dsk_surface_v1.moving sent (v34)
      int version = 0; // dsk_surface_v1 version the client bound
      // dsk_surface_v1.set_visible_region (v8), surface-local; nullopt = the whole surface.
      std::optional<std::vector<pixman_box32_t>> visibleRegion;
      // dsk_surface_v1.set_content_region (v17), surface-local; nullopt = the whole surface.
      std::optional<std::vector<pixman_box32_t>> contentRegion;
      // dsk_shape_v1 (v10) glass shapes in creation order; each owns its properties and animations.
      std::vector<ShapeMotion*> shapes;
      // dsk_surface_v1.set_glass_mask (v13): the locked mask buffer and its surface-local box; null = none.
      // glassMaskSerial changes with every committed mask, so a consumer rebuilds its mask node only then.
      wlr_buffer* glassMask = nullptr;
      wlr_box glassMaskBox{};
      GlassMaskShape glassMaskShape{};
      uint32_t glassMaskSerial = 0;
      // dsk_surface_v1.set_glass_mask_front (v35): the locked buffer over glassMaskBox; null = nothing in front.
      // glassMaskFrontSerial changes with every committed front.
      wlr_buffer* glassMaskFront = nullptr;
      uint32_t glassMaskFrontSerial = 0;
      // dsk_surface_v1.set_glass_mask_opacity (v37), 0 to 1.
      float glassMaskOpacity = 1.0F;
      // dsk_surface_v1.set_glass_mask_frost (v39), 0 clear to 1 frosted.
      float glassMaskFrost = 0.0F;
      ContentCover contentCover{}; // dsk_surface_v1.set_content_cover (v38)
      bool secure = false; // dsk_surface_v1.set_secure (v14)
      bool captureExcluded = false; // dsk_surface_v1.set_capture_excluded (v36)
      bool fadesOnUnlock = false; // dsk_surface_v1.fade_out_on_unlock (v41)
    };

    explicit DskSurfaceManager(wl_display* display);
    ~DskSurfaceManager();

    DskSurfaceManager(const DskSurfaceManager&) = delete;
    DskSurfaceManager& operator=(const DskSurfaceManager&) = delete;

    // dsk_surface_manager_v1.interface_scale (v40): the shell's ui_scale, which stays when the shell goes away.
    void setInterfaceScale(double scale);

    // Layout position of a layer surface (mapped or about to map), nullopt otherwise; set_clip_from does nothing until the server sets it.
    void setOriginLookup(std::function<std::optional<std::pair<int, int>>(wlr_surface*)> lookup) {
      m_originLookup = std::move(lookup);
    }

    // dsk_surface_v1.launch_from (v11): `box` is surface-local.
    void setLaunchFromHandler(std::function<void(wl_client*, wlr_surface*, const wlr_box&)> handler) {
      m_launchFromHandler = std::move(handler);
    }

    // dsk_surface_v1.window_icon (v19): `box` is surface-local; an empty box forgets the icon.
    void setWindowIconHandler(std::function<void(wlr_surface*, std::string_view, const wlr_box&)> handler) {
      m_windowIconHandler = std::move(handler);
    }

    // Called when a surface's committed secure flag changes, and with false when its dsk_surface_v1 goes while the
    // surface lives.
    void setSecureHandler(std::function<void(wlr_surface*, bool)> handler) { m_secureHandler = std::move(handler); }
    // Who may ask to be left out of captures; without a policy nobody may.
    void setCaptureExclusionPolicy(std::function<bool(const wl_client*)> policy) {
      m_captureExclusionPolicy = std::move(policy);
    }
    // Called like the secure handler, for set_capture_excluded.
    void setCaptureExclusionHandler(std::function<void(wlr_surface*)> handler) {
      m_captureExclusionHandler = std::move(handler);
    }
    // dsk_surface_v1.request_attention (v31): `surface` is the one the client extended.
    void setAttentionHandler(std::function<void(wlr_surface*)> handler) { m_attentionHandler = std::move(handler); }
    void setDocumentReceiverPolicy(std::function<bool(wlr_surface*)> policy) {
      m_documentReceiverPolicy = std::move(policy);
    }
    [[nodiscard]] wlr_surface* registeredDocumentReceiver(std::string_view registration) const;
    void setDocumentOpenProvider(
        std::function<uint32_t(wl_client&, wlr_surface*, std::string_view, std::string_view)> offer,
        std::function<bool(wlr_surface*, std::string_view, const std::shared_ptr<FirstMapPlacementReply>&)> watch,
        std::function<LatestRequest::Ticket()> sessionTicket
    ) {
      m_documentOffer = std::move(offer);
      m_watchDocument = std::move(watch);
      m_documentSessionGeneration = std::move(sessionTicket);
    }


    // True while any surface is secure or a secure copy lives; a cheap gate for per-frame capture redaction.
    [[nodiscard]] bool anySecure() const { return m_secureCount > 0 || m_fixedCopies > 0; }
    // True when `surface` itself is secure, or its dsk_surface_v1 went while secure and no later commit has applied.
    [[nodiscard]] bool secure(wlr_surface* surface) const;
    // True when `surface` or a surface it is a subsurface or xdg_popup of is secure.
    [[nodiscard]] bool secureTree(wlr_surface* surface) const;
    // Output captures paint `copy`, a scene buffer that shows a secure surface's buffer (a thumbnail, a close
    // snapshot), black until the node is destroyed.
    void markSecureCopy(wlr_scene_buffer* copy);
    // The same for a scene buffer whose content is replaced: `secure` says what it shows now.
    void setSecureCopy(wlr_scene_buffer* copy, bool secure);
    // Output captures paint `copy`, a scene buffer that follows `source`'s buffers, black while secureTree(source);
    // when `source` goes first, the copy keeps the state `source` had.
    void markMirror(wlr_scene_buffer* copy, wlr_surface* source);
    [[nodiscard]] bool secureCopy(const wlr_scene_buffer* buffer) const;

    // Every surface left out of captures (also while its mark outlives its dsk_surface_v1); one may repeat.
    [[nodiscard]] const std::unordered_multiset<wlr_surface*>& captureExcluded() const { return m_captureExcluded; }
    // True when `surface`, the surface it is a subsurface of, or a popup parent of it is left out of captures.
    [[nodiscard]] bool captureExcludedTree(wlr_surface* surface) const;

    // The committed state of `surface`; nullptr when it has no dsk_surface_v1.
    [[nodiscard]] State* state(wlr_surface* surface) const;
    // Advances the surface's animations to `nowMs` and sends their started and done events. Returns true when a
    // value changed.
    // Also advances the trackers of `surface` and writes their bound values.
    bool tick(wlr_surface* surface, double nowMs) const;
    void sendFrameRadius(wlr_surface* surface, int radius) const;
    void sendDensity(wlr_surface* surface, float density) const;
    // dsk_surface_v1.backdrop_luminance (v21), 0 to 1.
    void sendLuminance(wlr_surface* surface, float luminance) const;
    // dsk_surface_v1.backdrop_range (v42), 0 to 1.
    void sendRange(wlr_surface* surface, float darkest, float brightest) const;
    // dsk_surface_v1.ink (v32) of the shape `identity`, or of the surface's own glass as 0.
    void sendInk(wlr_surface* surface, uint64_t identity, glass::Ink ink, bool animate) const;
    // dsk_surface_v1.glass_mask_ink (v35).
    void sendGlassMaskInk(wlr_surface* surface, glass::Ink ink, bool animate) const;
    // dsk_surface_v1.presence (v20) of one surface; sends only a changed value.
    void sendPresence(wlr_surface* surface, Presence presence) const;
    // dsk_surface_v1.moving (v34) of a toplevel's root surface; sends only a changed value.
    void sendMoving(wlr_surface* surface, bool moving) const;
    // sendPresence to root and every mapped subsurface and popup below it (xdg or layer-shell root).
    void sendPresenceTree(wlr_surface* root, Presence presence) const;
    // Presence of the mapped toplevel whose root is `surface`, nullopt otherwise: a dsk_surface_v1 made after the map
    // gets the current value at once.
    void setPresenceLookup(std::function<std::optional<Presence>(wlr_surface*)> lookup) {
      m_presenceLookup = std::move(lookup);
    }
    // True while a tracker drives a property of `surface` (interacting or inertia).
    [[nodiscard]] bool driven(wlr_surface* surface) const;

    // Touchpad swipe routing from Gestures. beginSwipe claims the gesture when a tracker of `surface` takes `fingers`
    // and its source region holds the surface-local point (sx, sy); the other calls feed the claimed tracker.
    // fingers 0 is a pointer or touch drag; the caller claims it only after the drag moved past its threshold.
    bool beginSwipe(wlr_surface* surface, double sx, double sy, uint32_t fingers, uint32_t timeMs);
    // The axis of a drag tracker (fingers 0) at the surface-local point: true horizontal, false vertical, nullopt none.
    [[nodiscard]] std::optional<bool> dragAxisHorizontal(wlr_surface* surface, double sx, double sy) const;
    void updateSwipe(double dx, double dy, uint32_t timeMs);
    void endSwipe(uint32_t timeMs);
    // Pinch trackers: endSwipe() and cancelSwipe() end a pinch too.
    bool beginPinch(wlr_surface* surface, double sx, double sy, uint32_t fingers, uint32_t timeMs);
    void updatePinch(double scale, uint32_t timeMs);
    // Settles a claimed swipe that ends without an input event, for example when the session locks.
    void cancelSwipe();

  private:
    struct Op {
      // ClipFrom: value is a clip in layout coordinates, made surface-local at commit.
      enum class Kind : uint8_t { Set, Animate, ClipFrom, Loop } kind;
      uint32_t serial;
      SurfaceMotion::Property property;
      SurfaceMotion::Curve curve;
      SurfaceMotion::Value value;
      SurfaceMotion::LoopSpec loop; // Loop only
    };

    struct Surface;

    struct Binding {
      Surface* target = nullptr;
      SurfaceMotion::Property property = SurfaceMotion::Property::Translate;
      uint32_t component = 0;
      double p0 = 0.0;
      double p1 = 0.0;
      double v0 = 0.0;
      double v1 = 0.0;
    };

    // Double-buffered on the tracker's wl_surface commit.
    struct TrackerConfig {
      uint32_t axis = 0;
      uint32_t fingers = 0;
      std::vector<pixman_box32_t> region{}; // empty = the whole surface
      double minimum = 0.0;
      double maximum = 0.0;
      std::vector<double> snaps{};
      std::vector<Binding> bindings{};
      bool watch = false;
    };

    struct Tracker {
      DskSurfaceManager* manager = nullptr;
      wl_resource* resource = nullptr;
      wlr_surface* surface = nullptr;
      wl_listener clientCommit{};
      wl_listener surfaceDestroy{};
      TrackerConfig pending{};
      TrackerConfig current{};
      bool pendingChanged = false;
      std::optional<std::pair<double, SurfaceMotion::Curve>> pendingMove{};
      TrackerMotion motion{};
    };

    // A dsk_shape_v1; its ops apply on the parent wl_surface commit. parent is null once the dsk_surface_v1 is gone.
    struct Shape {
      DskSurfaceManager* manager = nullptr;
      wl_resource* resource = nullptr;
      Surface* parent = nullptr;
      std::vector<Op> pending{};
      // Committed ops waiting for their wl_surface state (seq) to apply: a cached commit applies later.
      std::deque<std::pair<uint32_t, std::vector<Op>>> committed{};
      ShapeMotion motion{};
    };

    // The requests of one wl_surface.commit, applied with that commit's state (seq), when its buffer goes on screen.
    struct Committed {
      uint32_t seq = 0;
      std::vector<Op> ops{};
      std::optional<std::optional<std::vector<pixman_box32_t>>> visibleRegion{};
      std::optional<std::optional<std::vector<pixman_box32_t>>> contentRegion{};
      std::optional<wlr_box> probeRect{}; // empty box explicitly clears the previous rect
      std::optional<AnnouncedGlass> announced{};
      bool glassMaskSet = false;
      wlr_buffer* glassMask = nullptr;
      wlr_box glassMaskBox{};
      GlassMaskShape glassMaskShape{};
      bool glassMaskFrontSet = false;
      wlr_buffer* glassMaskFront = nullptr;
      std::optional<float> glassMaskOpacity{};
      std::optional<float> glassMaskFrost{};
      std::optional<ContentCover> contentCover{};
    };

    // Lives with its wl_surface while the protocol object exists.
    struct Surface {
      DskSurfaceManager* manager = nullptr;
      wl_resource* resource = nullptr;
      wlr_surface* surface = nullptr;
      wlr_addon addon{};
      wl_listener clientCommit{};
      std::vector<Op> pending{};
      std::optional<std::optional<std::vector<pixman_box32_t>>> pendingVisibleRegion{};
      std::optional<std::optional<std::vector<pixman_box32_t>>> pendingContentRegion{};
      // A set_glass_mask since the last commit: the locked buffer (null = remove) and its origin.
      bool pendingGlassMaskSet = false;
      wlr_buffer* pendingGlassMask = nullptr;
      wlr_box pendingGlassMaskBox{};
      GlassMaskShape pendingGlassMaskShape{};
      bool pendingGlassMaskFrontSet = false;
      wlr_buffer* pendingGlassMaskFront = nullptr;
      std::optional<float> pendingGlassMaskOpacity{};
      std::optional<float> pendingGlassMaskFrost{};
      std::optional<ContentCover> pendingContentCover{};
      std::optional<bool> pendingSecure{};
      std::optional<bool> pendingCaptureExcluded{};
      std::optional<bool> pendingProbe{};
      std::optional<wlr_box> pendingProbeRect{};
      std::optional<AnnouncedGlass> pendingAnnounced{};
      // The wl_surface state seq whose application clears current.secure; a cached commit (sync subsurface, fifo,
      // syncobj) applies later, and its old buffer stays on screen until then.
      std::optional<uint32_t> secureClearSeq{};
      // The same for current.captureExcluded.
      std::optional<uint32_t> captureClearSeq{};
      wl_listener commit{};
      std::deque<Committed> committed{};
      State current{};
      std::string documentRegistration{};
      std::shared_ptr<FirstMapPlacementReply> documentReply{};
      wl_event_source* documentTimer = nullptr;
      std::chrono::steady_clock::time_point documentTimeout{};
      bool documentWatchSubmitted = false;
      std::vector<Shape*> shapes{}; // every live dsk_shape_v1, in creation order
    };

    static const struct dsk_surface_manager_v1_interface kManagerImplementation;
    static const struct dsk_shape_v1_interface kShapeImplementation;
    static const struct dsk_surface_v1_interface kSurfaceImplementation;
    static const struct dsk_tracker_v1_interface kTrackerImplementation;
    static const wlr_addon_interface kAddonInterface;

    static Surface* fromResource(wl_resource* resource);
    static void applyCommitted(Surface* state, Committed& batch);
    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void handleManagerDestroy(wl_client* client, wl_resource* resource);
    static void handleGetSurface(wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surface);
    static void handleGetTracker(wl_client* client, wl_resource* resource, uint32_t id, wl_resource* surface);
    static void handleSurfaceDestroy(wl_client* client, wl_resource* resource);
    static void handleSetElevation(wl_client* client, wl_resource* resource, uint32_t level);
    static void handleLaunchFrom(wl_client* client, wl_resource* resource, int32_t x, int32_t y, int32_t width, int32_t height);
    static void handleWindowIcon(
        wl_client* client, wl_resource* resource, const char* identifier, int32_t x, int32_t y, int32_t width,
        int32_t height
    );
    static void handleSetVisibleRegion(wl_client* client, wl_resource* resource, wl_resource* region);
    static void handleSetContentRegion(wl_client* client, wl_resource* resource, wl_resource* region);
    static void handleSetGlassMask(
        wl_client* client, wl_resource* resource, wl_resource* buffer, int32_t x, int32_t y, int32_t width,
        int32_t height
    );
    static void handleSetGlassMaskShape(wl_client* client, wl_resource* resource, wl_fixed_t spread, wl_fixed_t thickness);
    static void handleSetGlassMaskFront(wl_client* client, wl_resource* resource, wl_resource* buffer);
    static void handleSetGlassMaskOpacity(wl_client* client, wl_resource* resource, wl_fixed_t opacity);
    static void handleSetGlassMaskFrost(wl_client* client, wl_resource* resource, wl_fixed_t frost);
    static void handleFadeOutOnUnlock(wl_client* client, wl_resource* resource);
    static void handleSetContentCover(
        wl_client* client, wl_resource* resource, uint32_t edge, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width,
        wl_fixed_t height
    );
    static void handleSetSecure(wl_client* client, wl_resource* resource, uint32_t secure);
    static void handleSetCaptureExcluded(wl_client* client, wl_resource* resource, uint32_t excluded);
    static void handleWatchFrame(wl_client*, wl_resource* resource, uint32_t contentCard);
    static void handleRegisterDocumentReceiver(wl_client*, wl_resource* resource);
    static void handleOfferDocumentOpen(wl_client*, wl_resource*, const char*, const char*);
    static void handleObserveDocumentOpen(wl_client*, wl_resource*, const char*);
    static void handleRequestAttention(wl_client*, wl_resource* resource);
    static int pollDocumentPlacement(void*);
    static void handleAnnounceGlass(
        wl_client* client, wl_resource* resource, uint32_t role, int32_t x, int32_t y, int32_t width, int32_t height,
        wl_resource* goesOnFrom
    );

    static void handleSetBackdropProbe(wl_client* client, wl_resource* resource, uint32_t enabled);
    static void handleSetBackdropProbeRect(
        wl_client* client, wl_resource* resource, int32_t x, int32_t y, int32_t width, int32_t height);
    static void
    handleSet(wl_client* client, wl_resource* resource, uint32_t property, int32_t a, int32_t b, int32_t c, int32_t d);
    static void handleAnimate(
        wl_client* client, wl_resource* resource, uint32_t serial, uint32_t property, uint32_t curve, int32_t a,
        int32_t b, int32_t c, int32_t d
    );
    static void handleSetClipFrom(
        wl_client* client, wl_resource* resource, wl_resource* source, int32_t x, int32_t y, int32_t width,
        int32_t height
    );
    static void handleSurfaceResourceDestroyed(wl_resource* resource);
    static void handleGetShape(wl_client* client, wl_resource* resource, uint32_t id);
    static Shape* shapeFromResource(wl_resource* resource);
    static void handleShapeDestroy(wl_client* client, wl_resource* resource);
    static void handleShapeSet(
        wl_client* client, wl_resource* resource, uint32_t property, int32_t a, int32_t b, int32_t c, int32_t d
    );
    static void handleShapeAnimate(
        wl_client* client, wl_resource* resource, uint32_t serial, uint32_t property, uint32_t curve, int32_t a,
        int32_t b, int32_t c, int32_t d
    );
    static void handleShapeLoop(
        wl_client* client, wl_resource* resource, uint32_t serial, uint32_t property, uint32_t wave,
        uint32_t periodMs, uint32_t seed, int32_t a, int32_t b, int32_t c, int32_t d
    );
    static void handleShapeResourceDestroyed(wl_resource* resource);
    // Applies `ops` to `motion` as a commit does.
    static void applyOps(const std::vector<Op>& ops, SurfaceMotion& motion);
    static void sendShapeEvents(Shape& shape, uint32_t timeMs);
    static void handleClientCommit(wl_listener* listener, void* data);
    static void handleCommit(wl_listener* listener, void* data);
    static void setSecure(Surface* state, bool secure);
    static void setCaptureExcluded(Surface* state, bool excluded);
    static void handleAddonDestroy(wlr_addon* addon);
    // timeMs stamps started events: the frame time from tick(), or the commit time.
    static void sendEvents(Surface& state, uint32_t timeMs);
    // `surfaceAlive`: the wl_surface outlives the state, so the secure handler may still see it.
    static void destroySurfaceState(Surface* state, bool surfaceAlive);
    // The tracker sits on `surface` or writes a property of it.
    [[nodiscard]] static bool tracks(const Tracker& tracker, wlr_surface* surface);

    static Tracker* trackerFromResource(wl_resource* resource);
    static void handleTrackerDestroy(wl_client* client, wl_resource* resource);
    static void handleSetSource(wl_client* client, wl_resource* resource, uint32_t axis, uint32_t fingers, wl_resource* region);
    static void handleSetRange(wl_client* client, wl_resource* resource, int32_t minimum, int32_t maximum);
    static void handleAddSnap(wl_client* client, wl_resource* resource, int32_t position);
    static void handleBind(
        wl_client* client, wl_resource* resource, wl_resource* target, uint32_t property, uint32_t component, int32_t p0,
        int32_t p1, int32_t v0, int32_t v1
    );
    static void handleMoveTo(wl_client* client, wl_resource* resource, int32_t position, uint32_t curve);
    static void handleWatch(wl_client* client, wl_resource* resource, uint32_t enabled);
    static void handleTrackerResourceDestroyed(wl_resource* resource);
    static void handleTrackerCommit(wl_listener* listener, void* data);
    static void handleTrackerSurfaceDestroy(wl_listener* listener, void* data);
    // Writes the tracker position into its bound properties and sends its phase events.
    void applyTracker(Tracker& tracker, uint32_t timeMs) const;
    [[nodiscard]] Tracker* findTracker(wlr_surface* surface, double sx, double sy, uint32_t fingers) const;

    std::vector<Tracker*> m_trackers;
    Tracker* m_swipe = nullptr; // the tracker that owns the running swipe, drag or pinch
    double m_pinchScale = 1.0;

    void sendInterfaceScale(wl_resource* manager) const;

    wl_global* m_global = nullptr;
    wl_list m_managers{};                     // every bound dsk_surface_manager_v1, by its resource link
    std::optional<uint32_t> m_interfaceScale; // as sent; empty until the shell names one
    uint64_t m_nextShapeIdentity = 1;
    std::function<std::optional<std::pair<int, int>>(wlr_surface*)> m_originLookup;
    std::function<std::optional<Presence>(wlr_surface*)> m_presenceLookup;
    std::function<void(wl_client*, wlr_surface*, const wlr_box&)> m_launchFromHandler;
    std::function<void(wlr_surface*, std::string_view, const wlr_box&)> m_windowIconHandler;
    std::function<void(wlr_surface*, bool)> m_secureHandler;
    std::function<bool(const wl_client*)> m_captureExclusionPolicy;
    std::function<void(wlr_surface*)> m_captureExclusionHandler;
    std::unordered_multiset<wlr_surface*> m_captureExcluded; // one entry per state or tail that holds the mark
    std::function<void(wlr_surface*)> m_attentionHandler;
    std::function<bool(wlr_surface*)> m_documentReceiverPolicy;
    std::unordered_map<std::string, Surface*> m_documentRegistrations;
    std::function<uint32_t(wl_client&, wlr_surface*, std::string_view, std::string_view)> m_documentOffer;
    std::function<bool(wlr_surface*, std::string_view, const std::shared_ptr<FirstMapPlacementReply>&)> m_watchDocument;
    std::function<LatestRequest::Ticket()> m_documentSessionGeneration;

    size_t m_secureCount = 0;
    struct SecureCopy {
      enum class Kind : uint8_t { Fixed, Mirror };
      DskSurfaceManager* manager;
      wlr_scene_buffer* buffer;
      Kind kind;
      wlr_surface* source; // valid while kind is Mirror
      wl_listener destroy;
      wl_listener sourceDestroy;
    };
    void addCopy(wlr_scene_buffer* copy, wlr_surface* source);
    // A surface whose dsk_surface_v1 went while secure or left out of captures: the marks stay until the state of its
    // next commit applies.
    struct Tail {
      DskSurfaceManager* manager;
      wlr_surface* surface;
      uint32_t seq;
      bool secure;
      bool captureExcluded;
      wl_listener commit;
      wl_listener destroy;
    };
    void addTail(wlr_surface* surface, bool secure, bool captureExcluded);
    void endTail(Tail* tail, bool surfaceAlive);
    void releaseCaptureExclusion(wlr_surface* surface);
    // Marks the scene buffers that follow a surface's buffers as that surface is marked.
    void syncMirrorExclusion() const;
    std::vector<std::unique_ptr<Tail>> m_tails;
    std::unordered_map<const wlr_scene_buffer*, std::unique_ptr<SecureCopy>> m_secureCopies;
    size_t m_fixedCopies = 0;
  };

} // namespace andromeda
