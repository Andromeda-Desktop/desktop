#include "platform/surface.h"

#include "core/log.h"
#include "core/ui_phase.h"
#include "platform/a11y_roots.h"
#include "platform/frame_stats_sink.h"
#include "render/animation/animation_manager.h"
#include "render/animation/token_spring.h"
#include "render/backend/native_egl_window.h"
#include "render/core/startup_metrics.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/cut_content.h"
#include "render/scene/glyph_node.h"
#include "render/scene/node.h"
#include "render/scene/text_node.h"
#include "util/sys_utils.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace {

  constexpr Logger kLog("surface");
  constexpr float kSlowSurfaceOperationDebugMs = 50.0F;
  constexpr float kSlowSurfaceOperationWarnMs = 1000.0F;
  // A frame closer than this to the last presented one asks for a frame callback, which paces it to the output. Longer
  // than two refreshes at 60 Hz: neither jitter nor one late frame may end the pacing of a scroll.
  constexpr auto kFramePacingWindow = std::chrono::milliseconds(40);
  // A shorter pause keeps the buffers.
  constexpr std::chrono::milliseconds kRestDelay{10000};
  // After the first frame that follows a rest: past the compositor's use of the buffer before it.
  constexpr std::chrono::milliseconds kSpareDelay{50};
  // The compositor suspends a hidden window well within this.
  constexpr auto kSuspendGrace = std::chrono::milliseconds(500);

  std::uint32_t scaledExtent(std::uint32_t logical, float scale) noexcept {
    if (logical == 0) {
      return 0;
    }
    return std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(static_cast<float>(logical) * scale)));
  }

  std::vector<Surface*>& pendingRenderQueue() {
    static std::vector<Surface*> queue;
    return queue;
  }

  // The lists being drained: a callback may destroy a surface that is still to come in one.
  std::vector<std::vector<Surface*>*>& activeDrains() {
    static std::vector<std::vector<Surface*>*> lists;
    return lists;
  }

  struct ActiveDrain {
    explicit ActiveDrain(std::vector<Surface*>& list) { activeDrains().push_back(&list); }
    ~ActiveDrain() { activeDrains().pop_back(); }
    ActiveDrain(const ActiveDrain&) = delete;
    ActiveDrain& operator=(const ActiveDrain&) = delete;
  };

  template <typename Run> void drainQueue(std::vector<Surface*>& queue, Run run) {
    std::vector<Surface*> pending = std::exchange(queue, {});
    if (pending.empty()) {
      return;
    }
    const ActiveDrain active(pending);
    for (std::size_t i = 0; i < pending.size(); ++i) {
      if (pending[i] != nullptr) {
        run(*pending[i]);
      }
    }
  }

  std::unordered_set<const Surface*>& liveSurfaces() {
    static std::unordered_set<const Surface*> surfaces;
    return surfaces;
  }

  std::unordered_map<std::string_view, std::uint64_t>& framesByOwner() {
    static std::unordered_map<std::string_view, std::uint64_t> frames;
    return frames;
  }

  std::vector<Surface*>& pendingFrameWorkQueue() {
    static std::vector<Surface*> queue;
    return queue;
  }

  std::vector<Surface*>& pendingStateCommitQueue() {
    static std::vector<Surface*> queue;
    return queue;
  }

  bool idleProfileEnabled() {
    static const bool enabled = SysUtils::isEnvFlagOn("ANDROMEDA_IDLE_PROFILE") || SysUtils::isEnvFlagOn("NOCTALIA_IDLE_PROFILE");
    return enabled;
  }

  bool blurTraceEnabled() {
    static const bool enabled = SysUtils::isEnvFlagOn("ANDROMEDA_BLUR_TRACE") || SysUtils::isEnvFlagOn("NOCTALIA_BLUR_TRACE");
    return enabled;
  }

  std::string_view surfaceTraceName(const Surface& surface) {
    const auto& name = surface.debugName();
    if (name.empty()) {
      return "surface";
    }
    return name;
  }

  bool accessibleGapsReported() {
    static const bool enabled = SysUtils::isEnvFlagOn("DESK_A11Y_STRICT");
    return enabled;
  }

  void reportAccessibleGaps(const Surface& surface, const Node& root) {
    static std::unordered_set<std::string> reported;
    for (const AccessibleGap& gap : accessibleGaps(root)) {
      const std::string fault = gap.role == AccessibleRole::None
          ? std::string("a control without a role")
          : std::format("a {} without a name", accessibleRoleName(gap.role));
      const std::string size = std::format("{:.0f}x{:.0f}", gap.node->width(), gap.node->height());
      if (reported
              .insert(std::format("{}\n{}\n{}\n{}\n{}", fault, surfaceTraceName(surface), size, gap.inside, gap.text))
              .second) {
        kLog.warn("a11y strict: {} in \"{}\", {} at {:.0f},{:.0f}, inside \"{}\", with the text \"{}\"", fault,
                  surfaceTraceName(surface), size, gap.x, gap.y, Private{gap.inside}, Private{gap.text});
      }
    }
  }

  // DESK_TEXT_SIZES=1 logs each text and symbol that shows with its size, for tests/e2e/ui_scale_text.sh.
  bool textSizesReported() {
    static const bool enabled = SysUtils::isEnvFlagOn("DESK_TEXT_SIZES");
    return enabled;
  }

  // `scale` is what the nodes above enlarge this one by: the size is the one on screen.
  void reportTextSizes(const Surface& surface, const Node& node, float scale) {
    static std::unordered_set<std::string> reported;
    if (!node.visible() || node.opacity() <= 0.0F) {
      return;
    }
    scale *= node.scaleY();
    std::string shown;
    float size = 0.0F;
    if (const auto* text = dynamic_cast<const TextNode*>(&node); text != nullptr && !text->sensitive()) {
      shown = text->text();
      size = text->fontSize() * scale;
    } else if (const auto* glyph = dynamic_cast<const GlyphNode*>(&node); glyph != nullptr) {
      shown = std::format("symbol U+{:04X}", static_cast<std::uint32_t>(glyph->codepoint()));
      size = glyph->fontSize() * scale;
    }
    if (!shown.empty() && reported.insert(std::format("{}\n{:.2f}\n{}", surfaceTraceName(surface), size, shown)).second) {
      kLog.info("text size: {:.2f} in \"{}\": {}", size, surfaceTraceName(surface), Private{shown});
    }
    for (const auto& child : node.children()) {
      reportTextSizes(surface, *child, scale);
    }
  }

  bool cutContentReported() {
    static const bool enabled = SysUtils::isEnvFlagOn("DESK_LAYOUT_STRICT");
    return enabled;
  }

  void reportCutContent(const Surface& surface, const Node& root) {
    static std::unordered_set<std::string> reported;
    for (const CutContent& cut :
         cutContent(root, static_cast<float>(surface.width()), static_cast<float>(surface.height()))) {
      const char* edge = cut.edge == CutContent::Edge::Surface ? "cut by the window"
          : cut.edge == CutContent::Edge::Parent             ? "cut by a parent that does not scroll"
                                                             : "over its neighbour";
      if (reported.insert(std::format("{}\n{}\n{}", surfaceTraceName(surface), edge, cut.what)).second) {
        kLog.warn("layout strict: {} in \"{}\", by {:.0f} at {:.0f},{:.0f}: {}", edge,
                  surfaceTraceName(surface), cut.past, cut.x, cut.y, Private{cut.what});
      }
    }
  }

  void traceSurfaceEvent(const Surface& surface, std::string_view event) {
    if (!blurTraceEnabled()) {
      return;
    }

    kLog.debug(
        "blur-trace {} name={} self={} phase={} running={} logical={}x{} buffer={}x{} scale={:.3F}", event,
        surfaceTraceName(surface), static_cast<const void*>(&surface), uiPhaseName(currentUiPhase()),
        surface.isRunning(), surface.width(), surface.height(),
        surface.bufferWidthFor(surface.width()), surface.bufferHeightFor(surface.height()),
        surface.effectiveBufferScale()
    );
  }

  struct SurfaceProfileState {
    SurfaceIdleProfileEntry total;
    std::unordered_map<const Surface*, SurfaceIdleProfileEntry> surfaces;
  };

  SurfaceProfileState& surfaceProfileState() {
    static SurfaceProfileState state;
    return state;
  }

  enum class SurfaceProfileEvent : std::uint8_t {
    RequestUpdate,
    RequestUpdateOnly,
    RequestLayout,
    RequestRedraw,
    RequestPlacement,
    QueueFrameWork,
    ProcessFrameWork,
    QueueRender,
    ProcessQueuedRender,
    PrepareCallback,
    FrameTick,
    AnimationTick,
    UpdateCallback,
    Render,
  };

  void addSurfaceProfileEvent(SurfaceIdleProfileEntry& entry, SurfaceProfileEvent event, double ms) {
    switch (event) {
    case SurfaceProfileEvent::RequestUpdate:
      ++entry.requestUpdate;
      break;
    case SurfaceProfileEvent::RequestUpdateOnly:
      ++entry.requestUpdateOnly;
      break;
    case SurfaceProfileEvent::RequestLayout:
      ++entry.requestLayout;
      break;
    case SurfaceProfileEvent::RequestRedraw:
      ++entry.requestRedraw;
      break;
    case SurfaceProfileEvent::RequestPlacement:
      ++entry.requestPlacement;
      break;
    case SurfaceProfileEvent::QueueFrameWork:
      ++entry.queuedFrameWork;
      break;
    case SurfaceProfileEvent::ProcessFrameWork:
      ++entry.processedFrameWork;
      break;
    case SurfaceProfileEvent::QueueRender:
      ++entry.queuedRenders;
      break;
    case SurfaceProfileEvent::ProcessQueuedRender:
      ++entry.processedQueuedRenders;
      break;
    case SurfaceProfileEvent::PrepareCallback:
      ++entry.prepareCallbacks;
      entry.prepareMs += ms;
      break;
    case SurfaceProfileEvent::FrameTick:
      ++entry.frameTicks;
      entry.frameTickMs += ms;
      break;
    case SurfaceProfileEvent::AnimationTick:
      ++entry.animationTicks;
      entry.animationMs += ms;
      break;
    case SurfaceProfileEvent::UpdateCallback:
      ++entry.updateCallbacks;
      entry.updateMs += ms;
      break;
    case SurfaceProfileEvent::Render:
      ++entry.renders;
      entry.renderMs += ms;
      break;
    }
  }

  void recordSurfaceProfileEvent(const Surface& surface, SurfaceProfileEvent event, double ms = 0.0) {
    if (!idleProfileEnabled()) {
      return;
    }

    auto& state = surfaceProfileState();
    addSurfaceProfileEvent(state.total, event, ms);

    auto& entry = state.surfaces[&surface];
    if (entry.label.empty()) {
      entry.label = std::format(
          "{}@{:x} {}x{}", typeid(surface).name(), reinterpret_cast<std::uintptr_t>(&surface), surface.width(),
          surface.height()
      );
    }
    addSurfaceProfileEvent(entry, event, ms);
  }

  template <typename Fn> float elapsedMs(Fn&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
  }

  template <typename... Args> void logSlowSurfaceOperation(float ms, std::format_string<Args...> fmt, Args&&... args) {
    if (ms >= kSlowSurfaceOperationWarnMs) {
      kLog.warn(fmt, std::forward<Args>(args)...);
    } else if (ms >= kSlowSurfaceOperationDebugMs) {
      kLog.debug(fmt, std::forward<Args>(args)...);
    }
  }

  class ScopedBoolFlag {
  public:
    explicit ScopedBoolFlag(bool& flag) noexcept : m_flag(flag) { m_flag = true; }
    ~ScopedBoolFlag() { m_flag = false; }

    ScopedBoolFlag(const ScopedBoolFlag&) = delete;
    ScopedBoolFlag& operator=(const ScopedBoolFlag&) = delete;

  private:
    bool& m_flag;
  };

  // Frame callbacks carry 32-bit milliseconds with an undefined base; wlroots sends CLOCK_MONOTONIC, the clock of
  // steady_clock. Unsigned subtraction handles the wrap. A time in the future or over 1 s old has another base: use now.
  std::chrono::steady_clock::time_point frameTimeFromCallback(std::uint32_t callbackMs) {
    const auto now = std::chrono::steady_clock::now();
    const auto nowMs = static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()
    );
    const std::uint32_t ageMs = nowMs - callbackMs;
    if (ageMs > 1000U) {
      return now;
    }
    return now - std::chrono::milliseconds(ageMs);
  }

} // namespace

