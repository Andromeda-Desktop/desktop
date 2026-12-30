#include "shell/osd/toast_overlay.h"

#include "cli/schema_msg.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include <utility>
#include "core/ui_phase.h"
#include "ipc/ipc_service.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "tokens/button.h"
#include "tokens/toast.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

  using Property = DskSurfaceClient::Property;
  constexpr double kScaleFrom = 0.92;

  [[nodiscard]] DskSurfaceClient::Value scalar(double v) { return {v, 0.0, 0.0, 0.0}; }

} // namespace

std::unique_ptr<Button> makeUndoButton(Button** out, float scale, std::function<void()> onClick) {
  Button::ButtonPalette palette = Button::defaultPalette(ButtonVariant::Ghost);
  for (auto* state : {&palette.normal, &palette.hover, &palette.pressed}) {
    state->label = colorSpecFromRole(ColorRole::AccentText);
  }
  return ui::button({
      .out = out,
      .text = i18n::tr("osd.toast.undo"),
      .fontSize = Tokens::typeBody.size * scale,
      .controlHeight = Tokens::componentButtonHeightS * scale,
      .customPalette = palette,
      .minWidth = Tokens::componentButtonMinWidthS * scale,
      .paddingH = Tokens::componentButtonInsetS * scale,
      .radius = Tokens::componentButtonHeightS * 0.5F * scale,
      .onClick = std::move(onClick),
  });
}

ToastOverlay::~ToastOverlay() {
  m_alive.reset();
  destroySurface();
}

void ToastOverlay::initialize(
    WaylandConnection& wayland, CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext
) {
  m_wayland = &wayland;
  m_platform = &platform;
  m_config = config;
  m_renderContext = renderContext;
}

void ToastOverlay::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::toastShow, [this](const std::string& args) -> std::string {
    std::string text = StringUtils::trim(args);
    if (text.empty()) {
      return "error: toast-show requires <text>\n";
    }
    show(std::move(text));
    return "ok\n";
  });
}

float ToastOverlay::uiScale() const {
  return m_config != nullptr ? std::max(0.1F, accessibilitySettings(m_config->config()).uiScale) : 1.0F;
}

bool ToastOverlay::undo(Receipt receipt) {
  if (!m_undo || receipt != m_receipt || m_phase != Phase::Shown) return false;
  auto action = std::exchange(m_undo, {});
  startHide();
  action();
  return true;
}

bool ToastOverlay::onPointerEvent(const PointerEvent& event) {
  if (!m_surface || m_root == nullptr || event.nativeSurface != m_surface->wlSurface()) return false;
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_inputDispatcher.pointerEnter(x, y, event.serial);
    break;
  case PointerEvent::Type::Leave:
    m_inputDispatcher.pointerLeave();
    break;
  case PointerEvent::Type::Motion:
    m_inputDispatcher.pointerMotion(x, y, 0);
    break;
  case PointerEvent::Type::Button:
    m_inputDispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    break;
  case PointerEvent::Type::Axis:
    break;
  }
  if (m_root->paintDirty() || m_root->layoutDirty()) {
    m_surface->requestRedraw();
  }
  return true;
}

ToastOverlay::Receipt ToastOverlay::show(std::string text, std::function<void()> undo) {
  return present(std::move(text), false, std::move(undo));
}

ToastOverlay::Receipt ToastOverlay::showProblem(std::string text) { return present(std::move(text), true, {}); }

ToastOverlay::Receipt ToastOverlay::present(std::string text, bool problem, std::function<void()> undo) {
  if (m_wayland == nullptr || m_renderContext == nullptr) {
    return 0;
  }
  m_text = std::move(text);
  m_problem = problem;
  m_textChanged = true;
  switch (m_phase) {
  case Phase::Hidden:
    createSurface();
    if (m_surface == nullptr) {
      return 0;
    }
    break;
  case Phase::Hiding:
    // The fade-out retargets to 1; the compositor keeps the current opacity as the start.
    m_glass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, scalar(1.0));
    break;
  case Phase::Shown:
    break;
  }
  m_surface->setInputRegion({});
  m_undo = std::move(undo);
  m_phase = Phase::Shown;
  m_surface->requestLayout();
  m_timeout.start(std::chrono::milliseconds(m_undo ? Tokens::componentToastUndoTimeoutMs : Tokens::componentToastTimeoutMs), [this] { startHide(); });
  return ++m_receipt;
}

void ToastOverlay::startHide() {
  if (m_phase != Phase::Shown) {
    return;
  }
  m_undo = {};
  m_surface->setInputRegion({});
  m_phase = Phase::Hiding;
  const bool animated = m_glass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffectsFast, scalar(0.0), [this](auto reason) {
    if (reason != DskSurfaceClient::EndReason::Finished) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_phase == Phase::Hiding) {
        destroySurface();
      }
    });
  });
  if (!animated) {
    destroySurface();
  }
}

