#include "shell/captions/captions_panel.h"

#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/input_codes.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "shell/captions/captions_places.h"
#include "tokens/captions.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>
#include <wayland-client.h>

namespace {
  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;

  CaptionsSize step(CaptionsSize size, int by) {
    const int next = std::clamp(
        static_cast<int>(size) + by, static_cast<int>(CaptionsSize::Small), static_cast<int>(CaptionsSize::Large)
    );
    return static_cast<CaptionsSize>(next);
  }
} // namespace

CaptionsPanel::CaptionsPanel(
    CompositorPlatform& platform, ShellWaylandConnection& wayland, ConfigService& config, RenderContext& context,
    LiveCaptions& captions, Hooks hooks
)
    : m_platform(platform), m_wayland(wayland), m_config(config), m_context(context), m_captions(captions),
      m_hooks(std::move(hooks)) {}

CaptionsPanel::~CaptionsPanel() { destroy(); }

CaptionsPanel::Metrics CaptionsPanel::metrics(const Shape& shape) {
  const float s = shape.scale;
  float font = Tokens::componentCaptionsMedium;
  float line = Tokens::componentCaptionsMediumLine;
  std::size_t lines = 2;
  switch (shape.size) {
  case CaptionsSize::Small:
    font = Tokens::componentCaptionsSmall;
    line = Tokens::componentCaptionsSmallLine;
    break;
  case CaptionsSize::Medium:
    break;
  case CaptionsSize::Large:
    font = Tokens::componentCaptionsLarge;
    line = Tokens::componentCaptionsLargeLine;
    lines = 3;
    break;
  }
  const float padY = std::round(Tokens::componentCaptionsPaddingY * s);
  const float button = std::round(Tokens::componentCaptionsHeader * s);
  const float header = button + std::round(Tokens::spaceP8 * s);
  const float room = static_cast<float>(shape.outputWidth) - 2.0F * Tokens::spaceP16;
  return {
      .width = std::min(std::round(Tokens::componentCaptionsWidth * s), room),
      .height = header + padY * 2.0F +static_cast<float>(lines) * std::round(line * s),
      .padX = std::round(Tokens::componentCaptionsPaddingX * s),
      .padY = padY,
      .header = header,
      .button = button,
      .font = font * s,
      .line = std::round(line * s),
      .lines = lines,
  };
}

CaptionsPanel::Shape CaptionsPanel::shapeFor(const WaylandOutput& output) const {
  const float scale = std::max(0.1F, accessibilitySettings(m_config.config()).uiScale);
  return {
      .scale = scale,
      .size = accessibilitySettings(m_config.config()).captionsSize,
      .outputWidth = output.effectiveLogicalWidth(),
      .outputHeight = output.effectiveLogicalHeight(),
      .dock = m_hooks.dockReserves(output.output),
      .radius = Style::scaledRadius(Tokens::componentCaptionsRadius, scale),
  };
}

// The output the panel is on while it stays, else the one the user works on.
const WaylandOutput* CaptionsPanel::targetOutput() const {
  wl_output* preferred = m_output != nullptr ? nullptr : m_platform.preferredInteractiveOutput();
  const WaylandOutput* first = nullptr;
  for (const auto& out : m_wayland.outputs()) {
    if (!out.output || !out.done || !out.hasUsableGeometry()) {
      continue;
    }
    if (out.output == m_output || out.output == preferred) {
      return &out;
    }
    if (first == nullptr) {
      first = &out;
    }
  }
  return first;
}

float CaptionsPanel::measure(std::string_view text) const {
  if (!m_surface) {
    return 0.0F;
  }
  const float font = metrics(m_shape).font;
  return m_surface->renderTarget()
      .renderer()
      .measureText(
          text, font,
          TextFont{
              .weight = static_cast<FontWeight>(Tokens::componentCaptionsWeight),
              .tracking = dynamicTracking(font),
          }
      )
      .width;
}

