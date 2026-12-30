#include "shell/large_text/large_text.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/ui_phase.h"
#include "platform/surface.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "shell/large_text/large_text_place.h"
#include "tokens/large_text.h"
#include "tokens/popover.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <unistd.h>

LargeText::LargeText(
    ShellWaylandConnection& wayland, ConfigService& config, RenderContext& context, AccessibilityBus& bus
)
    : m_wayland(wayland), m_config(config), m_context(context), m_reader(bus) {}

LargeText::~LargeText() { destroyCard(); }

void LargeText::setEnabled(sdbus::IConnection& sessionBus, bool enabled) {
  if (enabled == m_enabled) {
    return;
  }
  m_enabled = enabled;
  m_reader.setEnabled(sessionBus, enabled);
  if (!enabled) {
    destroyCard();
  }
}

void LargeText::setPointerSize(std::string_view value) {
  // An unreported setting keeps the size already known.
  std::from_chars(value.data(), value.data() + value.size(), m_pointerSize);
}

void LargeText::show(const ShellWaylandConnection::LargeTextRequest& request) {
  m_reader.cancel();
  if (!m_enabled) {
    m_wayland.answerLargeText(request.serial, false);
    return;
  }
  if (request.pid == static_cast<std::uint32_t>(::getpid())) {
    // Our own surfaces are read in place, at the pointer the toolkit knows.
    const Surface* under = m_wayland.hasPointerPosition() ? m_wayland.pointerSurface() : nullptr;
    const Node* root = under != nullptr ? under->sceneRoot() : nullptr;
    answer(
        request,
        root != nullptr ? pointedInScene(
                              *root, static_cast<float>(m_wayland.lastPointerX()),
                              static_cast<float>(m_wayland.lastPointerY())
                          )
                        : PointedText{}
    );
    return;
  }
  m_reader.ask(request.pid, request.title, request.x, request.y, [this, request](const PointedText& found) {
    answer(request, found);
  });
}

void LargeText::end() {
  m_reader.cancel();
  destroyCard();
}

void LargeText::answer(const ShellWaylandConnection::LargeTextRequest& request, const PointedText& found) {
  bool shown = false;
  switch (found.kind) {
  case PointedText::Kind::Text:
    shown = showCard(request, found.text);
    if (!shown) {
      destroyCard();
    }
    break;
  case PointedText::Kind::Secret:
    // Shown with no card: the compositor must not enlarge the picture either.
    destroyCard();
    shown = true;
    break;
  case PointedText::Kind::Unknown:
    destroyCard();
    break;
  }
  m_wayland.answerLargeText(request.serial, shown);
}