void ToastOverlay::createSurface() {
  wl_output* output = m_platform != nullptr ? m_platform->preferredInteractiveOutput() : nullptr;
  if (output == nullptr) {
    for (const auto& o : m_wayland->outputs()) {
      if (o.done && o.output != nullptr && o.hasUsableGeometry()) {
        output = o.output;
        break;
      }
    }
  }
  if (output == nullptr) {
    return;
  }
  const float s = uiScale();
  const auto height = static_cast<std::uint32_t>(std::ceil(Tokens::componentToastHeight * s));
  auto config = LayerSurfaceConfig{
      .nameSpace = "andromeda-toast",
      .layer = LayerShellLayer::Overlay,
      .anchor = LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
      .width = 0,
      .height = height,
      // -1: the margin counts from the output edge, not from the dock's exclusive zone.
      .exclusiveZone = -1,
      .marginBottom = static_cast<std::int32_t>(std::round(Tokens::componentToastBottom * s)),
      .keyboard = LayerShellKeyboard::None,
      .defaultHeight = height,
      .prewarmBlur = true,
  };
  m_surface = std::make_unique<LayerSurface>(*m_wayland, std::move(config));
  m_surface->setRenderContext(m_renderContext);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool) { prepareFrame(); });
  // The compositor closes the toast with its output; the next show() must create a new one.
  m_surface->setClosedCallback([this] { destroySurface(); });
  m_surface->setAnimationManager(&m_animations);
  if (!m_surface->initialize(output)) {
    m_surface.reset();
    return;
  }
  m_surface->setInputRegion({});
}

void ToastOverlay::destroySurface() {
  m_timeout.stop();
  m_animations.cancelAll();
  m_glassConn = {};
  m_glass.reset();
  m_surface.reset();
  m_inputDispatcher.setSceneRoot(nullptr);
  m_root.reset();
  m_capsule = nullptr;
  m_action = nullptr;
  m_undo = {};
  m_label = nullptr;
  m_glyph = nullptr;
  m_phase = Phase::Hidden;
}

void ToastOverlay::prepareFrame() {
  if (m_surface == nullptr || m_renderContext == nullptr) {
    return;
  }
  const auto width = static_cast<float>(m_surface->width());
  const auto height = static_cast<float>(m_surface->height());
  if (width <= 0.0F || height <= 0.0F) {
    return;
  }
  m_renderContext->makeCurrent(m_surface->renderTarget());
  Renderer& renderer = m_surface->renderTarget().renderer();
  UiPhaseScope layoutPhase(UiPhase::Layout);
  const float s = uiScale();
  const bool first = m_root == nullptr;
  if (first) {
    m_root = ui::node({});
    Flex* row = nullptr;
    m_root->addChild(ui::row({
        .out = &row,
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP8 * s,
        .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
        .radius = height * 0.5F,
        .height = height,
    }));
    row->setPadding(0.0F, Tokens::spaceP16 * s, 0.0F, Tokens::spaceP12 * s);
    m_glassConn = bindIslandTone(m_root, [this] { m_surface->requestLayout(); });
    row->addChild(ui::glyph({
        .out = &m_glyph,
        .glyphSize = Tokens::sizeSymbol * s,
        .color = colorSpecFromRole(ColorRole::Label1),
    }));
    row->addChild(ui::label({
        .out = &m_label,
        .fontSize = Tokens::typeBody.size * s,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxWidth = width - 2.0F * Tokens::spaceP16 * s - Tokens::sizeSymbol * s,
        .maxLines = 1,
    }));
    row->addChild(makeUndoButton(&m_action, s, [this] {
      // An undo without a fade frees this button.
      DeferredCall::callLaterIfAlive(m_alive, [this, receipt = m_receipt] { undo(receipt); });
    }));
    m_capsule = row;
    m_surface->setSceneRoot(m_root.get());
    m_root->setAnimationManager(&m_animations);
    m_inputDispatcher.setSceneRoot(m_root.get());
    m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
      m_wayland->setCursorShape(serial, std::to_underlying(shape));
    });
  }
  m_root->setSize(width, height);
  auto* row = static_cast<Flex*>(m_capsule);
  if (m_textChanged) {
    m_action->setVisible(static_cast<bool>(m_undo));
    const float start = Tokens::spaceP12 * s;
    const float end = (m_undo ? (Tokens::componentToastHeight - Tokens::componentButtonHeightS) * 0.5F : Tokens::spaceP16) * s;
    row->setPadding(0.0F, end, 0.0F, start);
    const float gap = Tokens::spaceP8 * s;
    const float action = m_undo ? static_cast<Node*>(m_action)->measure(renderer, {}).width + gap : 0.0F;
    m_label->setMaxWidth(std::max(1.0F, width - start - Tokens::sizeSymbol * s - gap - action - end));
    m_label->setText(m_text);
    m_glyph->setGlyph(m_problem ? "alert-triangle" : "check");
    m_textChanged = false;
  }
  row->layout(renderer);
  m_action->updateInputArea();
  const float x = std::round((width - row->width()) * 0.5F);
  row->setPosition(x, 0.0F);
  if (m_undo) {
    const float pad = Tokens::spaceP8 * s;
    m_surface->setInputRegion({InputRect{static_cast<int>(x + m_action->x() - pad), 0,
                                         static_cast<int>(m_action->width() + pad * 2), static_cast<int>(height)}});
    m_inputDispatcher.syncPointerHover();
  }
  const glass::Material material = Style::islandGlass();
  const bool compositorTint = m_surface->setGlassCard(GlassCard{
      .rect = GlassRect::from({static_cast<int>(x), 0, static_cast<int>(std::ceil(row->width())), static_cast<int>(height)}),
      .radius = height * 0.5F,
      .material = material,
      .node = row,
      .role = glass::Role::Notice,
      .shadow = true,
      .inkRoot = row,
  });
  row->setFill(compositorTint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
  m_glass.apply(*m_surface, GlassSurface::Kind::Shape);
  if (first) {
    m_glass.set(Property::Scale, scalar(kScaleFrom));
    m_glass.set(Property::Opacity, scalar(0.0));
    m_glass.animate(Property::Scale, DskSurfaceClient::Curve::SpringOpen, scalar(1.0));
    m_glass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, scalar(1.0));
  }
}