void CaptionsPanel::sync() {
  switch (m_captions.state()) {
  case LiveCaptions::State::Off:
  case LiveCaptions::State::NeedsLanguage:
  case LiveCaptions::State::Waiting:
    close();
    return;
  case LiveCaptions::State::Starting:
  case LiveCaptions::State::Listening:
    break;
  }
  const WaylandOutput* output = targetOutput();
  if (output == nullptr) {
    destroy();
    return;
  }
  const Shape shape = shapeFor(*output);
  if (m_surface && !m_closing && output->output == m_output && shape == m_shape) {
    showInCaptures(accessibilitySettings(m_config.config()).captionsInScreenshots);
    fade(m_captions.faded());
    m_surface->requestLayout();
    return;
  }
  destroy();
  create(*output, shape);
}

void CaptionsPanel::create(const WaylandOutput& output, const Shape& shape) {
  m_output = output.output;
  m_outputName = output.connectorName;
  m_shape = shape;
  const Metrics m = metrics(shape);
  const auto width = static_cast<std::uint32_t>(m.width);
  const auto height = static_cast<std::uint32_t>(m.height);
  const int maxLeft = std::max(0, shape.outputWidth - static_cast<int>(width));
  const int maxBottom = std::max(0, shape.outputHeight - static_cast<int>(height));
  int left = maxLeft / 2;
  int bottom = static_cast<int>(std::lround(
      (shape.dock ? Tokens::componentCaptionsDockGap : Tokens::componentCaptionsEdge) * shape.scale
  ));
  if (const auto stored = captions_places::read(storedPlaces(), m_outputName); stored.has_value()) {
    left = stored->left;
    bottom = stored->bottom;
  }
  m_left = m_wantLeft = m_shownLeft = std::clamp(left, 0, maxLeft);
  m_bottom = m_wantBottom = m_shownBottom = std::clamp(bottom, 0, maxBottom);
  m_surface = std::make_unique<LayerSurface>(
      m_wayland,
      LayerSurfaceConfig{
          .nameSpace = "andromeda-captions",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Bottom | LayerShellAnchor::Left,
          .width = width,
          .height = height,
          .marginBottom = m_bottom,
          .marginLeft = m_left,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = width,
          .defaultHeight = height,
          .prewarmBlur = true,
      }
  );
  m_inCaptures = true;
  m_surface->setRenderContext(&m_context);
  m_surface->setAnimationManager(&m_motion);
  m_surface->setConfigureCallback([this](auto, auto) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool) { prepare(); });
  m_surface->setClosedCallback([this] {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      destroy();
      m_output = nullptr;
      sync();
    });
  });
  if (!m_surface->initialize(output.output)) {
    destroy();
    return;
  }
  showInCaptures(accessibilitySettings(m_config.config()).captionsInScreenshots);
}

void CaptionsPanel::showInCaptures(bool shown) {
  if (m_inCaptures != shown) {
    m_inCaptures = shown;
    m_surface->setShownInCaptures(shown);
  }
}

void CaptionsPanel::destroy() {
  m_alive = std::make_shared<int>(0);
  if (m_moveSync != nullptr) {
    wl_callback_destroy(m_moveSync);
    m_moveSync = nullptr;
  }
  if (m_surface) {
    m_surface->setSceneRoot(nullptr);
  }
  m_motion.cancelAll();
  m_input.setSceneRoot(nullptr);
  m_root.reset();
  m_card = nullptr;
  m_glyph = nullptr;
  m_language = nullptr;
  m_source = m_smaller = m_larger = m_close = nullptr;
  m_rows = {};
  m_glass.reset();
  m_surface.reset();
  m_hovered = m_pressed = m_moved = m_faded = m_closing = false;
}