Surface::Surface() { liveSurfaces().insert(this); }

Surface::~Surface() {
  liveSurfaces().erase(this);
  for (auto* list : activeDrains()) {
    std::ranges::replace(*list, this, nullptr);
  }
  cancelQueuedFrameWork();
  cancelQueuedRender();
  cancelQueuedStateCommit();
  m_invalidationToken.reset();
  setSceneRoot(nullptr);
  m_renderTarget.destroy();
}

bool Surface::traceEnabled() { return blurTraceEnabled(); }

void Surface::trace(std::string_view event) const { traceSurfaceEvent(*this, event); }

FrameStatsSink* Surface::frameStats(bool /*create*/) { return nullptr; }

bool Surface::isRunning() const noexcept { return m_running; }

void Surface::setResolutionScale(float scale) {
  if (scale == m_resolutionScale) {
    return;
  }
  m_resolutionScale = scale;
  if (m_configured) {
    m_renderTarget.setContentScale(effectiveBufferScale());
    resizeRenderTarget();
    requestRedraw();
  }
}

void Surface::setDebugName(std::string name) { m_debugName = std::move(name); }

void Surface::setOwner(std::source_location where) { m_ownerFile = where.file_name(); }

std::vector<SurfaceUse> Surface::uses() {
  std::unordered_map<std::string_view, SurfaceUse> byOwner;
  for (const auto& [file, frames] : framesByOwner()) {
    byOwner[file].frames = frames;
  }
  for (const Surface* surface : liveSurfaces()) {
    if (const RenderTarget& target = surface->m_renderTarget; target.isReady()) {
      SurfaceUse& use = byOwner[surface->m_ownerFile];
      ++use.drawable;
      use.bytes += std::size_t{4} * target.bufferWidth() * target.bufferHeight();
    }
  }
  std::vector<SurfaceUse> uses;
  uses.reserve(byOwner.size());
  for (auto& [file, use] : byOwner) {
    use.file = file;
    uses.push_back(use);
  }
  return uses;
}

float Surface::effectiveBufferScale() const noexcept {
  if (scalesByViewport()) {
    if (m_preferredScaleNumerator > 0) {
      return std::max(1.0F, static_cast<float>(m_preferredScaleNumerator) / 120.0F) * m_resolutionScale;
    }
    if (m_configuredScaleNumerator > 0) {
      return std::max(1.0F, static_cast<float>(m_configuredScaleNumerator) / 120.0F) * m_resolutionScale;
    }
    return static_cast<float>(std::max(1, m_bufferScale)) * m_resolutionScale;
  }
  return static_cast<float>(std::max(1, m_bufferScale));
}

void Surface::setConfiguredScaleNumerator(std::uint32_t numerator) noexcept {
  if (numerator == 0 || numerator == m_configuredScaleNumerator) {
    return;
  }
  m_configuredScaleNumerator = numerator;
  m_renderTarget.setContentScale(effectiveBufferScale());
}

void Surface::updateOutputScale(std::int32_t bufferScale, std::uint32_t configuredScaleNumerator) {
  const std::int32_t nextBufferScale = std::max(1, bufferScale);
  const std::uint32_t nextConfiguredScaleNumerator = std::max(1U, configuredScaleNumerator);
  if (nextBufferScale == m_bufferScale && nextConfiguredScaleNumerator == m_configuredScaleNumerator) {
    return;
  }

  const float previousScale = effectiveBufferScale();
  m_bufferScale = nextBufferScale;
  m_configuredScaleNumerator = nextConfiguredScaleNumerator;
  // A compositor that sends the scale itself does so only when it changes: a window that touches a second monitor and
  // comes back gets no new one.
  if (!scalesByViewport()) {
    m_preferredScaleNumerator = 0;
  }
  m_renderTarget.setContentScale(effectiveBufferScale());

  if (m_configured && std::abs(effectiveBufferScale() - previousScale) > 0.0001F) {
    onScaleChanged();
  }
}

std::uint32_t Surface::bufferWidthFor(std::uint32_t logicalWidth) const noexcept {
  return scaledExtent(logicalWidth, effectiveBufferScale());
}

std::uint32_t Surface::bufferHeightFor(std::uint32_t logicalHeight) const noexcept {
  return scaledExtent(logicalHeight, effectiveBufferScale());
}

void Surface::frameDone(std::uint32_t callbackMs) {
  float deltaMs = 0.0F;
  const auto now = std::chrono::steady_clock::now();
  if (m_lastFrameAt.has_value()) {
    deltaMs = std::chrono::duration<float, std::milli>(now - *m_lastFrameAt).count();
  }
  m_lastFrameAt = now;

  const bool activeAnimations = m_animationManager != nullptr && m_animationManager->hasActive();
  const bool runFrameTick = ticks() && (m_frameCallbackShouldTick || m_frameTickPending || activeAnimations);
  m_frameCallbackShouldTick = false;
  m_frameTickPending = m_frameTickPending && ticks();

  const bool invalidated =
      m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty());
  const bool hasPendingWork =
      runFrameTick || m_updateRequested || m_layoutRequested || m_placementRequested || m_redrawRequested || invalidated;
  if (hasPendingWork) {
    if (runFrameTick) {
      m_pendingFrameTime = frameTimeFromCallback(callbackMs);
    }
    queueFrameWork(runFrameTick, deltaMs);
  }

  // Keep this last: a derived callback may schedule teardown of its owning surface.
  onFrameCallbackDone();
}

void Surface::attachRenderTarget() {
  if (m_renderContext != nullptr) {
    m_renderTarget.create(createNativeWindow(), *m_renderContext);
    m_renderTarget.setContentScale(effectiveBufferScale());
  }
}

