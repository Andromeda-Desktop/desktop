#pragma once

#include "core/animation.h"
#include "lock/presentation_deadline.h"
#include "model/lock_port.h"
#include "scene/dsk_glass.h"
#include "scene/node.h"
#include "scene/glass_mask.h"
#include "scene/surface_blur.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <wayland-server-core.h>

struct wlr_output;
struct wlr_scene_tree;
struct wlr_session_lock_surface_v1;
struct wlr_session_lock_v1;
struct wlr_surface;

namespace andromeda {

  class Output;
  struct PolicyContext;

  class LockSurface : public SceneNode, public Animatable {
  public:
    LockSurface(const PolicyContext& context, wlr_session_lock_surface_v1* lockSurface, wlr_scene_tree* parent);
    ~LockSurface();

    LockSurface(const LockSurface&) = delete;
    LockSurface& operator=(const LockSurface&) = delete;

    [[nodiscard]] wlr_session_lock_surface_v1* lockSurface() const { return m_lockSurface; }
    [[nodiscard]] wlr_surface* surface() const;
    [[nodiscard]] wlr_output* output() const;
    [[nodiscard]] bool mapped() const { return m_mapped; }
    // Why the client's frame callbacks are unanswered staleNs after its last commit; nullopt while none waits so long.
    [[nodiscard]] std::optional<std::string> staleFrameCallback(int64_t nowNs, int64_t staleNs) const;
    void setHiddenForTest(bool hidden);
    void focus();
    void configure();
    // The session is unlocked: the last frame of a surface that asked for it (dsk_surface_v1.fade_out_on_unlock) fades
    // over the desktop, which is there already and takes the input.
    void fadeOut() const;

    // The clock's glass follows what lies behind it (GlassMask).
    int pollBackdrop();
    [[nodiscard]] AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override { return m_glassMask.tick(nowMsec); }
    [[nodiscard]] bool hasActiveAnimations() const override { return m_glassMask.animating(); }
    [[nodiscard]] bool animatesOn(const Output* output) const override;

  private:
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onOutputCommit(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);

    void handleMap();
    void handleUnmap();
    void handleDestroy();
    void handleOutputCommit();
    // Blurs the cached wallpaper behind the client's ext-background-effect-v1 region; no window content shows.
    void updateBlur();
    // Glass the client declares as a dsk shape: between its picture, a subsurface below it, and its own content.
    void updateShapeGlass();

    const PolicyContext& m_context;
    wlr_session_lock_surface_v1* m_lockSurface = nullptr;
    wlr_scene_tree* m_sceneTree = nullptr;
    bool m_mapped = false;
    int m_configuredWidth = -1;
    int m_configuredHeight = -1;
    int64_t m_lastCommitNs = 0;
    // The "lock frame" debug line: when it was last written and the commits since.
    int64_t m_lastFrameLogNs = 0;
    uint32_t m_unloggedFrames = 0;
    uint32_t m_frames = 0;

    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_destroy{};
    wl_listener m_outputCommit{};
    wl_listener m_commit{};
    SurfaceBlur m_blur;
    GlassMask m_glassMask;
    std::vector<SurfaceBlur> m_shapeGlass;
    RoleInks m_shapeInks;
  };

  class SessionLock final : public LockPort {
  public:
    SessionLock(const PolicyContext& context, wlr_session_lock_v1* lock);
    ~SessionLock();

    SessionLock(const SessionLock&) = delete;
    SessionLock& operator=(const SessionLock&) = delete;

    [[nodiscard]] wlr_session_lock_v1* lock() const { return m_lock; }
    [[nodiscard]] bool unlocked() const { return m_phase == Phase::Unlocked; }
    [[nodiscard]] bool presenting() const;
    [[nodiscard]] bool locked() const;
    [[nodiscard]] const std::vector<std::unique_ptr<LockSurface>>& surfaces() const { return m_surfaces; }

    void start();
    void removeSurface(LockSurface* surface);
    void handleOutputCommit(Output& output, uint32_t commitSeq) override;
    void handleOutputPresent(Output& output, uint32_t commitSeq, bool presented) override;
    void handleOutputStateChanged(Output& output) override;
    [[nodiscard]] int pollBackdrops(const Output& output) override;
    void outputsChanged();
    void forgetOutput(wlr_output* output);

  private:
    friend class LockSurface;

    // Unlocked is entered only when the server takes the client's unlock; one it refuses (a restart lock, a
    // suspend) leaves the phase as it was, so the object keeps reporting the session as locked.
    enum class Phase : uint8_t {
      WaitingForSurfaces,
      Presenting,
      Locked,
      Unlocked,
    };

    struct OutputPresentation {
      wlr_output* output = nullptr;
      uint32_t commitSeq = 0;
      bool hasCommit = false;
      bool presented = false;
    };

    static void onNewSurface(wl_listener* listener, void* data);
    static void onUnlock(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static int onDeadline(void* data);

    void handleNewSurface(void* data);
    void handleUnlock();
    void handleDestroy();
    void surfaceMapped(LockSurface* surface);
    void beginPresenting(bool deadlineExpired);
    void syncOutputPresentations();
    void maybeSendLocked();
    void sendLocked(bool deadlineExpired);
    void focusMappedSurface();
    [[nodiscard]] bool outputActive(const Output& output) const;
    [[nodiscard]] bool surfacesReady() const;
    [[nodiscard]] OutputPresentation* presentationFor(wlr_output* output);

    const PolicyContext& m_context;
    wlr_session_lock_v1* m_lock = nullptr;
    wlr_scene_tree* m_sceneTree = nullptr;
    wl_event_source* m_deadline = nullptr; // the surface deadline, then the present deadline
    PresentationDeadline m_presentationDeadline;
    Phase m_phase = Phase::WaitingForSurfaces;

    wl_listener m_newSurface{};
    wl_listener m_unlock{};
    wl_listener m_destroy{};

    std::vector<std::unique_ptr<LockSurface>> m_surfaces;
    std::vector<OutputPresentation> m_outputPresentations;
  };

} // namespace andromeda
