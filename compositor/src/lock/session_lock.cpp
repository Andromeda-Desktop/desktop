#include "lock/session_lock.h"

#include "config/config.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "design_tokens.h"
#include "model/activity_port.h"
#include "model/output_policy_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/server_requests.h"
#include "scene/buffer_copy.h"
#include "scene/scene_layers.h"
#include "seat/focus.h"
#include "seat/keyboards.h"
#include "settings/animation_settings.h"
#include "surface/background_effect.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/close_snapshots.h"
#include "view/windows.h"
#include "wlr.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <utility>

namespace andromeda {

  namespace {
    constexpr Logger kLog("lock");
    // The desktop stays visible while the lock client captures it for its transition (150 ms at most) and draws its
    // first frame, normally within 130 ms together; a slower one starts behind the blank.
    constexpr int kSurfaceDeadlineMs = 350;
    // An output whose commits keep failing never presents; past this the lock stops waiting for it.
    constexpr int kPresentDeadlineMs = 3000;
    // An animating lock client commits at every vblank of every output (344 lines/s on a 144 Hz and a 200 Hz output in
    // incident 2026-12-17), and two outputs taking turns defeat the logger's repeat folding. One line per surface per
    // interval, with the commit count; a redraw after a quiet spell is still logged at once, which the tests rely on.
    constexpr int64_t kFrameLogIntervalNs = 250'000'000;

    int surfaceDeadlineMs() {
      // ANDROMEDA_LOCK_SURFACE_MS lengthens the wait for the harness checks that look into it.
      const char* wait = std::getenv("ANDROMEDA_LOCK_SURFACE_MS");
      const int ms = wait != nullptr ? std::atoi(wait) : 0;
      return ms > 0 ? ms : kSurfaceDeadlineMs;
    }
  } // namespace

  LockSurface::LockSurface(
      const PolicyContext& context, wlr_session_lock_surface_v1* lockSurface, wlr_scene_tree* parent
  )
      : SceneNode(SceneNodeKind::LockSurface), m_context(context), m_lockSurface(lockSurface) {
    m_lockSurface->data = this;
    m_sceneTree = parent != nullptr ? wlr_scene_subsurface_tree_create(parent, m_lockSurface->surface) : nullptr;
    if (m_sceneTree == nullptr) {
      kLog.error("failed to create lock surface scene tree");
    } else {
      m_sceneTree->node.data = sceneNodeData(this);
    }

    m_map.notify = onMap;
    wl_signal_add(&m_lockSurface->surface->events.map, &m_map);
    m_unmap.notify = onUnmap;
    wl_signal_add(&m_lockSurface->surface->events.unmap, &m_unmap);
    m_destroy.notify = onDestroy;
    wl_signal_add(&m_lockSurface->events.destroy, &m_destroy);
    m_outputCommit.notify = onOutputCommit;
    wl_signal_add(&m_lockSurface->output->events.commit, &m_outputCommit);
    m_commit.notify = onCommit;
    wl_signal_add(&m_lockSurface->surface->events.commit, &m_commit);

    m_context.model.animation.add(*this);
    configure();
  }

  int LockSurface::pollBackdrop() {
    const int recheckMs = m_glassMask.pollBackdrop(m_context.model.protocols.dskSurfaces.get(), surface());
    if (m_glassMask.animating() && output() != nullptr) {
      Output::requestFrameOn(output());
    }
    return recheckMs;
  }

  bool LockSurface::animatesOn(const Output* out) const { return out != nullptr && output() == out->wlr(); }

  LockSurface::~LockSurface() {
    m_context.model.animation.remove(*this);
    if (m_map.link.next != nullptr) {
      wl_list_remove(&m_map.link);
      wl_list_remove(&m_unmap.link);
      wl_list_remove(&m_destroy.link);
      wl_list_remove(&m_outputCommit.link);
      wl_list_remove(&m_commit.link);
    }
    if (m_lockSurface != nullptr && m_lockSurface->data == this) {
      m_lockSurface->data = nullptr;
    }
  }

  wlr_surface* LockSurface::surface() const { return m_lockSurface != nullptr ? m_lockSurface->surface : nullptr; }

  wlr_output* LockSurface::output() const { return m_lockSurface != nullptr ? m_lockSurface->output : nullptr; }