void CaptionsPanel::close() {
  if (!m_surface) {
    m_output = nullptr;
    return;
  }
  if (m_closing) {
    return;
  }
  m_closing = true;
  m_surface->setInputRegion({});
  m_input.pointerLeave();
  const auto done = [this, alive = std::weak_ptr(m_alive)] {
    if (!alive.expired()) {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        destroy();
        m_output = nullptr;
      });
    }
  };
  if (!m_glass.animate(Property::Opacity, Curve::SpringClose, {}, [done](auto) { done(); })) {
    done();
    return;
  }
  wl_surface_commit(m_surface->wlSurface());
}

// Silence takes the panel away until something is heard again.
void CaptionsPanel::fade(bool faded) {
  if (faded == m_faded || !m_root) {
    return;
  }
  m_faded = faded;
  if (faded) {
    m_hovered = m_pressed = false;
    m_input.pointerLeave();
    m_surface->setInputRegion({});
  }
  m_glass.animate(Property::Opacity, Curve::SpringEffects, {faded ? 0.0 : 1.0});
  wl_surface_commit(m_surface->wlSurface());
}

void CaptionsPanel::build() {
  const Metrics m = metrics(m_shape);
  const float s = m_shape.scale;
  m_root = ui::node({});
  m_root->addChild(ui::box({.out = &m_card, .radius = m_shape.radius}));
  m_root->addChild(ui::glyph({
      .out = &m_glyph,
      .glyph = std::string("badge-cc"),
      .glyphSize = Tokens::sizeSymbol * s,
      .color = colorSpecFromRole(ColorRole::Label2),
  }));
  m_root->addChild(ui::label({
      .out = &m_language,
      .fontSize = Tokens::typeFootnote.size * s,
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 1,
  }));
  const auto button = [&](Button** out, std::function<void()> pressed) {
    m_root->addChild(ui::button({
        .out = out,
        .fontSize = Tokens::typeFootnote.size * s,
        .glyphSize = Tokens::sizeSymbol * s,
        .controlHeight = m.button,
        .variant = ButtonVariant::Ghost,
        .paddingH = Tokens::spaceP8 * s,
        .gap = Tokens::spaceP4 * s,
        .radius = m.button * 0.5F,
        .height = m.button,
        // The press may rebuild or remove the panel.
        .onClick = [this, pressed = std::move(pressed)] { DeferredCall::callLaterIfAlive(m_alive, pressed); },
    }));
  };
  button(&m_source, [this] {
    const bool computer = accessibilitySettings(m_config.config()).captionsSource == CaptionsSource::Computer;
    m_hooks.setSource(computer ? CaptionsSource::Microphone : CaptionsSource::Computer);
  });
  button(&m_smaller, [this] { m_hooks.setSize(step(m_shape.size, -1)); });
  button(&m_larger, [this] { m_hooks.setSize(step(m_shape.size, 1)); });
  button(&m_close, [this] { m_hooks.close(); });
  m_smaller->setText("A−");
  m_larger->setText("A+");
  m_close->setGlyph("close");
  m_close->accessibleState().name = i18n::tr("common.actions.close");
  for (Row& row : m_rows) {
    for (const auto& [out, role] : {std::pair{&row.final, ColorRole::Label2}, std::pair{&row.running, ColorRole::Label1}}) {
      m_root->addChild(ui::label({
          .out = out,
          .fontSize = m.font,
          .fontWeight = static_cast<FontWeight>(Tokens::componentCaptionsWeight),
          .color = colorSpecFromRole(role),
          .maxLines = 1,
      }));
      (*out)->setLineHeight(m.line);
    }
  }
  m_surface->setSceneRoot(m_root.get());
  m_root->setAnimationManager(&m_motion);
  m_input.setSceneRoot(m_root.get());
  m_input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland.setCursorShape(serial, std::to_underlying(shape));
  });
  m_captions.setWrap(
      m.width - 2.0F * m.padX, [this](std::string_view text) { return measure(text); }, m.lines
  );
}