void Surface::reserve(std::uint32_t width, std::uint32_t height) {
  if (m_configured || !hasNativeSurface()) {
    return;
  }
  m_width = width;
  m_height = height;
  m_renderTarget.setContentScale(effectiveBufferScale());
  resizeRenderTarget();
}

void Surface::onConfigure(std::uint32_t width, std::uint32_t height) {
  if (width != m_width || height != m_height) {
    m_awaitsLanding = false;
  }
  m_width = width;
  m_height = height;
  m_configured = true;
  m_configureUncommitted = true;
  traceSurfaceEvent(*this, "configure");

  const float resizeMs = elapsedMs([this] {
    m_renderTarget.setContentScale(effectiveBufferScale());
    applyNativeScale();
    // A parked surface makes its target with the first frame that draws, not while the compositor slides it in.
    if (!parked() || m_renderTarget.isReady()) {
      resizeRenderTarget();
    }
  });
  logSlowSurfaceOperation(
      resizeMs, "surface configure resize took {:.1F}ms ({}, {}x{} logical)", resizeMs, static_cast<const void*>(this),
      m_width, m_height
  );

  if (m_configureCallback) {
    const float callbackMs = elapsedMs([this] { m_configureCallback(m_width, m_height); });
    logSlowSurfaceOperation(
        callbackMs, "surface configure callback took {:.1F}ms ({}, {}x{} logical)", callbackMs,
        static_cast<const void*>(this), m_width, m_height
    );
  }
  m_redrawRequested = true;
  queueFrameWork();
}

void Surface::onFrameCallbackDone() {}

void Surface::setConfigureCallback(ConfigureCallback callback) { m_configureCallback = std::move(callback); }

void Surface::setPrepareFrameCallback(PrepareFrameCallback callback) { m_prepareFrameCallback = std::move(callback); }

void Surface::setUpdateCallback(UpdateCallback callback) { m_updateCallback = std::move(callback); }

void Surface::setFrameTickCallback(FrameTickCallback callback, FrameTicks ticks) {
  m_frameTickCallback = std::move(callback);
  m_frameTicks = ticks;
}

void Surface::setScaleChangedCallback(ScaleChangedCallback callback) { m_scaleChangedCallback = std::move(callback); }

void Surface::setPresence(SurfacePresence presence) {
  if (presence == m_presence) {
    return;
  }
  m_presence = presence;
  if (ticks()) {
    // Animations and frame-tick widgets held while not shown resume with one tick.
    requestFrameTick();
  }
  if (m_presenceChangedCallback) {
    m_presenceChangedCallback(presence);
  }
}

void Surface::setGlassDensity(float density) {
  const bool first = !m_glassDensity.has_value();
  m_glassDensity = density;
  applyGlassDensity(first);
}

void Surface::setGlassBackdrop(GlassBackdrop backdrop) {
  if (backdrop == m_glassBackdrop) {
    return;
  }
  m_glassBackdrop = backdrop;
  applyGlassDensity(false);
}

void Surface::applyGlassDensity(bool instant) {
  std::optional<float> density;
  switch (m_glassBackdrop) {
  case GlassBackdrop::Compositor: density = m_glassDensity; break;
  case GlassBackdrop::Own: density = 0.0F; break;
  }
  if (m_sceneRoot == nullptr || !density.has_value()) {
    return;
  }
  // The setter holds only the root, the animation's owner: the root's destructor cancels it.
  Node* root = m_sceneRoot;
  // 1/32 steps: each step re-resolves every label and fill of the window.
  const auto lift = [root](float v) { root->setInkLift(std::round(std::clamp(v, 0.0F, 1.0F) * 32.0F) / 32.0F); };
  const float target = *density;
  if (instant || m_animationManager == nullptr || !root->inkLift().has_value()) {
    if (m_animationManager != nullptr) {
      m_animationManager->cancel(m_glassLiftAnimation);
    }
    m_glassLiftAnimation = 0;
    lift(target);
    return;
  }
  // Rulebook 7.4: a material change cross-fades on the fade spring.
  m_glassLiftAnimation = m_animationManager->drive(
      m_glassLiftAnimation, *root->inkLift(), target, Style::spring(Tokens::springFade), lift, {}, root
  );
}

void Surface::setSceneRoot(Node* root) {
  if (m_sceneRoot == root) {
    return;
  }
  clearInWindowGlass();
  if (m_sceneRoot != nullptr) {
    a11y::removeRoot(m_sceneRoot);
  }
  m_renderTarget.forgetPixels();
  m_sceneRoot = root;
  if (m_sceneRoot == nullptr) {
    return;
  }
  applyGlassDensity(true);
  a11y::addRoot(m_sceneRoot, [this] {
    if (!m_accessibleTitle.empty()) {
      return m_accessibleTitle;
    }
    // "layer:andromeda-launcher" -> "Launcher".
    std::string title = m_debugName.substr(m_debugName.find(':') + 1);
    if (constexpr std::string_view prefix = "andromeda-";
        title.starts_with(prefix)) {
      title.erase(0, prefix.size());
    }
    std::ranges::replace(title, '-', ' ');
    if (!title.empty()) {
      title[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(title[0])));
    }
    return title;
  });

  const std::weak_ptr<InvalidationToken> token = m_invalidationToken;
  m_sceneRoot->setInvalidationCallback([this, token](NodeInvalidation invalidation) {
    if (token.expired()) {
      return;
    }
    const UiPhase phase = currentUiPhase();
    if (m_inPrepareFrame || phase != UiPhase::Idle) {
      return;
    }

    if (invalidation == NodeInvalidation::Layout) {
      requestLayout();
    } else {
      requestRedraw();
    }
  });
}

void Surface::setRenderContext(RenderContext* ctx) {
  if (m_renderContext == ctx && (ctx == nullptr || !hasNativeSurface() || m_renderTarget.surfaceTarget() != nullptr)) {
    return;
  }

  m_renderContext = ctx;
  m_renderTarget.destroy();

  if (hasNativeSurface() && m_renderContext != nullptr) {
    m_renderTarget.create(createNativeWindow(), *m_renderContext);
    m_renderTarget.setContentScale(effectiveBufferScale());
    resizeRenderTarget();
  }
}

void Surface::setWallpaperMask(std::optional<WallpaperMaskDrawParams> mask) {
  if (m_wallpaperMask == mask) {
    return;
  }
  m_wallpaperMask = mask;
  requestRedraw();
}

void Surface::resizeRenderTarget() {
  if (m_renderContext == nullptr || m_width == 0 || m_height == 0) {
    return;
  }

  if (hasNativeSurface() && m_renderTarget.surfaceTarget() == nullptr) {
    m_renderTarget.create(createNativeWindow(), *m_renderContext);
  }

  const auto bufferWidth = bufferWidthFor(m_width);
  const auto bufferHeight = bufferHeightFor(m_height);

  m_renderTarget.setLogicalSize(m_width, m_height);
  if (m_renderTarget.bufferWidth() == bufferWidth
      && m_renderTarget.bufferHeight() == bufferHeight
      && m_renderTarget.isReady()) {
    return;
  }
  m_renderTarget.resize(bufferWidth, bufferHeight);
}

void Surface::setPreferredScaleNumerator(std::uint32_t numerator) {
  if (numerator == 0 || numerator == m_preferredScaleNumerator) {
    return;
  }

  m_preferredScaleNumerator = numerator;
  // Seed target scale before first configure so the first frame is sharp.
  m_renderTarget.setContentScale(effectiveBufferScale());
  if (!m_configured) {
    return;
  }

  onScaleChanged();
}

void Surface::onScaleChanged() {
  m_awaitsLanding = false;
  m_renderTarget.setContentScale(effectiveBufferScale());
  applyNativeScale();
  resizeRenderTarget();
  requestLayout();
  requestRedraw();
  if (m_scaleChangedCallback) {
    m_scaleChangedCallback(effectiveBufferScale());
  }
}

bool Surface::regionIntersectsBounds(const std::vector<InputRect>& rects, std::uint32_t width, std::uint32_t height) {
  if (width == 0 || height == 0) {
    return false;
  }
  return std::ranges::any_of(rects, [&](const auto& r) {
    const std::int64_t right = static_cast<std::int64_t>(r.x) + r.width;
    const std::int64_t bottom = static_cast<std::int64_t>(r.y) + r.height;
    return r.width > 0
        && r.height > 0
        && right > 0
        && bottom > 0
        && static_cast<std::int64_t>(r.x) < width
        && static_cast<std::int64_t>(r.y) < height;
  });
}

GlassCorners glassCorners(const CornerShapes& shapes, const Radii& radii, float maxRadius, bool flareAcross) {
  const auto corner = [maxRadius](CornerShape shape, float radius) {
    const float r = std::clamp(radius, 0.0F, std::max(0.0F, maxRadius));
    return shape == CornerShape::Concave ? -r : r;
  };
  return GlassCorners{
      .radii = Radii{corner(shapes.tl, radii.tl), corner(shapes.tr, radii.tr), corner(shapes.br, radii.br), corner(shapes.bl, radii.bl)},
      .flareAcross = flareAcross,
  };
}