  std::optional<std::string> LockSurface::staleFrameCallback(int64_t nowNs, int64_t staleNs) const {
    wlr_surface* surface = this->surface();
    if (!m_mapped
        || surface == nullptr
        || m_sceneTree == nullptr
        || wl_list_empty(&surface->current.frame_callback_list)
        || nowNs - m_lastCommitNs < staleNs) {
      return std::nullopt;
    }
    // Walks disabled nodes too: wlr_scene_node_for_each_buffer skips them, and a disabled node is one of the blockers.
    const auto find = [surface](this const auto& self, wlr_scene_node* node) -> wlr_scene_surface* {
      if (node->type == WLR_SCENE_NODE_BUFFER) {
        wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
        return sceneSurface != nullptr && sceneSurface->surface == surface ? sceneSurface : nullptr;
      }
      if (node->type != WLR_SCENE_NODE_TREE) {
        return nullptr;
      }
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
        if (wlr_scene_surface* found = self(child)) {
          return found;
        }
      }
      return nullptr;
    };
    wlr_scene_surface* sceneSurface = find(&m_sceneTree->node);
    const char* blocker = sceneSurface != nullptr
        ? wlr_scene_surface_frame_done_blocker(sceneSurface, m_lockSurface->output)
        : "no scene buffer";
    return std::format(
        "{} ms since its last commit, {}", (nowNs - m_lastCommitNs) / 1'000'000,
        blocker != nullptr ? blocker : "shown on its output"
    );
  }

  void LockSurface::setHiddenForTest(bool hidden) {
    if (m_sceneTree != nullptr) {
      wlr_scene_node_set_enabled(&m_sceneTree->node, !hidden);
    }
  }

  void LockSurface::focus() {
    wlr_surface* surface = this->surface();
    if (surface == nullptr) {
      return;
    }

    wlr_seat* seat = m_context.above.seat->wlr();
    // Session lock takes the entire seat. Cancel any popup or drag keyboard
    // grab left by the unlocked desktop before delivering the lock surface's
    // enter, otherwise the first key can disappear into that stale grab.
    bool endedGrab = false;
    if (wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
      endedGrab = true;
    }
    if (!endedGrab && seat->keyboard_state.focused_surface == surface) {
      return;
    }

    m_context.focus.enterKeyboard(surface, KeyboardGrab::Respect);
    m_context.model.ports.outputPolicy->refreshOutputPolicies();
  }

  void LockSurface::configure() {
    if (m_lockSurface == nullptr) {
      return;
    }

    wlr_output* output = m_lockSurface->output;
    int width = 0;
    int height = 0;
    wlr_output_effective_resolution(output, &width, &height);
    // Deduplicate sent sizes, including unacked configures, to avoid repaint loops.
    if (width != m_configuredWidth || height != m_configuredHeight) {
      wlr_session_lock_surface_v1_configure(m_lockSurface, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
      m_configuredWidth = width;
      m_configuredHeight = height;
    }

    if (m_sceneTree != nullptr) {
      wlr_box layoutBox{};
      wlr_output_layout_get_box(m_context.model.screens.layout(), output, &layoutBox);
      wlr_scene_node_set_position(&m_sceneTree->node, layoutBox.x, layoutBox.y);
    }
  }

  void LockSurface::fadeOut() const {
    const DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
    const DskSurfaceManager::State* asked =
        dsk != nullptr && m_lockSurface != nullptr ? dsk->state(m_lockSurface->surface) : nullptr;
    if (asked == nullptr || !asked->fadesOnUnlock) {
      return;
    }
    Output* out = m_context.model.screens.fromWlr(output());
    // Off with the animations, as every other fade of the compositor.
    if (!m_mapped || m_sceneTree == nullptr || out == nullptr || !config().animation.enabled) {
      return;
    }
    // Under the lock tree, so a lock that starts during the fade covers it.
    wlr_scene_tree* frame = wlr_scene_tree_create(m_context.model.layers.heldFrame());
    if (frame == nullptr) {
      return;
    }
    wlr_scene_node_set_position(&frame->node, m_sceneTree->node.x, m_sceneTree->node.y);
    if (copyShownBuffers(m_sceneTree, frame, m_context.model.protocols.dskSurfaces.get()).empty()) {
      wlr_scene_node_destroy(&frame->node);
      return;
    }
    m_glassMask.copyInto(frame);
    // A capture never saw the lock screen and does not now.
    wlr_scene_node_set_capture_excluded(&frame->node, true);
    // The lock screen's wallpaper lies where the desktop's does, so this reads as the windows coming in over it.
    const SpringConfig spring = motionSpring(Tokens::springAdapt);
    (void)m_context.model.windows.closeSnapshots().animate(
        out, frame, frame, {}, {},
        CloseStyle{
            .durationMs = springDurationMs(spring),
            .curve = {.easing = Easing::Spring, .spring = spring},
            .style = "fade",
            .event = AnimationEvent::Layers
        }
    );
    out->requestFrame();
    kLog.debug("lock screen fades on {}", out->wlr()->name);
  }

  void LockSurface::onMap(wl_listener* listener, void* /*data*/) {
    LockSurface* self;
    self = wl_container_of(listener, self, m_map);
    self->handleMap();
  }

  void LockSurface::onUnmap(wl_listener* listener, void* /*data*/) {
    LockSurface* self;
    self = wl_container_of(listener, self, m_unmap);
    self->handleUnmap();
  }

  void LockSurface::onDestroy(wl_listener* listener, void* /*data*/) {
    LockSurface* self;
    self = wl_container_of(listener, self, m_destroy);
    self->handleDestroy();
  }

  void LockSurface::onOutputCommit(wl_listener* listener, void* /*data*/) {
    LockSurface* self;
    self = wl_container_of(listener, self, m_outputCommit);
    self->handleOutputCommit();
  }

  void LockSurface::onCommit(wl_listener* listener, void* /*data*/) {
    LockSurface* self = wl_container_of(listener, self, m_commit);
    self->m_lastCommitNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    self->updateBlur();
    self->updateShapeGlass();
    // A capture is black while locked, so tests see the lock draw through this line.
    if (const wlr_surface* surface = self->surface(); surface != nullptr && surface->buffer != nullptr) {
      ++self->m_unloggedFrames;
      ++self->m_frames;
      if (self->m_lastFrameLogNs == 0 || self->m_lastCommitNs - self->m_lastFrameLogNs >= kFrameLogIntervalNs) {
        // With the total no two lines are the same: the log folds equal ones.
        kLog.debug(
            "lock frame output={} commits={} total={}",
            self->m_lockSurface->output != nullptr ? self->m_lockSurface->output->name : "(none)",
            std::exchange(self->m_unloggedFrames, 0U), self->m_frames
        );
        self->m_lastFrameLogNs = self->m_lastCommitNs;
      }
    }
  }

  void LockSurface::updateBlur() {
    wlr_surface* surface = this->surface();
    const DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
    m_glassMask.update(m_sceneTree, surface, dsk != nullptr && surface != nullptr ? dsk->state(surface) : nullptr);
    // A removed front starts to fade without damage of its own.
    if (m_glassMask.animating() && output() != nullptr) {
      Output::requestFrameOn(output());
    }
    const BackgroundEffectManager* effects = m_context.model.protocols.backgroundEffects.get();
    const pixman_region32_t* region =
        surface != nullptr && effects != nullptr ? effects->blurRegion(surface) : nullptr;
    if (m_sceneTree == nullptr || region == nullptr) {
      m_blur.hide();
      return;
    }
    const wlr_box box{0, 0, surface->current.width, surface->current.height};
    const pixman_box32_t* extents = pixman_region32_extents(region);
    const wlr_box clip{extents->x1, extents->y1, extents->x2 - extents->x1, extents->y2 - extents->y1};
    // A full-screen backdrop follows the slider's blur strength only (fade scales the blur size): no rim or lens.
    m_blur.setFade(configGlass(glass::Kind::Sheet).blurStrength);
    // Optimized: samples the cached wallpaper blur, never the windows under the lock.
    m_blur.update(
        m_sceneTree, surface, box, box, corner_radii_none(), &clip, SurfaceBlurOptions{.enabled = true, .optimized = true}
    );
  }

  void LockSurface::updateShapeGlass() {
    wlr_surface* surface = this->surface();
    const DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
    const DskSurfaceManager::State* state = dsk != nullptr && surface != nullptr ? dsk->state(surface) : nullptr;
    std::vector<const DskSurfaceManager::ShapeMotion*> shapes;
    std::vector<RoleInks::Piece> pieces;
    if (state != nullptr) {
      for (const DskSurfaceManager::ShapeMotion* shape : state->shapes) {
        if (const auto role = readRoleGlass(*shape)) {
          shapes.push_back(shape);
          pieces.push_back({.identity = shape->identity, .glass = *role});
        }
      }
    }
    wlr_scene_tree* tree =
        !shapes.empty() && m_sceneTree != nullptr ? wlr_scene_subsurface_tree_get_glass_tree(&m_sceneTree->node) : nullptr;
    if (tree == nullptr) {
      for (SurfaceBlur& glass : m_shapeGlass) {
        glass.hide();
      }
      m_shapeInks.reset();
      return;
    }
    m_shapeInks.sync(pieces, windowInkRules());
    if (m_shapeGlass.size() < shapes.size()) {
      m_shapeGlass.resize(shapes.size());
    }
    const wlr_box box{0, 0, surface->current.width, surface->current.height};
    // In creation order, the first lowest; a new node starts at the bottom.
    wlr_scene_node* below = nullptr;
    for (std::size_t i = 0; i < m_shapeGlass.size(); ++i) {
      SurfaceBlur& glass = m_shapeGlass[i];
      if (i >= shapes.size()) {
        glass.hide();
        continue;
      }
      // It lies over the lock screen's own picture, never on the wallpaper the optimized blur caches.
      glass.setLive(true);
      drawDskShape(
          glass, *state, *shapes[i], tree, surface, box, box, SurfaceBlurOptions{.enabled = true, .optimized = false},
          1.0F, &m_shapeInks, ShapeMeasures::Nothing
      );
      wlr_scene_node* node = glass.sceneNode();
      if (node == nullptr) {
        continue;
      }
      if (below != nullptr) {
        wlr_scene_node_place_above(node, below);
      }
      below = node;
    }
    for (const RoleInks::Change& change : m_shapeInks.takeChanges()) {
      dsk->sendInk(surface, change.identity, change.ink, change.animate);
    }
  }

  void LockSurface::handleMap() {
    m_mapped = true;
    if (SessionLock* lock = m_context.parts.sessionLock.get()) {
      lock->surfaceMapped(this);
      if (lock->presenting() || lock->locked()) {
        focus();
      }
    }
    m_context.model.ports.activity->updateIdleInhibit();
  }

  void LockSurface::handleUnmap() {
    m_mapped = false;
    if (SessionLock* lock = m_context.parts.sessionLock.get();
        lock != nullptr && (lock->presenting() || lock->locked())) {
      lock->focusMappedSurface();
    }
    m_context.model.ports.activity->updateIdleInhibit();
  }

  void LockSurface::handleDestroy() {
    wl_list_remove(&m_map.link);
    wl_list_remove(&m_unmap.link);
    wl_list_remove(&m_destroy.link);
    wl_list_remove(&m_outputCommit.link);
    wl_list_remove(&m_commit.link);
    m_map.link.next = nullptr;
    m_unmap.link.next = nullptr;
    m_destroy.link.next = nullptr;
    m_outputCommit.link.next = nullptr;
    m_commit.link.next = nullptr;
    if (m_lockSurface != nullptr && m_lockSurface->data == this) {
      m_lockSurface->data = nullptr;
    }
    m_lockSurface = nullptr;
    m_sceneTree = nullptr;
    m_mapped = false;

    if (SessionLock* lock = m_context.parts.sessionLock.get()) {
      lock->removeSurface(this);
    }
  }

  void LockSurface::handleOutputCommit() { configure(); }

  SessionLock::SessionLock(const PolicyContext& context, wlr_session_lock_v1* lock) : m_context(context), m_lock(lock) {
    m_lock->data = this;

    m_sceneTree = wlr_scene_tree_create(m_context.model.layers.lock());
    if (m_sceneTree == nullptr) {
      kLog.error("failed to create session lock scene tree");
    } else {
      wlr_scene_node_set_enabled(&m_sceneTree->node, false);
    }

    m_newSurface.notify = onNewSurface;
    wl_signal_add(&m_lock->events.new_surface, &m_newSurface);
    m_unlock.notify = onUnlock;
    wl_signal_add(&m_lock->events.unlock, &m_unlock);
    m_destroy.notify = onDestroy;
    wl_signal_add(&m_lock->events.destroy, &m_destroy);
    m_context.ports.lock = this;

    kLog.info("session lock requested");
  }

  SessionLock::~SessionLock() {
    m_context.ports.lock = &noLock();
    m_presentationDeadline.cancelBackup();
    if (m_deadline != nullptr) {
      wl_event_source_remove(m_deadline);
      m_deadline = nullptr;
    }
    if (m_newSurface.link.next != nullptr) {
      wl_list_remove(&m_newSurface.link);
      wl_list_remove(&m_unlock.link);
      wl_list_remove(&m_destroy.link);
    }
    m_surfaces.clear();
    if (m_sceneTree != nullptr) {
      wlr_scene_node_destroy(&m_sceneTree->node);
      m_sceneTree = nullptr;
    }
    if (m_lock != nullptr && m_lock->data == this) {
      m_lock->data = nullptr;
    }
  }

  bool SessionLock::presenting() const { return m_phase == Phase::Presenting; }

  bool SessionLock::locked() const { return m_phase == Phase::Locked; }

  void SessionLock::start() {
    m_deadline = wl_event_loop_add_timer(wl_display_get_event_loop(m_context.model.device.display()), onDeadline, this);
    if (surfacesReady()) {
      beginPresenting(false);
      return;
    }
    if (m_deadline == nullptr || wl_event_source_timer_update(m_deadline, surfaceDeadlineMs()) < 0) {
      kLog.error("failed to arm session lock surface deadline; using secure blank immediately");
      beginPresenting(true);
    }
  }

  void SessionLock::removeSurface(LockSurface* surface) {
    std::erase_if(m_surfaces, [surface](const std::unique_ptr<LockSurface>& entry) { return entry.get() == surface; });
    if (m_phase != Phase::WaitingForSurfaces) {
      focusMappedSurface();
    }
  }

  int SessionLock::pollBackdrops(const Output& output) {
    int soonestMs = 0;
    for (const auto& surface : m_surfaces) {
      if (!surface->animatesOn(&output)) {
        continue;
      }
      if (const int ms = surface->pollBackdrop(); ms > 0 && (soonestMs == 0 || ms < soonestMs)) {
        soonestMs = ms;
      }
    }
    return soonestMs;
  }

  void SessionLock::handleOutputCommit(Output& output, uint32_t commitSeq) {
    if (m_phase != Phase::Presenting || !outputActive(output)) {
      return;
    }
    syncOutputPresentations();
    OutputPresentation* presentation = presentationFor(output.wlr());
    if (presentation == nullptr || presentation->presented) {
      return;
    }
    presentation->commitSeq = commitSeq;
    presentation->hasCommit = true;
  }

  void SessionLock::handleOutputPresent(Output& output, uint32_t commitSeq, bool presented) {
    if (m_phase != Phase::Presenting) {
      return;
    }
    OutputPresentation* presentation = presentationFor(output.wlr());
    if (presentation == nullptr
        || presentation->presented
        || !presentation->hasCommit
        || presentation->commitSeq != commitSeq) {
      return;
    }
    if (!presented) {
      presentation->hasCommit = false;
      output.scheduleFullFrame();
      return;
    }
    presentation->presented = true;
    maybeSendLocked();
  }

  void SessionLock::handleOutputStateChanged(Output& output) {
    if (m_phase == Phase::WaitingForSurfaces) {
      if (surfacesReady()) {
        beginPresenting(false);
      }
      return;
    }
    if (m_phase == Phase::Locked) {
      focusMappedSurface();
      return;
    }
    if (m_phase != Phase::Presenting) {
      return;
    }

    syncOutputPresentations();
    if (OutputPresentation* presentation = presentationFor(output.wlr())) {
      presentation->hasCommit = false;
      presentation->presented = false;
      output.scheduleFullFrame();
    }
    maybeSendLocked();
    focusMappedSurface();
  }

  void SessionLock::outputsChanged() {
    if (m_phase == Phase::WaitingForSurfaces) {
      if (surfacesReady()) {
        beginPresenting(false);
      }
      return;
    }
    if (m_phase == Phase::Locked) {
      focusMappedSurface();
      return;
    }
    if (m_phase != Phase::Presenting) {
      return;
    }

    syncOutputPresentations();
    for (OutputPresentation& presentation : m_outputPresentations) {
      if (!presentation.presented && !presentation.hasCommit) {
        if (Output* output = m_context.model.screens.fromWlr(presentation.output)) {
          output->scheduleFullFrame();
        }
      }
    }
    maybeSendLocked();
    focusMappedSurface();
  }

  void SessionLock::forgetOutput(wlr_output* output) {
    std::erase_if(m_outputPresentations, [output](const OutputPresentation& entry) { return entry.output == output; });
  }

  void SessionLock::onNewSurface(wl_listener* listener, void* data) {
    SessionLock* self;
    self = wl_container_of(listener, self, m_newSurface);
    self->handleNewSurface(data);
  }

  void SessionLock::onUnlock(wl_listener* listener, void* /*data*/) {
    SessionLock* self;
    self = wl_container_of(listener, self, m_unlock);
    self->handleUnlock();
  }

  void SessionLock::onDestroy(wl_listener* listener, void* /*data*/) {
    SessionLock* self;
    self = wl_container_of(listener, self, m_destroy);
    self->handleDestroy();
  }

  int SessionLock::onDeadline(void* data) {
    auto* self = static_cast<SessionLock*>(data);
    switch (self->m_phase) {
    case Phase::WaitingForSurfaces:
      self->beginPresenting(true);
      break;
    case Phase::Presenting:
      self->sendLocked(true);
      break;
    case Phase::Locked:
    case Phase::Unlocked:
      break;
    }
    return 0;
  }

  void SessionLock::handleNewSurface(void* data) {
    auto* lockSurface = static_cast<wlr_session_lock_surface_v1*>(data);
    kLog.debug("lock surface output={}", lockSurface->output != nullptr ? lockSurface->output->name : "(none)");
    m_surfaces.push_back(std::make_unique<LockSurface>(m_context, lockSurface, m_sceneTree));
  }

  void SessionLock::handleUnlock() {
    if (!m_context.model.session.unlockAllowed()) {
      // The client destroys the lock next; removeSessionLock then keeps the session locked and asks for a relock.
      kLog.warn("session unlock refused in this session phase; the session stays locked");
      return;
    }
    m_phase = Phase::Unlocked;
    kLog.info("session unlocked");
    // Before the lock tree hides: the copies are of what it shows.
    for (const auto& surface : m_surfaces) {
      surface->fadeOut();
    }
    m_context.requests.unlockSession();
  }

  void SessionLock::handleDestroy() {
    wl_list_remove(&m_newSurface.link);
    wl_list_remove(&m_unlock.link);
    wl_list_remove(&m_destroy.link);
    m_newSurface.link.next = nullptr;
    m_unlock.link.next = nullptr;
    m_destroy.link.next = nullptr;
    if (m_lock != nullptr && m_lock->data == this) {
      m_lock->data = nullptr;
    }
    m_lock = nullptr;
    m_surfaces.clear();

    const bool unlocked = m_phase == Phase::Unlocked;
    const PolicyContext& context = m_context;
    if (!unlocked) {
      if (context.model.session.locked()) {
        kLog.warn("session lock client destroyed while locked; keeping session locked");
      } else {
        kLog.warn("session lock client destroyed before lock confirmation; locking behind the blank");
      }
    }
    context.requests.removeSessionLock(this);
  }

  void SessionLock::surfaceMapped(LockSurface* /*surface*/) {
    if (m_phase == Phase::WaitingForSurfaces && surfacesReady()) {
      beginPresenting(false);
    }
  }

  void SessionLock::beginPresenting(bool deadlineExpired) {
    if (m_phase != Phase::WaitingForSurfaces || m_lock == nullptr) {
      return;
    }
    switch (m_presentationDeadline.arm(
        wl_display_get_event_loop(m_context.model.device.display()), m_deadline, kPresentDeadlineMs, onDeadline, this
    )) {
    case PresentationDeadline::ArmResult::Primary:
      break;
    case PresentationDeadline::ArmResult::Backup:
      kLog.warn("failed to arm session lock present timer; using backup deadline");
      break;
    case PresentationDeadline::ArmResult::Unavailable:
      kLog.error("session lock present deadline unavailable; keeping the secure lock and waiting for presentation");
      break;
    }
    if (deadlineExpired) {
      kLog.warn("lock surfaces were not ready after {} ms; using the secure blank", surfaceDeadlineMs());
    }

    m_phase = Phase::Presenting;
    if (m_sceneTree != nullptr) {
      wlr_scene_node_set_enabled(&m_sceneTree->node, true);
    }
    m_context.requests.activateSessionLock(this);
    syncOutputPresentations();
    for (OutputPresentation& presentation : m_outputPresentations) {
      if (Output* output = m_context.model.screens.fromWlr(presentation.output)) {
        output->scheduleFullFrame();
      }
    }
    focusMappedSurface();
    maybeSendLocked();
  }

  void SessionLock::syncOutputPresentations() {
    std::erase_if(m_outputPresentations, [this](const OutputPresentation& presentation) {
      Output* output = m_context.model.screens.fromWlr(presentation.output);
      return output == nullptr || !outputActive(*output);
    });
    for (const std::unique_ptr<Output>& output : m_context.model.screens.all()) {
      if (!outputActive(*output) || presentationFor(output->wlr()) != nullptr) {
        continue;
      }
      m_outputPresentations.push_back({.output = output->wlr()});
    }
  }

  void SessionLock::maybeSendLocked() {
    if (m_phase != Phase::Presenting || m_lock == nullptr) {
      return;
    }
    syncOutputPresentations();
    if (!std::ranges::all_of(m_outputPresentations, [](const OutputPresentation& presentation) {
          return presentation.presented;
        })) {
      return;
    }
    sendLocked(false);
  }

  void SessionLock::sendLocked(bool deadlineExpired) {
    if (m_phase != Phase::Presenting || m_lock == nullptr) {
      return;
    }
    if (deadlineExpired) {
      // Withholding locked hides nothing (a failing output keeps scanning out its last frame) and would leave the
      // lock client unable to take a password.
      for (const OutputPresentation& presentation : m_outputPresentations) {
        if (!presentation.presented) {
          kLog.warn("{} presented no lock frame after {} ms; locking without it", presentation.output->name,
                    kPresentDeadlineMs);
        }
      }
    }
    if (m_deadline != nullptr) {
      wl_event_source_timer_update(m_deadline, 0);
    }
    m_presentationDeadline.cancelBackup();
    wlr_session_lock_v1_send_locked(m_lock);
    m_phase = Phase::Locked;
    kLog.info("session is locked");
    m_context.requests.readyForSleepIfLocked();
  }

  void SessionLock::focusMappedSurface() {
    // Surface destruction can arrive after unlock restored desktop focus.
    if (m_phase == Phase::Unlocked) {
      return;
    }
    const auto surface = std::ranges::find_if(m_surfaces, [this](const std::unique_ptr<LockSurface>& entry) {
      Output* output = m_context.model.screens.fromWlr(entry->output());
      return entry->mapped() && output != nullptr && outputActive(*output);
    });
    if (surface != m_surfaces.end()) {
      (*surface)->focus();
    } else {
      m_context.keyboards.clearFocus();
      m_context.model.ports.outputPolicy->refreshOutputPolicies();
    }
  }

  bool SessionLock::outputActive(const Output& output) const {
    const wlr_output* wlrOutput = output.wlr();
    return output.desktopEnabled()
        && !output.dpmsOff()
        && wlrOutput != nullptr
        && wlrOutput->enabled
        && wlrOutput->width > 0
        && wlrOutput->height > 0;
  }

  bool SessionLock::surfacesReady() const {
    return std::ranges::all_of(m_context.model.screens.all(), [this](const std::unique_ptr<Output>& output) {
      if (!outputActive(*output)) {
        return true;
      }
      return std::ranges::any_of(m_surfaces, [&output](const std::unique_ptr<LockSurface>& surface) {
        return surface->mapped() && surface->output() == output->wlr();
      });
    });
  }

  SessionLock::OutputPresentation* SessionLock::presentationFor(wlr_output* output) {
    const auto presentation = std::ranges::find_if(m_outputPresentations, [output](const OutputPresentation& entry) {
      return entry.output == output;
    });
    return presentation != m_outputPresentations.end() ? &*presentation : nullptr;
  }

} // namespace andromeda