void CaptionsPanel::prepare() {
  const auto w = static_cast<float>(m_surface->width());
  const auto h = static_cast<float>(m_surface->height());
  if (w <= 0.0F || h <= 0.0F) {
    return;
  }
  m_context.makeCurrent(m_surface->renderTarget());
  auto& renderer = m_surface->renderTarget().renderer();
  UiPhaseScope phase(UiPhase::Layout);
  const bool first = !m_root;
  if (first) {
    build();
  }
  const Metrics m = metrics(m_shape);
  m_root->setSize(w, h);
  const float top = m_hovered ? 0.0F : m.header;
  m_card->setPosition(0.0F, top);
  m_card->setSize(w, h - top);

  for (Node* node : {static_cast<Node*>(m_glyph), static_cast<Node*>(m_language), static_cast<Node*>(m_source),
                     static_cast<Node*>(m_smaller), static_cast<Node*>(m_larger), static_cast<Node*>(m_close)}) {
    node->setVisible(m_hovered);
  }
  if (m_hovered) {
    const bool computer = accessibilitySettings(m_config.config()).captionsSource == CaptionsSource::Computer;
    const auto source = computer ? "captions.source.computer" : "captions.source.microphone";
    m_source->setGlyph(computer ? "volume" : "microphone");
    m_source->setText(i18n::tr(source));
    m_language->setText(m_hooks.language());
    const float middle = m.padY + m.button * 0.5F;
    const auto place = [&renderer, middle](Node* node, float x) {
      const LayoutSize size = node->measure(renderer, {});
      node->arrange(renderer, {.x = x, .y = std::round(middle - size.height * 0.5F), .width = size.width, .height = size.height});
      return size.width;
    };
    float x = m.padX;
    x += place(m_glyph, x) + std::round(Tokens::spaceP8 * m_shape.scale);
    place(m_language, x);
    float right = w - m.padX;
    for (Button* button : {m_close, m_larger, m_smaller, m_source}) {
      right -= button->measure(renderer, {}).width;
      place(button, right);
      right -= std::round(Tokens::spaceP4 * m_shape.scale);
    }
  }

  const auto& lines = m_captions.lines();
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    Row& row = m_rows[i];
    const bool used = i < m.lines && i < lines.size();
    const bool waiting = i == 0 && lines.empty();
    const std::string final = used ? lines[i].final : waiting ? i18n::tr("captions.listening") : std::string();
    const std::string running = used ? lines[i].running : std::string();
    const float y = m.header + m.padY + static_cast<float>(i) * m.line;
    row.final->setVisible(!final.empty());
    row.final->setText(final);
    row.running->setVisible(!running.empty());
    row.running->setText(running);
    const float finalWidth = final.empty() ? 0.0F : measure(final);
    row.final->measure(renderer);
    row.final->setPosition(m.padX, y);
    row.running->measure(renderer);
    row.running->setPosition(m.padX + finalWidth, y);
  }

  const InputRect bounds{0, static_cast<int>(top), static_cast<int>(w), static_cast<int>(h - top)};
  m_surface->setInputRegion(m_faded ? std::vector<InputRect>{} : std::vector<InputRect>{bounds});
  const auto material = Style::islandGlass();
  const bool tint = m_surface->setGlassCard(GlassCard{
      .rect = GlassRect::from(bounds),
      .radius = m_shape.radius,
      .material = material,
      .node = m_card,
      .role = glass::Role::Notice,
      .shadow = true,
      .inkRoot = m_root.get()
  });
  m_card->setFill(tint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
  m_glass.apply(*m_surface, GlassSurface::Kind::Shape);
  m_input.syncPointerHover();
  if (first) {
    m_glass.set(Property::Opacity, {});
    m_glass.animate(Property::Opacity, Curve::SpringEffects, {1.0});
    fade(m_captions.faded());
  }
}