std::vector<InputRect> Surface::glassRegion(std::span<const GlassCard> cards) {
  std::vector<InputRect> rects;
  for (const GlassCard& card : cards) {
    const GlassRect& r = card.rect;
    const int x = static_cast<int>(std::lround(r.x));
    const int y = static_cast<int>(std::lround(r.y));
    const int w = static_cast<int>(std::lround(r.width));
    const int h = static_cast<int>(std::lround(r.height));
    const float* radius = std::get_if<float>(&card.radius);
    std::vector<InputRect> strips;
    if (radius == nullptr) {
      strips = tessellateCorners(x, y, w, h, std::get<GlassCorners>(card.radius));
    } else if (card.rotation != 0.0F) {
      strips = tessellateRotatedRoundedRect(r.x + r.width * 0.5F, r.y + r.height * 0.5F, r.width, r.height, *radius, card.rotation);
    } else {
      strips = tessellateRoundedRect(x, y, w, h, *radius);
    }
    rects.insert(rects.end(), strips.begin(), strips.end());
  }
  return rects;
}

bool Surface::setGlassCards(std::span<const GlassCard> cards) {
  setBlurRegion(glassRegion(cards));
  return false;
}

std::vector<InputRect> Surface::tessellateRoundedRect(
    int x, int y, int w, int h, float tlRadius, float trRadius, float brRadius, float blRadius, int stripPx
) {
  std::vector<InputRect> out;
  if (w <= 0 || h <= 0) {
    return out;
  }

  stripPx = std::max(stripPx, 1);

  const float halfW = static_cast<float>(w) * 0.5F;
  const float halfH = static_cast<float>(h) * 0.5F;
  const float maxRadius = std::min(halfW, halfH);
  const auto clampR = [maxRadius](float r) {
    if (r < 0.0F)
      return 0.0F;
    return std::min(r, maxRadius);
  };
  const float tl = clampR(tlRadius);
  const float tr = clampR(trRadius);
  const float br = clampR(brRadius);
  const float bl = clampR(blRadius);

  const int topBand = static_cast<int>(std::ceil(std::max(tl, tr)));
  const int bottomBand = static_cast<int>(std::ceil(std::max(bl, br)));
  const int middleY = y + topBand;
  const int middleH = h - topBand - bottomBand;

  const auto inset = [](float r, float distFromCornerEdge) -> float {
    if (r <= 0.0F)
      return 0.0F;
    const float dy = r - distFromCornerEdge;
    if (dy <= 0.0F)
      return 0.0F;
    const float ry = std::sqrt(std::max(0.0F, r * r - dy * dy));
    return r - ry;
  };

  out.reserve(static_cast<std::size_t>((topBand + bottomBand) / stripPx + 2));

  // Top corner band: strips run from y..y+topBand, distFromTop grows downward.
  for (int row = 0; row < topBand; row += stripPx) {
    const int rowH = std::min(stripPx, topBand - row);
    // Use the strip's bottom edge for the inset sample so the polygon stays inside the curve.
    const auto sample = static_cast<float>(row + rowH);
    const float leftInset = inset(tl, sample);
    const float rightInset = inset(tr, sample);
    const int rx = x + static_cast<int>(std::ceil(leftInset));
    const int rw = w - static_cast<int>(std::ceil(leftInset)) - static_cast<int>(std::ceil(rightInset));
    if (rw > 0) {
      out.push_back({rx, y + row, rw, rowH});
    }
  }

  // Middle full-width band.
  if (middleH > 0) {
    out.push_back({x, middleY, w, middleH});
  }

  // Bottom corner band: distFromBottom shrinks as we move down.
  for (int row = 0; row < bottomBand; row += stripPx) {
    const int rowFromTop = row;
    const int rowH = std::min(stripPx, bottomBand - rowFromTop);
    // Sample at the strip's top edge (distance from bottom edge of the rect).
    const auto sample = static_cast<float>(bottomBand - rowFromTop);
    const float leftInset = inset(bl, sample);
    const float rightInset = inset(br, sample);
    const int rx = x + static_cast<int>(std::ceil(leftInset));
    const int rw = w - static_cast<int>(std::ceil(leftInset)) - static_cast<int>(std::ceil(rightInset));
    if (rw > 0) {
      out.push_back({rx, middleY + middleH + rowFromTop, rw, rowH});
    }
  }

  return out;
}

std::vector<InputRect> Surface::tessellateCorners(int x, int y, int w, int h, const GlassCorners& glass) {
  // Same flare axis rule as the compositor's flaredBox (layer_surface.cpp).
  const Radii& corners = glass.radii;
  const bool flareAcross = glass.flareAcross;
  RectInsets inset;
  const auto grow = [&](float radius, float sidePartner, float& horizontal, float& vertical) {
    if (radius >= 0.0F) {
      return;
    }
    float& side = (sidePartner < 0.0F) == flareAcross ? horizontal : vertical;
    side = std::max(side, -radius);
  };
  grow(corners.tl, corners.bl, inset.left, inset.top);
  grow(corners.tr, corners.br, inset.right, inset.top);
  grow(corners.br, corners.tr, inset.right, inset.bottom);
  grow(corners.bl, corners.tl, inset.left, inset.bottom);
  const auto shapeOf = [](float r) { return r < 0.0F ? CornerShape::Concave : CornerShape::Convex; };
  return tessellateShape(
      x, y, w, h, CornerShapes{shapeOf(corners.tl), shapeOf(corners.tr), shapeOf(corners.br), shapeOf(corners.bl)}, inset,
      Radii{std::abs(corners.tl), std::abs(corners.tr), std::abs(corners.br), std::abs(corners.bl)}
  );
}