bool LargeText::showCard(const ShellWaylandConnection::LargeTextRequest& request, const std::string& text) {
  const WaylandOutput* output = nullptr;
  for (const auto& candidate : m_wayland.outputs()) {
    if (candidate.connectorName == request.output && candidate.done && candidate.hasUsableGeometry()) {
      output = &candidate;
      break;
    }
  }
  if (output == nullptr) {
    return false;
  }
  const float s = std::max(0.1F, accessibilitySettings(m_config.config()).uiScale);
  const auto gap = [this, s](float offset) {
    return largeTextGap(offset * s, m_pointerSize, Tokens::componentLargeTextPointer);
  };
  const int edge = static_cast<int>(std::lround(Tokens::spaceChromeGap * s));
  const int outputWidth = output->effectiveLogicalWidth();
  const int outputHeight = output->effectiveLogicalHeight();
  m_padX = std::round(Tokens::componentLargeTextPaddingX * s);
  m_padY = std::round(Tokens::componentLargeTextPaddingY * s);
  m_radius = Style::scaledRadius(Tokens::componentPopoverRadius, s);
  const float textWidth =
      std::min(std::round(Tokens::componentLargeTextWidth * s), static_cast<float>(outputWidth - 2 * edge))
      - 2.0F * m_padX;
  if (textWidth <= 0.0F) {
    return false;
  }
  if (m_root == nullptr) {
    m_root = ui::node({});
    m_root->addChild(ui::box({.out = &m_card}));
    m_root->addChild(ui::label({
        .out = &m_label,
        .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = static_cast<int>(Tokens::componentLargeTextLines),
    }));
  }
  m_card->setRadius(m_radius);
  m_label->setFontSize(Tokens::typeDisplay.size * s);
  m_label->setMaxWidth(textWidth);
  m_label->setText(text);
  m_label->setSpans(std::make_shared<const TextSpans>(TextSpans{
      {.first = 0, .last = static_cast<std::uint32_t>(text.size()), .lineHeight = Tokens::typeDisplay.line * s}
  }));
  {
    ScaledRenderer renderer(m_context, output->configuredScale());
    UiPhaseScope phase(UiPhase::Layout);
    m_label->measure(renderer);
  }
  const int width = static_cast<int>(std::ceil(m_label->width() + 2.0F * m_padX));
  const int height = static_cast<int>(std::ceil(m_label->height() + 2.0F * m_padY));
  const LargeTextSpot spot = placeLargeText(
      request.outputX, request.outputY, width, height, outputWidth, outputHeight,
      gap(Tokens::componentLargeTextOffsetX), gap(Tokens::componentLargeTextOffsetY), edge
  );
  const auto surfaceWidth = static_cast<std::uint32_t>(width);
  const auto surfaceHeight = static_cast<std::uint32_t>(height);
  if (m_surface != nullptr && m_output == output->output) {
    m_surface->setMargins(spot.y, 0, 0, spot.x);
    m_surface->requestSize(surfaceWidth, surfaceHeight);
    m_surface->requestLayout();
    return true;
  }
  if (m_surface != nullptr) {
    m_surface->setSceneRoot(nullptr);
    m_glass.reset();
    m_surface.reset();
  }
  m_output = output->output;
  m_surface = std::make_unique<LayerSurface>(
      m_wayland,
      LayerSurfaceConfig{
          .nameSpace = "andromeda-large-text",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
          .width = surfaceWidth,
          .height = surfaceHeight,
          .exclusiveZone = -1,
          .marginTop = spot.y,
          .marginLeft = spot.x,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = surfaceWidth,
          .defaultHeight = surfaceHeight,
          .prewarmBlur = true,
          .opening = OpeningGlass{.role = glass::Role::Menu, .rect = {0, 0, width, height}},
      }
  );
  m_surface->setClickThrough(true);
  m_surface->setRenderContext(&m_context);
  m_surface->setAnimationManager(&m_animations);
  m_surface->setConfigureCallback([this](auto, auto) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool) { prepare(); });
  m_surface->setClosedCallback([this] {
    DeferredCall::callLaterIfAlive(m_alive, [this] { destroyCard(); });
  });
  if (!m_surface->initialize(output->output)) {
    return false;
  }
  return true;
}

void LargeText::prepare() {
  const auto width = static_cast<float>(m_surface->width());
  const auto height = static_cast<float>(m_surface->height());
  if (width <= 0.0F || height <= 0.0F || m_root == nullptr) {
    return;
  }
  m_context.makeCurrent(m_surface->renderTarget());
  Renderer& renderer = m_surface->renderTarget().renderer();
  UiPhaseScope phase(UiPhase::Layout);
  if (m_surface->sceneRoot() != m_root.get()) {
    m_root->setAnimationManager(&m_animations);
    m_surface->setSceneRoot(m_root.get());
  }
  m_root->setSize(width, height);
  m_card->setPosition(0.0F, 0.0F);
  m_card->setSize(width, height);
  m_label->measure(renderer);
  m_label->setPosition(m_padX, m_padY);
  const InputRect bounds{0, 0, static_cast<int>(width), static_cast<int>(height)};
  const glass::Material material = Style::islandGlass();
  const bool tint = m_surface->setGlassCard(GlassCard{
      .rect = GlassRect::from(bounds),
      .radius = m_radius,
      .material = material,
      .node = m_card,
      .role = glass::Role::Menu,
      .shadow = true,
      .inkRoot = m_root.get(),
  });
  m_card->setFill(tint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
  m_glass.apply(*m_surface, GlassSurface::Kind::Shape);
}

void LargeText::destroyCard() {
  m_alive = std::make_shared<int>(0);
  if (m_surface != nullptr) {
    m_surface->setSceneRoot(nullptr);
  }
  m_animations.cancelAll();
  m_glass.reset();
  m_surface.reset();
  m_root.reset();
  m_card = nullptr;
  m_label = nullptr;
  m_output = nullptr;
}