void CaptionsPanel::moveTo(int left, int bottom) {
  m_wantLeft = left;
  m_wantBottom = bottom;
  if (m_moveSync != nullptr || !m_surface || (left == m_left && bottom == m_bottom)) {
    return;
  }
  m_left = left;
  m_bottom = bottom;
  m_surface->setMargins(0, 0, m_bottom, m_left);
  static constexpr wl_callback_listener kListener{.done = &CaptionsPanel::moveSynced};
  m_moveSync = wl_display_sync(m_wayland.display());
  if (m_moveSync != nullptr && wl_callback_add_listener(m_moveSync, &kListener, this) != 0) {
    wl_callback_destroy(m_moveSync);
    m_moveSync = nullptr;
  }
  if (m_moveSync == nullptr) {
    m_shownLeft = m_left;
    m_shownBottom = m_bottom;
  }
}

void CaptionsPanel::moveSynced(void* data, wl_callback* callback, std::uint32_t) {
  auto* panel = static_cast<CaptionsPanel*>(data);
  wl_callback_destroy(callback);
  panel->m_moveSync = nullptr;
  panel->m_shownLeft = panel->m_left;
  panel->m_shownBottom = panel->m_bottom;
  panel->moveTo(panel->m_wantLeft, panel->m_wantBottom);
}

void CaptionsPanel::savePlace() {
  m_config.setStateString(
      captions_places::kStateOwner, captions_places::kStateKey,
      captions_places::with(storedPlaces(), m_outputName, {.left = m_wantLeft, .bottom = m_wantBottom})
  );
}

std::string CaptionsPanel::storedPlaces() const {
  return m_config.stateString(captions_places::kStateOwner, captions_places::kStateKey).value_or(std::string());
}

bool CaptionsPanel::pointer(const PointerEvent& event) {
  if (!m_surface || event.nativeSurface != m_surface->wlSurface()) {
    return false;
  }
  if (m_closing || m_faded || !m_root) {
    return true;
  }
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  const auto hover = [this](bool hovered) {
    if (std::exchange(m_hovered, hovered) != hovered) {
      m_surface->requestLayout();
    }
  };
  switch (event.type) {
  case PointerEvent::Type::Enter:
    hover(true);
    m_input.pointerEnter(x, y, event.serial);
    break;
  case PointerEvent::Type::Leave:
    // The panel moving under a drag is no leave.
    if (!m_pressed) {
      hover(false);
    }
    m_input.pointerLeave();
    break;
  case PointerEvent::Type::Motion:
    if (m_pressed
        && (m_moved || std::hypot(event.sx - m_pressX, event.sy - m_pressY) >= Style::dragStartThreshold * m_shape.scale)) {
      // A drag moves the panel and presses nothing.
      if (!std::exchange(m_moved, true)) {
        m_input.pointerLeave();
      }
      const Metrics m = metrics(m_shape);
      const int maxLeft = std::max(0, m_shape.outputWidth - static_cast<int>(m.width));
      const int maxBottom = std::max(0, m_shape.outputHeight - static_cast<int>(m.height));
      moveTo(
          std::clamp(m_shownLeft + static_cast<int>(std::lround(event.sx - m_pressX)), 0, maxLeft),
          std::clamp(m_shownBottom - static_cast<int>(std::lround(event.sy - m_pressY)), 0, maxBottom)
      );
      break;
    }
    m_input.pointerMotion(x, y, 0);
    break;
  case PointerEvent::Type::Button:
    if (event.button == BTN_LEFT) {
      if (event.pressed) {
        m_pressed = true;
        m_moved = false;
        m_pressX = event.sx;
        m_pressY = event.sy;
        if (m_moveSync == nullptr) {
          m_shownLeft = m_left;
          m_shownBottom = m_bottom;
        }
        m_wantLeft = m_left;
        m_wantBottom = m_bottom;
      } else {
        m_pressed = false;
        if (std::exchange(m_moved, false)) {
          savePlace();
          m_input.pointerEnter(x, y, event.serial);
          break;
        }
      }
    }
    m_input.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    break;
  case PointerEvent::Type::Axis:
    break;
  }
  if (m_root && (m_root->paintDirty() || m_root->layoutDirty())) {
    m_surface->requestRedraw();
  }
  return true;
}