std::vector<InputRect> Surface::tessellateShape(
    int x, int y, int w, int h, const CornerShapes& corners, const RectInsets& logicalInset, const Radii& radii,
    int stripPx
) {
  std::vector<InputRect> out;
  if (w <= 0 || h <= 0) {
    return out;
  }
  stripPx = std::max(stripPx, 1);

  // All-convex with no inset reduces to a plain rounded rect; take the cheap path
  // (corner bands + one middle rect) instead of walking every row. This is the
  // common case on per-frame blur updates.
  const bool anyConcave = corners.tl == CornerShape::Concave
      || corners.tr == CornerShape::Concave
      || corners.br == CornerShape::Concave
      || corners.bl == CornerShape::Concave;
  if (!anyConcave
      && logicalInset.left <= 0.0F
      && logicalInset.top <= 0.0F
      && logicalInset.right <= 0.0F
      && logicalInset.bottom <= 0.0F) {
    return tessellateRoundedRect(x, y, w, h, radii.tl, radii.tr, radii.br, radii.bl, stripPx);
  }

  // (x, y, w, h) is the body rect. Expand outward by logicalInset to obtain the
  // visual rect that hosts concave-corner bulges; the body sits inside it offset
  // by logicalInset.left / .top.
  const float insetL = std::max(0.0F, logicalInset.left);
  const float insetT = std::max(0.0F, logicalInset.top);
  const float insetR = std::max(0.0F, logicalInset.right);
  const float insetB = std::max(0.0F, logicalInset.bottom);
  const int visualX = x - static_cast<int>(std::lround(insetL));
  const int visualY = y - static_cast<int>(std::lround(insetT));
  const int visualW = w + static_cast<int>(std::lround(insetL)) + static_cast<int>(std::lround(insetR));
  const int visualH = h + static_cast<int>(std::lround(insetT)) + static_cast<int>(std::lround(insetB));

  const auto W = static_cast<float>(visualW);
  const auto H = static_cast<float>(visualH);
  const float bodyMinX = std::clamp(insetL, 0.0F, W);
  const float bodyMaxX = std::clamp(W - insetR, bodyMinX, W);
  const float bodyMinY = std::clamp(insetT, 0.0F, H);
  const float bodyMaxY = std::clamp(H - insetB, bodyMinY, H);
  const float bodyW = bodyMaxX - bodyMinX;
  const float bodyH = bodyMaxY - bodyMinY;
  const float maxR = std::max(0.0F, std::min(bodyW, bodyH) * 0.5F);
  const auto clampR = [maxR](float r) { return std::clamp(r, 0.0F, maxR); };
  const float rTl = clampR(radii.tl);
  const float rTr = clampR(radii.tr);
  const float rBr = clampR(radii.br);
  const float rBl = clampR(radii.bl);

  const auto extent = [](float r, float dy) -> float {
    if (r <= 0.0F) {
      return 0.0F;
    }
    const float d2 = r * r - dy * dy;
    return d2 > 0.0F ? std::sqrt(d2) : 0.0F;
  };

  // Per-row coverage of the shape as a set of [left, right] segments (clipped to
  // the visual rect), mirroring the rect shader. Rows in the top/bottom inset
  // strips (yf outside the body's vertical span) are covered only where a concave
  // corner bulge crosses the row; two concave corners on the same edge (e.g. a bar
  // with both inner corners concave) produce two disjoint segments with an empty
  // middle — so this returns a list, not a single span.
  const auto rowSegments = [&](float yf) -> std::vector<std::pair<float, float>> {
    std::vector<std::pair<float, float>> segs;
    const auto pushSeg = [&](float l, float r) {
      l = std::clamp(l, 0.0F, W);
      r = std::clamp(r, l, W);
      if (r > l) {
        segs.emplace_back(l, r);
      }
    };

    if (yf < bodyMinY) {
      const float dy = bodyMinY - yf;
      if (corners.tl == CornerShape::Concave && rTl > 0.0F && dy <= rTl) {
        const float chord = std::sqrt(std::max(0.0F, dy * (2.0F * rTl - dy)));
        pushSeg(bodyMinX, bodyMinX + rTl - chord);
      }
      if (corners.tr == CornerShape::Concave && rTr > 0.0F && dy <= rTr) {
        const float chord = std::sqrt(std::max(0.0F, dy * (2.0F * rTr - dy)));
        pushSeg(bodyMaxX - rTr + chord, bodyMaxX);
      }
      return segs;
    }
    if (yf > bodyMaxY) {
      const float dy = yf - bodyMaxY;
      if (corners.bl == CornerShape::Concave && rBl > 0.0F && dy <= rBl) {
        const float chord = std::sqrt(std::max(0.0F, dy * (2.0F * rBl - dy)));
        pushSeg(bodyMinX, bodyMinX + rBl - chord);
      }
      if (corners.br == CornerShape::Concave && rBr > 0.0F && dy <= rBr) {
        const float chord = std::sqrt(std::max(0.0F, dy * (2.0F * rBr - dy)));
        pushSeg(bodyMaxX - rBr + chord, bodyMaxX);
      }
      return segs;
    }

    // Body rows: the body fills the middle, so a single span (possibly widened by
    // concave corners reaching outward, or narrowed by convex rounding) is correct.
    float left = bodyMinX;
    float right = bodyMaxX;
    if (rTl > 0.0F && yf < bodyMinY + rTl) {
      const float sy = std::clamp(yf, bodyMinY, bodyMinY + rTl);
      const float e = extent(rTl, sy - (bodyMinY + rTl));
      if (corners.tl == CornerShape::Concave) {
        left = std::min(left, bodyMinX - rTl + e);
      } else {
        left = std::max(left, bodyMinX + rTl - e);
      }
    }
    if (rBl > 0.0F && yf > bodyMaxY - rBl) {
      const float sy = std::clamp(yf, bodyMaxY - rBl, bodyMaxY);
      const float e = extent(rBl, sy - (bodyMaxY - rBl));
      if (corners.bl == CornerShape::Concave) {
        left = std::min(left, bodyMinX - rBl + e);
      } else {
        left = std::max(left, bodyMinX + rBl - e);
      }
    }
    if (rTr > 0.0F && yf < bodyMinY + rTr) {
      const float sy = std::clamp(yf, bodyMinY, bodyMinY + rTr);
      const float e = extent(rTr, sy - (bodyMinY + rTr));
      if (corners.tr == CornerShape::Concave) {
        right = std::max(right, bodyMaxX + rTr - e);
      } else {
        right = std::min(right, bodyMaxX - rTr + e);
      }
    }
    if (rBr > 0.0F && yf > bodyMaxY - rBr) {
      const float sy = std::clamp(yf, bodyMaxY - rBr, bodyMaxY);
      const float e = extent(rBr, sy - (bodyMaxY - rBr));
      if (corners.br == CornerShape::Concave) {
        right = std::max(right, bodyMaxX + rBr - e);
      } else {
        right = std::min(right, bodyMaxX - rBr + e);
      }
    }
    pushSeg(left, right);
    return segs;
  };

  out.reserve(static_cast<std::size_t>(visualH / stripPx + 2));

  for (int row = 0; row < visualH; row += stripPx) {
    const int rowH = std::min(stripPx, visualH - row);
    // Conservative inside coverage = intersection of the segment sets at the
    // strip's top and bottom edges, so the polygon stays inside the actual shape
    // regardless of corner kind. Each set has at most two segments.
    const auto segsTop = rowSegments(static_cast<float>(row));
    const auto segsBot = rowSegments(static_cast<float>(row + rowH));
    for (const auto& a : segsTop) {
      for (const auto& b : segsBot) {
        const float left = std::max(a.first, b.first);
        const float right = std::min(a.second, b.second);
        const int rx = visualX + static_cast<int>(std::ceil(left));
        const int rRight = visualX + static_cast<int>(std::floor(right));
        const int rw = rRight - rx;
        if (rw <= 0) {
          continue;
        }
        const int ry = visualY + row;
        // Vertically merge with a matching strip from the previous row. With two
        // spike columns the match may not be the very last rect, so scan back over
        // the few rects that end at this row.
        bool merged = false;
        for (auto& rect : std::views::reverse(out)) {
          if (rect.y + rect.height < ry) {
            break;
          }
          if (rect.x == rx && rect.width == rw && rect.y + rect.height == ry) {
            rect.height += rowH;
            merged = true;
            break;
          }
        }
        if (!merged) {
          out.push_back({rx, ry, rw, rowH});
        }
      }
    }
  }

  return out;
}

std::vector<InputRect> Surface::tessellateRotatedRoundedRect(
    float centerX, float centerY, float width, float height, float radius, float rotationRad, int stripPx
) {
  constexpr float kRotationEpsilon = 0.001F;
  if (std::abs(rotationRad) < kRotationEpsilon) {
    const int ix = static_cast<int>(std::lround(centerX - width * 0.5F));
    const int iy = static_cast<int>(std::lround(centerY - height * 0.5F));
    const int iw = static_cast<int>(std::lround(width));
    const int ih = static_cast<int>(std::lround(height));
    return tessellateRoundedRect(ix, iy, iw, ih, radius, stripPx);
  }

  const float cosA = std::cos(rotationRad);
  const float sinA = std::sin(rotationRad);
  const float halfW = width * 0.5F;
  const float halfH = height * 0.5F;
  const float r = std::clamp(radius, 0.0F, std::min(halfW, halfH));

  const float aabbH = std::abs(width * sinA) + std::abs(height * cosA);
  const int aabbIH = static_cast<int>(std::ceil(aabbH));
  const float aabbTop = centerY - aabbH * 0.5F;

  stripPx = std::max(stripPx, 1);

  // Corner inset in local space: how far the rounded corner narrows the rect
  // at a given distance from the edge.
  const auto cornerInset = [](float cr, float distFromEdge) -> float {
    if (cr <= 0.0F || distFromEdge >= cr) {
      return 0.0F;
    }
    const float dy = cr - distFromEdge;
    return cr - std::sqrt(std::max(0.0F, cr * cr - dy * dy));
  };

  // For a given local-space Y (origin at rect center), compute the left and
  // right X extents of the rounded rect.
  const auto localExtents = [&](float ly) -> std::pair<float, float> {
    if (ly < -halfH || ly > halfH) {
      return {0.0F, 0.0F};
    }
    float left = -halfW;
    float right = halfW;
    const float distFromTop = ly + halfH;
    const float distFromBottom = halfH - ly;
    if (distFromTop < r) {
      const float inset = cornerInset(r, distFromTop);
      left += inset;
      right -= inset;
    }
    if (distFromBottom < r) {
      const float inset = cornerInset(r, distFromBottom);
      left += inset;
      right -= inset;
    }
    if (left >= right) {
      return {0.0F, 0.0F};
    }
    return {left, right};
  };

  std::vector<InputRect> out;
  out.reserve(static_cast<std::size_t>(aabbIH / stripPx + 2));

  for (int row = 0; row < aabbIH; row += stripPx) {
    const int rowH = std::min(stripPx, aabbIH - row);
    float globalMinX = std::numeric_limits<float>::max();
    float globalMaxX = std::numeric_limits<float>::lowest();
    bool anyHit = false;

    // Sample the strip at its top and bottom edges for a conservative bound.
    for (int edge = 0; edge <= 1; ++edge) {
      const float surfaceY = aabbTop + static_cast<float>(row + edge * rowH);
      const float dy = surfaceY - centerY;

      // Scan across the local-Y axis to find what range of local rows this
      // surface-Y touches. A horizontal surface-space line at surfaceY, when
      // inverse-rotated, becomes a line in local space. We need the min/max
      // surface-X of the rounded rect along that line.
      //
      // A point (lx, ly) in local space maps to surface-X = cx + lx*cos - ly*sin.
      // The surface scanline surfaceY corresponds to all (lx, ly) satisfying
      // cy + lx*sin + ly*cos = surfaceY, i.e. lx*sin + ly*cos = dy.
      // For each local ly: lx_on_line = (dy - ly*cos) / sin  (when sin != 0).
      // But lx must also be within the rounded rect's horizontal extent at ly.
      // The leftmost and rightmost surface-X values across all valid (lx,ly) give
      // the strip bounds.
      //
      // Sample the local-Y range that can produce this surface-Y.
      constexpr int kSamples = 32;
      for (int s = 0; s <= kSamples; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(kSamples);
        const float ly = -halfH + (2.0F * halfH) * t;
        const auto [localLeft, localRight] = localExtents(ly);
        if (localLeft >= localRight) {
          continue;
        }
        // lx_on_line = (dy - ly*cos) / sin, but we need the intersection of
        // the horizontal surface-Y line with the row ly in local space projected
        // onto the surface X axis. Surface X = cx + lx*cos - ly*sin.
        // Constraint: lx*sin + ly*cos = dy  =>  lx = (dy - ly*cos) / sin.
        // But when sin ≈ 0, surface-Y ≈ cy + ly*cos, so only ly ≈ dy/cos is
        // valid, and surface-X = cx + lx*cos for any lx in the local extent.
        float sxLeft, sxRight;
        if (std::abs(sinA) > 1e-6F) {
          const float lxOnLine = (dy - ly * cosA) / sinA;
          if (lxOnLine < localLeft - 0.5F || lxOnLine > localRight + 0.5F) {
            continue;
          }
          const float clampedLx = std::clamp(lxOnLine, localLeft, localRight);
          const float sx = centerX + clampedLx * cosA - ly * sinA;
          sxLeft = sx;
          sxRight = sx;
        } else {
          if (std::abs(ly * cosA - dy) > 1.0F) {
            continue;
          }
          sxLeft = centerX + localLeft * cosA - ly * sinA;
          sxRight = centerX + localRight * cosA - ly * sinA;
          if (sxLeft > sxRight) {
            std::swap(sxLeft, sxRight);
          }
        }
        globalMinX = std::min(globalMinX, sxLeft);
        globalMaxX = std::max(globalMaxX, sxRight);
        anyHit = true;
      }
    }

    if (!anyHit || globalMinX >= globalMaxX) {
      continue;
    }

    const int rx = static_cast<int>(std::floor(globalMinX));
    const int rRight = static_cast<int>(std::ceil(globalMaxX));
    const int rw = rRight - rx;
    const int ry = static_cast<int>(std::lround(aabbTop)) + row;
    if (rw <= 0) {
      continue;
    }

    if (!out.empty()) {
      auto& prev = out.back();
      if (prev.x == rx && prev.width == rw && prev.y + prev.height == ry) {
        prev.height += rowH;
        continue;
      }
    }
    out.push_back({rx, ry, rw, rowH});
  }

  return out;
}

