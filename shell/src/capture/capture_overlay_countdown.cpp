#include "capture/capture_overlay_countdown.h"

#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "tokens/capture.h"
#include "ui/builders.h"
#include "ui/controls/countdown_ring.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace capture {
  namespace {

    constexpr Logger kLog("capture-countdown");
    constexpr auto kSecond = std::chrono::milliseconds(1000);
    // A screen that is off presents nothing: the picture is then taken without waiting for it.
    constexpr auto kPresentLimit = std::chrono::milliseconds(250);

  } // namespace

  CaptureCountdown::CaptureCountdown(
      WaylandConnection& wayland, RenderContext& renderContext, wl_output* output, std::uint8_t seconds, float uiScale,
      BottomTaken bottomTaken, Callbacks callbacks
  )
      : m_wayland(wayland), m_renderContext(renderContext), m_callbacks(std::move(callbacks)), m_seconds(seconds),
        m_left(seconds), m_uiScale(uiScale), m_bottomTaken(std::move(bottomTaken)) {
    createSurface(output);
    m_timer.startRepeating(kSecond, [this] { tick(); });
  }

  CaptureCountdown::~CaptureCountdown() {
    m_input.setSceneRoot(nullptr);
    m_animations.cancelAll();
  }

  std::int32_t CaptureCountdown::bottomMargin() const {
    const float taken = m_bottomTaken ? m_bottomTaken(m_output) : 0.0F;
    return static_cast<std::int32_t>(std::lround(barBottom(taken, m_uiScale)));
  }

  void CaptureCountdown::createSurface(wl_output* output) {
    m_output = output;
    const auto side = static_cast<std::uint32_t>(Tokens::componentCaptureCountdown * m_uiScale);
    m_surface = std::make_unique<LayerSurface>(
        m_wayland,
        LayerSurfaceConfig{
            .nameSpace = "andromeda-screenshot-countdown",
            .layer = LayerShellLayer::Overlay,
            .anchor = LayerShellAnchor::Bottom,
            .width = side,
            .height = side,
            .exclusiveZone = -1,
            .marginBottom = bottomMargin(),
            // It takes the keys when it appears, for Escape, and lets go when the user works elsewhere.
            .keyboard = LayerShellKeyboard::OnDemand,
            .defaultWidth = side,
            .defaultHeight = side,
        }
    );
    m_surface->setRenderContext(&m_renderContext);
    m_surface->setAnimationManager(&m_animations);
    m_surface->setAccessibleTitle(i18n::tr("capture.timer"));
    m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
    m_surface->setPrepareFrameCallback([this](bool, bool) { prepare(); });
    if (!m_surface->initialize(output)) {
      kLog.warn("no countdown surface; the timer runs without it");
    }
  }

  void CaptureCountdown::prepare() {
    const auto width = static_cast<float>(m_surface->width());
    const auto height = static_cast<float>(m_surface->height());
    if (width <= 0.0F || height <= 0.0F || !m_renderContext.makeCurrent(m_surface->renderTarget())) {
      return;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    const float s = m_uiScale;
    if (m_root == nullptr) {
      m_root = ui::node({.width = width, .height = height});
      auto area = ui::inputArea({
          .cursorShape = CursorShape::Pointer,
          .focusable = true,
          .width = width,
          .height = height,
      });
      area->setOnClick([this](const InputArea::PointerData&) { cancel(); });
      auto ring = std::make_unique<CountdownRing>();
      const float size = Tokens::componentCaptureCountdownRing * s;
      ring->setRingSize(size);
      ring->setThickness(Tokens::componentCaptureCountdownStroke * s);
      ring->setFontSize(Tokens::componentCaptureCountdownText * s);
      // The number has the ring's colour, and it is read on glass.
      ring->setColor(colorSpecFromRole(ColorRole::Label1));
      ring->setPosition((width - size) * 0.5F, (height - size) * 0.5F);
      m_ring = static_cast<CountdownRing*>(area->addChild(std::move(ring)));
      m_root->addChild(std::move(area));
      m_input.setSceneRoot(m_root.get());
      m_input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
        m_wayland.setCursorShape(serial, std::to_underlying(shape));
      });
      m_surface->setSceneRoot(m_root.get());
    }
    m_ring->setSeconds(m_left);
    m_ring->setProgress(static_cast<float>(m_left) / static_cast<float>(std::max<std::uint8_t>(1, m_seconds)));
    m_ring->layout(m_surface->renderTarget().renderer());
    m_root->setAccessible({
        .role = AccessibleRole::Button,
        .name = i18n::tr("capture.stop-timer", "seconds", std::to_string(m_left)),
        .actionName = "press",
    });
    if (m_left > 0) {
      const glass::Material material = Style::islandGlass();
      (void)m_surface->setGlassCard(GlassCard{
          .rect = {0.0F, 0.0F, width, height},
          .radius = std::min(width, height) * 0.5F,
          .material = material,
          .node = m_root.get(),
          .role = glass::Role::Panel,
          .shadow = true,
          .inkRoot = m_root.get(),
      });
    }
  }

  void CaptureCountdown::tick() {
    if (m_done) {
      return;
    }
    // The dock may have come or gone over the live screen since the last second.
    m_surface->setMargins(0, 0, bottomMargin(), 0);
    if (m_left > 1) {
      --m_left;
      m_surface->requestLayout();
      return;
    }
    m_done = true;
    m_left = 0;
    m_timer.stop();
    // Once, from whichever of the two comes first.
    const auto finish = [this] {
      if (!std::exchange(m_reported, true)) {
        m_timer.stop();
        DeferredCall::callLaterIfAlive(m_alive, [answer = m_callbacks.done] { answer(); });
      }
    };
    if (m_root == nullptr) {
      finish();
      return;
    }
    // Off the screen first: a fade of the closing surface must not be in the picture.
    m_root->setVisible(false);
    (void)m_surface->setGlassCards({});
    m_surface->callOnNextPresent(finish);
    m_surface->requestRedraw();
    m_timer.start(kPresentLimit, finish);
  }

  void CaptureCountdown::cancel() {
    if (m_done) {
      return;
    }
    m_done = true;
    m_timer.stop();
    DeferredCall::callLaterIfAlive(m_alive, [answer = m_callbacks.cancel] { answer(); });
  }

  bool CaptureCountdown::ownsSurface(const wl_surface* surface) const noexcept {
    return surface != nullptr && m_surface != nullptr && m_surface->wlSurface() == surface;
  }

  bool CaptureCountdown::onPointerEvent(const PointerEvent& event) {
    if (m_surface == nullptr || event.surface != m_surface.get()) {
      return false;
    }
    const auto sx = static_cast<float>(event.sx);
    const auto sy = static_cast<float>(event.sy);
    switch (event.type) {
    case PointerEvent::Type::Enter:
      m_input.pointerEnter(sx, sy, event.serial);
      break;
    case PointerEvent::Type::Leave:
      m_input.pointerLeave();
      break;
    case PointerEvent::Type::Motion:
      m_input.pointerMotion(sx, sy, event.serial);
      break;
    case PointerEvent::Type::Button:
      (void)m_input.pointerButton(sx, sy, event.button, event.pressed, event.serial, event.time, event.touch);
      break;
    case PointerEvent::Type::Axis:
      break;
    }
    return true;
  }

  bool CaptureCountdown::onKeyboardEvent(const KeyboardEvent& event) {
    if (!event.pressed || !KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers)) {
      return false;
    }
    cancel();
    return true;
  }

  void CaptureCountdown::onOutputChange() {
    const auto& outputs = m_wayland.outputs();
    if (outputs.empty()) {
      return;
    }
    if (std::ranges::any_of(outputs, [this](const auto& output) { return output.output == m_output; })) {
      m_surface->setMargins(0, 0, bottomMargin(), 0);
      return;
    }
    m_input.setSceneRoot(nullptr);
    m_animations.cancelAll();
    m_surface.reset();
    m_root.reset();
    m_ring = nullptr;
    createSurface(outputs.front().output);
  }

} // namespace capture