void Surface::requestUpdate() {
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::RequestUpdate);
  m_updateRequested = true;
  m_layoutRequested = true;
  kickFrameLoop();
}

void Surface::discardPendingFrameCallback() {
  if (!frameCallbackPending()) {
    return;
  }

  // Carry the in-flight callback's tick intent to the replacement callback.
  // Queued frame work and pending update/layout/redraw state remain untouched.
  m_nextFrameCallbackShouldTick = m_nextFrameCallbackShouldTick || m_frameCallbackShouldTick;
  m_frameCallbackShouldTick = false;
  cancelFrameCallback();
}

void Surface::requestUpdateOnly() {
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::RequestUpdateOnly);
  m_updateRequested = true;
  kickFrameLoop();
}

void Surface::requestLayout() {
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::RequestLayout);
  m_layoutRequested = true;
  kickFrameLoop();
}

void Surface::requestPlacement() {
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::RequestPlacement);
  m_placementRequested = true;
  kickFrameLoop();
}

void Surface::requestRedraw() {
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::RequestRedraw);
  if (m_frameTickCallback != nullptr && m_frameTicks == FrameTicks::EveryRedraw) {
    m_nextFrameCallbackShouldTick = true;
  }
  m_redrawRequested = true;
  kickFrameLoop();
}

void Surface::requestFrameTick() {
  if (!m_running || !m_configured || !ticks()) {
    return;
  }

  float deltaMs = 0.0F;
  const auto now = std::chrono::steady_clock::now();
  if (m_lastFrameAt.has_value()) {
    deltaMs = std::chrono::duration<float, std::milli>(now - *m_lastFrameAt).count();
  }

  if (frameCallbackPending() || m_inFrameHandler || m_inPrepareFrame) {
    // Defer to handleFrameDone / the next drain, but keep the tick intent so
    // coalesced spectrum callbacks are not lost while a frame is in flight.
    m_frameTickPending = true;
    m_pendingFrameDeltaMs = deltaMs;
    return;
  }

  m_lastFrameAt = now;
  queueFrameWork(true, deltaMs);
}

bool Surface::redrawPending() const noexcept {
  const bool invalidated = m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty());
  return m_redrawRequested || invalidated || m_retryTimer.active();
}

void Surface::renderNow() {
  if (m_running && m_configured) {
    cancelQueuedFrameWork();
    cancelQueuedRender();
    preparePendingFrame();
    stepNewAnimations();
    render();
  }
}

void Surface::holdRender(bool held) {
  if (m_renderHeld == held) {
    return;
  }
  m_renderHeld = held;
  if (!held) {
    requestRedraw();
  }
}

void Surface::skipFirstFrameHold() {
  m_firstFrameHold = FirstFrameHold::Done;
  m_firstFrameTimer.stop();
}

namespace {
  bool subtreeHasPendingContent(const Node& node) {
    if (!node.visible()) {
      return false;
    }
    if (node.hasPendingContent()) {
      return true;
    }
    return std::ranges::any_of(node.children(), [](const auto& child) { return subtreeHasPendingContent(*child); });
  }
} // namespace

bool Surface::holdFirstFrame() {
  constexpr auto kPendingContentHold = std::chrono::milliseconds(50);
  if (m_firstFrameHold == FirstFrameHold::Done || m_sceneRoot == nullptr || !subtreeHasPendingContent(*m_sceneRoot)) {
    return false;
  }
  const auto now = std::chrono::steady_clock::now();
  if (m_firstFrameHold == FirstFrameHold::Waiting) {
    m_firstFrameHold = FirstFrameHold::Holding;
    m_firstFrameDeadline = now + kPendingContentHold;
    // A finished decode redraws on its own; the timer only ends the wait.
    m_firstFrameTimer.start(kPendingContentHold, [this] { requestRedraw(); });
  }
  return now < m_firstFrameDeadline;
}

void Surface::retryRender() {
  // The driver refused the frame or its target, as it does when memory is short; nothing else asks for it again.
  constexpr std::chrono::milliseconds kLongestRetryDelay{5000};
  m_retryTimer.start(m_retryDelay, [this] { requestRedraw(); });
  m_retryDelay = std::min(m_retryDelay * 2, kLongestRetryDelay);
}

void Surface::render() {
  if (m_awaitsLanding || (m_renderHeld && parked())) {
    // The acked configure still applies: it commits without a buffer, and the last frame stretches to the new size.
    if (hasNativeSurface() && std::exchange(m_configureUncommitted, false)) {
      commitNative();
    }
    return;
  }
  if (m_renderHeld || !hasNativeSurface() || m_renderContext == nullptr) {
    return;
  }
  if (!m_renderTarget.isReady() && !ensureRenderTargetReady()) {
    if (m_width > 0 && m_height > 0) {
      // A frame that waits for its target is not at rest.
      m_buffers = Buffers::Live;
      m_restTimer.stop();
      retryRender();
    }
    return;
  }
  if (holdFirstFrame()) {
    // Only a clean tree reports the image that arrives; the first frame paints all of it anyway.
    m_sceneRoot->clearDirty();
    return;
  }

  prepareNativeOverlay();
  const bool subsurfaceWaits = m_beforePresentCallback && m_beforePresentCallback();

  const auto now = std::chrono::steady_clock::now();
  const bool callbackInFlight = frameCallbackPending();
  if (callbackInFlight || needsFrameCallback(now)) {
    requestFrame();
  }
  FrameStatsSink* stats = frameStats(true);
  if (stats != nullptr) {
    stats->beginFrame(m_animationManager != nullptr && m_animationManager->hasActive());
  }
  traceSurfaceEvent(*this, "render-begin");
  bool presented = false;
  const float renderMs = elapsedMs([this, &presented] {
    presented =
        m_renderContext->renderScene(m_renderTarget, m_sceneRoot, m_wallpaperMask ? &*m_wallpaperMask : nullptr);
  });
  if (!presented && stats != nullptr) {
    stats->dropFrame();
  }
  const bool refused = !presented && m_renderTarget.pixelsForgotten();
  if (refused && !callbackInFlight) {
    // The retry timer draws the next frame: a surface that was never shown gets no done event.
    cancelFrameCallback();
  }
  // Taken after the scene drew: drawing can send protocol state (glass shapes) that this commit must carry.
  const bool mustCommit = takeUncommittedState() || subsurfaceWaits;
  // A present commits; else an acked configure still needs one: the buffer drawn before the configure arrived (a
  // tooltip's new text) would otherwise show at the old position until something else redraws.
  const bool configureUncommitted = std::exchange(m_configureUncommitted, false) && !presented;
  if (!presented && mustCommit) {
    // Nothing changed here, but a synchronized subsurface's new buffer or pending protocol state (a compositor
    // animation) applies only with this surface's commit (which also carries an acked configure).
    commitNative();
  } else if (!presented && frameCallbackPending()) {
    // Nothing changed: keep the current buffer. Commit the callback only when a tick needs it; otherwise the
    // compositor would run an output frame for nothing.
    const bool needsTick = ticks()
        && (m_frameCallbackShouldTick
            || m_frameTickPending
            || (m_animationManager != nullptr && m_animationManager->hasActive()));
    if (needsTick || callbackInFlight || configureUncommitted) {
      commitNative();
    } else {
      cancelFrameCallback();
    }
  } else if (configureUncommitted) {
    commitNative();
  }
  if (stats != nullptr) {
    stats->addCpu(renderMs);
    stats->endFrame();
  }
  if (presented || mustCommit) {
    m_lastCommitAt = now;
  }
  if (presented) {
    ++framesByOwner()[m_ownerFile];
    m_retryDelay = kFirstRetryDelay;
    m_retryTimer.stop();
    framePresented(now);
  } else if (refused) {
    retryRender();
  } else if (parked() && m_renderTarget.isReady() && !m_restTimer.active()) {
    // A wake that drew nothing parks again: its new target and what its owner took back go.
    m_restTimer.start(kRestDelay, [this] { rest(); });
  }
  if (presented && !m_presentedOnce) {
    m_presentedOnce = true;
    m_firstFrameHold = FirstFrameHold::Done;
    m_firstFrameTimer.stop();
    startup_metrics::recordSurfaceFirstFrame(surfaceTraceName(*this));
  }
  if ((presented || mustCommit) && m_presentedCallback) m_presentedCallback();
  if (presented && m_nextPresentCallback) {
    std::exchange(m_nextPresentCallback, {})();
  }
  traceSurfaceEvent(*this, "render-end");
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::Render, renderMs);
  logSlowSurfaceOperation(
      renderMs, "surface render took {:.1F}ms ({}, {}x{} logical, {}x{} buffer)", renderMs, surfaceTraceName(*this),
      m_width, m_height,
      m_renderTarget.bufferWidth(), m_renderTarget.bufferHeight()
  );

  if (m_sceneRoot != nullptr) {
    m_sceneRoot->clearDirty();
    if (textSizesReported() && (m_animationManager == nullptr || !m_animationManager->hasActive())) {
      reportTextSizes(*this, *m_sceneRoot, 1.0F);
    }
    if (cutContentReported() && (m_animationManager == nullptr || !m_animationManager->hasActive())) {
      reportCutContent(*this, *m_sceneRoot);
    }
  }
  if (const std::uint64_t generation = Node::accessibleGeneration(); generation != m_accessibleGeneration) {
    m_accessibleGeneration = generation;
    a11y::markDirty();
    if (m_sceneRoot != nullptr && accessibleGapsReported()) {
      reportAccessibleGaps(*this, *m_sceneRoot);
    }
  }
  m_redrawRequested = false;
  if (m_renderTarget.takeStaleSizeSwap()) {
    requestRedraw();
  }
}

bool Surface::needsFrameCallback(std::chrono::steady_clock::time_point now) const {
  // The callback paces the next frame, holds frames of an unseen surface and drives ticks. A lone update after a
  // quiet gap (a spinner, a caret blink, a clock) needs none: its done event would only wake the loop again.
  return !ticks() || m_nextFrameCallbackShouldTick || m_frameTickPending || wantsFrameDone()
      || (m_animationManager != nullptr && m_animationManager->hasActive())
      || (m_lastCommitAt.has_value() && now - *m_lastCommitAt < kFramePacingWindow);
}

void Surface::requestFrame() {
  if (frameCallbackPending()) {
    m_frameCallbackShouldTick = m_frameCallbackShouldTick || m_nextFrameCallbackShouldTick;
    m_nextFrameCallbackShouldTick = false;
    return;
  }

  const bool activeAnimations = m_animationManager != nullptr && m_animationManager->hasActive();
  m_frameCallbackShouldTick = ticks() && (m_nextFrameCallbackShouldTick || activeAnimations);
  m_nextFrameCallbackShouldTick = false;

  requestFrameCallback();
}

void Surface::releaseRenderState() {
  cancelQueuedFrameWork();
  cancelQueuedRender();
  cancelQueuedStateCommit();
  m_restTimer.stop();
  m_landedHiddenTimer.stop();
  m_buffers = Buffers::Live;
  m_awaitsLanding = false;
  m_lastPresentAt.reset();
  m_lastCommitAt.reset();
  m_renderTarget.destroy();
  m_running = false;
  m_configured = false;
}

void Surface::preparePendingFrame() {
  const bool callbackDue =
      m_prepareFrameCallback != nullptr && (m_updateRequested || m_layoutRequested || m_placementRequested);
  const bool localLayoutDue = m_sceneRoot != nullptr && m_sceneRoot->localLayoutPending();
  if (!callbackDue && !localLayoutDue) {
    return;
  }
  if (!ensureRenderTargetReady()) {
    return;
  }
  if (!callbackDue) {
    UiPhaseScope preparePhase(UiPhase::PrepareFrame);
    ScopedBoolFlag preparing{m_inPrepareFrame};
    m_sceneRoot->layoutLocalPending(m_renderTarget.renderer());
    return;
  }

  UiPhaseScope preparePhase(UiPhase::PrepareFrame);
  const bool needsUpdate = m_updateRequested;
  const bool needsLayout = m_layoutRequested;
  m_updateRequested = false;
  m_layoutRequested = false;
  m_placementRequested = false;
  ScopedBoolFlag preparing{m_inPrepareFrame};
  const float callbackMs =
      elapsedMs([this, needsUpdate, needsLayout] { m_prepareFrameCallback(needsUpdate, needsLayout); });
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::PrepareCallback, callbackMs);
  if (auto* stats = frameStats(false); stats != nullptr) {
    stats->addCpu(callbackMs);
  }
  logSlowSurfaceOperation(
      callbackMs, "surface prepareFrame callback took {:.1F}ms ({}, {}x{} logical)", callbackMs,
      static_cast<const void*>(this), m_width, m_height
  );
  // After the update and any root layout, which already laid out the nodes it reached.
  if (m_sceneRoot != nullptr && m_sceneRoot->localLayoutPending()) {
    m_sceneRoot->layoutLocalPending(m_renderTarget.renderer());
  }
  if ((needsLayout || !needsUpdate) && m_sceneRoot != nullptr) {
    m_sceneRoot->clearLayoutDirty();
  }
}

void Surface::kickFrameLoop() {
  if (!m_running
      || !m_configured
      || frameCallbackPending()
      || m_inFrameHandler
      || m_inPrepareFrame
      || m_frameWorkQueued) {
    return;
  }

  // Anchor the animation clock at "now" instead of clearing it. On the next
  // handleFrameDone, deltaMs is computed against this anchor, so animations
  // that start while the surface was idle get a real first-tick deltaMs
  // instead of zero (which would waste the first tick at t=0).
  m_lastFrameAt = std::chrono::steady_clock::now();

  if (m_updateRequested || m_layoutRequested || m_placementRequested) {
    queueFrameWork();
    return;
  }

  queueRenderIfNeeded();
}

void Surface::queueFrameWork(bool runFrameTick, float deltaMs) {
  if (runFrameTick) {
    m_frameTickPending = true;
    m_pendingFrameDeltaMs = deltaMs;
  }
  if (m_frameWorkQueued) {
    return;
  }
  m_frameWorkQueued = true;
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::QueueFrameWork);
  pendingFrameWorkQueue().push_back(this);
}

void Surface::cancelQueuedFrameWork() {
  if (!m_frameWorkQueued) {
    return;
  }
  auto& queue = pendingFrameWorkQueue();
  std::erase(queue, this);
  m_frameWorkQueued = false;
  m_frameTickPending = false;
  m_pendingFrameDeltaMs = 0.0F;
  m_pendingFrameTime.reset();
}

void Surface::processQueuedFrameWork() {
  m_frameWorkQueued = false;
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::ProcessFrameWork);
  if (!hasNativeSurface() || !m_configured) {
    m_frameTickPending = false;
    m_pendingFrameDeltaMs = 0.0F;
    m_pendingFrameTime.reset();
    return;
  }

  const bool runFrameTick = m_frameTickPending;
  const float deltaMs = m_pendingFrameDeltaMs;
  const auto frameTime = m_pendingFrameTime.value_or(std::chrono::steady_clock::now());
  m_frameTickPending = false;
  m_pendingFrameDeltaMs = 0.0F;
  m_pendingFrameTime.reset();

  if (runFrameTick) {
    ScopedBoolFlag frameHandler{m_inFrameHandler};

    if (m_animationManager != nullptr) {
      const float tickMs = elapsedMs([this, frameTime] { m_animationManager->tickAt(frameTime); });
      recordSurfaceProfileEvent(*this, SurfaceProfileEvent::AnimationTick, tickMs);
      if (auto* stats = frameStats(false); stats != nullptr) {
        stats->addCpu(tickMs);
      }
      logSlowSurfaceOperation(
          tickMs, "surface animation tick took {:.1F}ms ({}, {}x{} logical)", tickMs, static_cast<const void*>(this),
          m_width, m_height
      );
    }

    // Frame-tick callbacks make the surface's render target current and do GL
    // work. Skip them until the target is ready; on wlroots compositors the
    // surface can be configured a frame before its EGL surface exists.
    if (m_frameTickCallback && ensureRenderTargetReady()) {
      const float callbackMs = elapsedMs([this, deltaMs] { m_frameTickCallback(deltaMs); });
      recordSurfaceProfileEvent(*this, SurfaceProfileEvent::FrameTick, callbackMs);
      if (auto* stats = frameStats(false); stats != nullptr) {
        stats->addCpu(callbackMs);
      }
      logSlowSurfaceOperation(
          callbackMs, "surface frame tick callback took {:.1F}ms ({}, {}x{} logical)", callbackMs,
          static_cast<const void*>(this), m_width, m_height
      );
    }

    if (m_updateCallback) {
      const float updateMs = elapsedMs([this] { m_updateCallback(); });
      recordSurfaceProfileEvent(*this, SurfaceProfileEvent::UpdateCallback, updateMs);
      if (auto* stats = frameStats(false); stats != nullptr) {
        stats->addCpu(updateMs);
      }
      logSlowSurfaceOperation(
          updateMs, "surface update callback took {:.1F}ms ({}, {}x{} logical)", updateMs,
          static_cast<const void*>(this), m_width, m_height
      );
    }
  }

  preparePendingFrame();
  queueRenderIfNeeded();
  // Frame loop stops here when idle. Restarted by requestRedraw().
}

void Surface::queueRenderIfNeeded() {
  const bool invalidated = m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty());
  const bool animating = m_animationManager != nullptr && m_animationManager->hasActive();
  if (m_redrawRequested || invalidated) {
    queueRender();
  } else if (animating && ticks()) {
    if (auto* stats = frameStats(false); stats != nullptr) {
      stats->idleTick();
    }
    continueAnimationFrameLoop();
  }
}

void Surface::continueAnimationFrameLoop() {
  if (!hasNativeSurface() || frameCallbackPending()) {
    return;
  }

  // A frame callback becomes active on commit. With no changed pixels, commit
  // only the callback state and retain the current buffer instead of repainting it.
  requestFrame();
  if (frameCallbackPending()) {
    commitNative();
  }
}

void Surface::queueRender() {
  if (m_renderQueued) {
    return;
  }
  m_renderQueued = true;
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::QueueRender);
  pendingRenderQueue().push_back(this);
}

void Surface::cancelQueuedRender() {
  if (!m_renderQueued) {
    return;
  }
  auto& queue = pendingRenderQueue();
  std::erase(queue, this);
  m_renderQueued = false;
}

void Surface::renderQueuedFrame() {
  if (m_configured && std::exchange(m_eventsBeforeFirstRender, false)) {
    // Still queued, so the loop polls without waiting: it reads what arrived during the preparation, then renders.
    preparePendingFrame();
    pendingRenderQueue().push_back(this);
    return;
  }
  m_renderQueued = false;
  recordSurfaceProfileEvent(*this, SurfaceProfileEvent::ProcessQueuedRender);
  if (!hasNativeSurface() || !m_configured) {
    return;
  }

  preparePendingFrame();
  stepNewAnimations();
  const bool invalidated = m_sceneRoot != nullptr && (m_sceneRoot->paintDirty() || m_sceneRoot->layoutDirty());
  if (m_redrawRequested || invalidated) {
    render();
  }
}

void Surface::stepNewAnimations() {
  if (m_animationManager == nullptr) {
    return;
  }
  {
    // The setters ask for a redraw; this frame is it.
    ScopedBoolFlag preparing{m_inPrepareFrame};
    m_animationManager->stepNew(std::chrono::steady_clock::now());
  }
  preparePendingFrame();
}

void Surface::queueStateCommit() {
  if (m_stateCommitQueued) {
    return;
  }
  m_stateCommitQueued = true;
  pendingStateCommitQueue().push_back(this);
}

void Surface::cancelQueuedStateCommit() {
  if (!m_stateCommitQueued) {
    return;
  }
  std::erase(pendingStateCommitQueue(), this);
  m_stateCommitQueued = false;
}

void Surface::commitQueuedState() {
  m_stateCommitQueued = false;
  // Before the first configure the state stays pending: the first frame's commit carries it.
  if (hasNativeSurface() && m_configured && takeUncommittedState()) {
    commitNative();
  }
}

void Surface::setSuspended(bool suspended) {
  m_suspended = suspended;
  // A full rest delay from here, so a quick switch back finds the buffers.
  if (suspended && m_lastPresentAt.has_value() && (m_buffers == Buffers::Live || m_buffers == Buffers::Spare)) {
    m_restTimer.start(kRestDelay, [this] { rest(); });
  }
}

void Surface::setFocused(bool focused) {
  m_focused = focused;
  if (!focused && m_buffers == Buffers::Spare) {
    m_restTimer.start(kRestDelay, [this] { rest(); });
  }
}

void Surface::setMoving(bool moving) {
  if (!moving) {
    land();
  } else if (parked()) {
    m_awaitsLanding = true;
  }
}

void Surface::land() {
  if (!std::exchange(m_awaitsLanding, false)) {
    return;
  }
  if (m_presence == SurfacePresence::Shown) {
    requestRedraw();
    return;
  }
  // The slide turned back. Only a capture keeps a hidden window from being suspended, and it needs the frame that the
  // slide held back.
  m_landedHiddenTimer.start(kSuspendGrace, [this] {
    if (!m_suspended) {
      requestRedraw();
    }
  });
}

void Surface::framePresented(std::chrono::steady_clock::time_point at) {
  m_lastPresentAt = at;
  if (m_buffers == Buffers::Spare || m_buffers == Buffers::Waking) {
    m_buffers = Buffers::Waking;
    m_restTimer.start(kSpareDelay, [this] { rest(); });
  } else {
    m_buffers = Buffers::Live;
    if (!m_restTimer.active()) {
      m_restTimer.start(kRestDelay, [this] { rest(); });
    }
  }
}

void Surface::rest() {
  const auto rested = std::chrono::steady_clock::now() - *m_lastPresentAt;
  switch (m_buffers) {
  case Buffers::Waking:
    drawSpare();
    m_buffers = Buffers::Live;
    m_restTimer.start(kRestDelay, [this] { rest(); });
    break;
  case Buffers::Live:
  case Buffers::Spare:
    if (rested < kRestDelay) {
      m_restTimer.start(std::chrono::ceil<std::chrono::milliseconds>(kRestDelay - rested), [this] { rest(); });
    } else if (m_focused && !m_suspended) {
      keepSpare();
    } else {
      park();
    }
    break;
  case Buffers::Parked:
    park();
    break;
  }
}

void Surface::keepSpare() {
  m_buffers = Buffers::Spare;
  // The one on screen and the spare: a window that saw only a few updates has no more than these.
  if (m_renderTarget.newBuffers() > 2 && m_renderContext != nullptr) {
    m_renderTarget.releaseBuffers();
    m_renderContext->forgetLastTarget();
    if (!ensureRenderTargetReady()) {
      m_buffers = Buffers::Live;
      m_renderTarget.forgetPixels();
      retryRender();
      return;
    }
  }
  drawSpare();
}

void Surface::drawSpare() {
  if (m_renderContext != nullptr && m_sceneRoot != nullptr && m_renderTarget.isReady()) {
    m_renderContext->drawSpare(m_renderTarget, *m_sceneRoot, m_wallpaperMask ? &*m_wallpaperMask : nullptr);
  }
}

void Surface::park() {
  // The compositor keeps showing the committed frame, so its pixels stay valid: only damage draws again, and a new
  // target's buffers have no age, so that frame repaints everything.
  m_buffers = Buffers::Parked;
  m_renderTarget.releaseBuffers();
  if (m_parkedCallback) {
    m_parkedCallback();
  }
  if (m_renderContext != nullptr) {
    m_renderContext->forgetLastTarget();
  }
}

bool Surface::ensureRenderTargetReady() {
  if (m_renderContext == nullptr) {
    return true;
  }
  if (!hasNativeSurface() || m_width == 0 || m_height == 0 || !m_renderContext->ensureGl()) {
    return false;
  }

  resizeRenderTarget();
  return m_renderTarget.isReady();
}

bool Surface::hasPendingRenders() { return !pendingRenderQueue().empty() || !pendingStateCommitQueue().empty(); }

bool Surface::hasPendingFrameWork() { return !pendingFrameWorkQueue().empty(); }

SurfaceIdleProfileSnapshot Surface::takeIdleProfileSnapshot(bool reset) {
  SurfaceIdleProfileSnapshot snapshot;
  if (!idleProfileEnabled()) {
    return snapshot;
  }

  auto& state = surfaceProfileState();
  snapshot.total = state.total;
  snapshot.surfaces.reserve(state.surfaces.size());
  for (const auto& [surface, entry] : state.surfaces) {
    (void)surface;
    snapshot.surfaces.push_back(entry);
  }

  if (reset) {
    state = SurfaceProfileState{};
  }
  return snapshot;
}

void Surface::drainPendingFrameWork() {
  drainQueue(pendingFrameWorkQueue(), [](Surface& surface) {
    if (surface.m_frameWorkQueued) {
      surface.processQueuedFrameWork();
    }
  });
}

void Surface::drainPendingRenders() {
  drainQueue(pendingRenderQueue(), [](Surface& surface) {
    if (surface.m_renderQueued) {
      surface.renderQueuedFrame();
    }
  });
  // After the renders: a frame's commit already carried its surface's state, and a present callback may queue more.
  drainQueue(pendingStateCommitQueue(), [](Surface& surface) {
    if (surface.m_stateCommitQueued) {
      surface.commitQueuedState();
    }
  });
}
