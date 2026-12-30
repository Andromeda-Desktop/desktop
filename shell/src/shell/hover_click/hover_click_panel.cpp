#include "shell/hover_click/hover_click_panel.h"

#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/input_codes.h"
#include "core/ui_phase.h"
#include "desktop-unstable-v1-client-protocol.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "tokens/hover_panel.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <wayland-client.h>

namespace {
  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;

  struct Item {
    dsk_shell_v1_hover_click_choice choice;
    const char* glyph;
    const char* label;
  };
  constexpr std::array<Item, 5> kPanelItems{{
      {DSK_SHELL_V1_HOVER_CLICK_CHOICE_LEFT, "pointer", "hover-click.left"},
      {DSK_SHELL_V1_HOVER_CLICK_CHOICE_RIGHT, "mouse", "hover-click.right"},
      {DSK_SHELL_V1_HOVER_CLICK_CHOICE_DOUBLE, "mouse-2", "hover-click.double"},
      {DSK_SHELL_V1_HOVER_CLICK_CHOICE_DRAG, "arrows-move", "hover-click.drag"},
      {DSK_SHELL_V1_HOVER_CLICK_CHOICE_PAUSE, "player-pause", "hover-click.pause"},
  }};

  struct Metrics {
    float pad, item, gap, separator, width, height;
  };
  Metrics metrics(float s) {
    const float pad = std::round(Tokens::componentHoverPanelPadding * s);
    const float item = std::round(Tokens::componentHoverPanelItemHeight * s);
    const float gap = std::round(Tokens::componentHoverPanelGap * s);
    const float separator = std::max(1.0F, std::round(s));
    // Five items and the line above Pause, a gap between each.
    return {
        .pad = pad,
        .item = item,
        .gap = gap,
        .separator = separator,
        .width = std::round(Tokens::componentHoverPanelWidth * s),
        .height = 2 * pad + 5 * item + 5 * gap + separator
    };
  }

  bool spatial() { return MotionService::instance().enabled() && !MotionService::instance().reduced(); }
} // namespace

HoverClickPanel::HoverClickPanel(
    CompositorPlatform& platform, ShellWaylandConnection& wayland, ConfigService& config, RenderContext& context
)
    : m_platform(platform), m_wayland(wayland), m_config(config), m_context(context) {}

HoverClickPanel::~HoverClickPanel() { destroy(); }

// The set scale, smaller on an output too low for the whole panel.
float HoverClickPanel::scaleFor(const WaylandOutput& output) const {
  const float set = std::max(0.1F, accessibilitySettings(m_config.config()).uiScale);
  const float fits = static_cast<float>(output.effectiveLogicalHeight())
      / (metrics(1.0F).height + 2 * Tokens::componentHoverPanelEdge);
  return std::min(set, fits);
}

// The output the panel is on while it stays, else the one the user works on.
const WaylandOutput* HoverClickPanel::targetOutput() const {
  wl_output* preferred = m_output != nullptr ? nullptr : m_platform.preferredInteractiveOutput();
  const WaylandOutput* first = nullptr;
  for (const auto& out : m_wayland.outputs()) {
    if (!out.output || !out.done || !out.hasUsableGeometry())
      continue;
    if (out.output == m_output || out.output == preferred)
      return &out;
    if (first == nullptr)
      first = &out;
  }
  return first;
}

void HoverClickPanel::sync() {
  if (!m_wayland.hoverClick().enabled)
    return close();
  const WaylandOutput* output = targetOutput();
  if (output == nullptr)
    return destroy();
  const float s = scaleFor(*output);
  if (m_surface
      && !m_closing
      && output->output == m_output
      && s == m_scale
      && Style::scaledRadius(Tokens::componentHoverPanelRadius, s) == m_radius
      && output->effectiveLogicalHeight() == m_outputHeight) {
    m_surface->requestLayout();
    return;
  }
  destroy();
  create(*output);
}

void HoverClickPanel::create(const WaylandOutput& output) {
  m_output = output.output;
  m_scale = scaleFor(output);
  m_radius = Style::scaledRadius(Tokens::componentHoverPanelRadius, m_scale);
  m_outputHeight = output.effectiveLogicalHeight();
  const Metrics m = metrics(m_scale);
  const auto width = static_cast<std::uint32_t>(m.width);
  const auto height = static_cast<std::uint32_t>(m.height);
  m_edge = static_cast<int>(std::lround(Tokens::componentHoverPanelEdge * m_scale));
  m_range = std::max(0, m_outputHeight - static_cast<int>(height) - m_edge * 2);
  m_top = m_wantTop = m_shownTop = m_edge + static_cast<int>(std::lround(m_range * m_position));
  m_surface = std::make_unique<LayerSurface>(
      m_wayland,
      LayerSurfaceConfig{
          .nameSpace = "andromeda-hover-click",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Right,
          .width = width,
          .height = height,
          .exclusiveZone = -1,
          .marginTop = m_top,
          .marginRight = m_edge,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = width,
          .defaultHeight = height,
          .prewarmBlur = true,
      }
  );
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
  if (!m_surface->initialize(output.output))
    return destroy();
  m_wayland.setHoverClickPanel(m_surface->wlSurface());
}

void HoverClickPanel::destroy() {
  m_alive = std::make_shared<int>(0);
  if (m_moveSync != nullptr)
    wl_callback_destroy(m_moveSync);
  m_moveSync = nullptr;
  if (m_surface)
    m_surface->setSceneRoot(nullptr);
  m_motion.cancelAll();
  m_input.setSceneRoot(nullptr);
  m_root.reset();
  m_card = m_separator = nullptr;
  m_items = {};
  m_glass.reset();
  m_surface.reset();
  m_pressed = m_moved = m_closing = false;
}

void HoverClickPanel::close() {
  if (!m_surface || m_closing)
    return;
  m_closing = true;
  m_surface->setInputRegion({});
  m_input.pointerLeave();
  if (spatial())
    m_glass.animate(Property::Translate, Curve::SpringClose, {double(m_surface->width() + m_edge)});
  const auto done = [this, alive = std::weak_ptr(m_alive)] {
    if (!alive.expired())
      DeferredCall::callLaterIfAlive(m_alive, [this] { destroy(); });
  };
  if (!m_glass.animate(Property::Opacity, Curve::SpringClose, {}, [done](auto) { done(); }))
    return done();
  wl_surface_commit(m_surface->wlSurface());
}

void HoverClickPanel::moveTo(int top) {
  m_wantTop = top;
  if (m_moveSync != nullptr || !m_surface || top == m_top)
    return;
  m_top = top;
  m_surface->setMargins(m_top, m_edge, 0, 0);
  static constexpr wl_callback_listener kListener{.done = &HoverClickPanel::moveSynced};
  m_moveSync = wl_display_sync(m_wayland.display());
  if (m_moveSync != nullptr && wl_callback_add_listener(m_moveSync, &kListener, this) != 0) {
    wl_callback_destroy(m_moveSync);
    m_moveSync = nullptr;
  }
  if (m_moveSync == nullptr)
    m_shownTop = m_top;
}

void HoverClickPanel::moveSynced(void* data, wl_callback* callback, std::uint32_t) {
  auto* panel = static_cast<HoverClickPanel*>(data);
  wl_callback_destroy(callback);
  panel->m_moveSync = nullptr;
  panel->m_shownTop = panel->m_top;
  panel->moveTo(panel->m_wantTop);
}

bool HoverClickPanel::pointer(const PointerEvent& event) {
  if (!m_surface || event.nativeSurface != m_surface->wlSurface())
    return false;
  if (m_closing || !m_root)
    return true;
  const auto x = static_cast<float>(event.sx), y = static_cast<float>(event.sy);
  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_input.pointerEnter(x, y, event.serial);
    break;
  case PointerEvent::Type::Leave:
    m_pressed = m_moved = false;
    m_input.pointerLeave();
    break;
  case PointerEvent::Type::Motion:
    if (m_pressed && (m_moved || std::abs(event.sy - m_pressY) >= Style::dragStartThreshold * m_scale)) {
      // A drag moves the panel and picks nothing.
      if (!std::exchange(m_moved, true))
        m_input.pointerLeave();
      moveTo(std::clamp(m_shownTop + static_cast<int>(std::lround(event.sy - m_pressY)), m_edge, m_edge + m_range));
      break;
    }
    m_input.pointerMotion(x, y, 0);
    break;
  case PointerEvent::Type::Button:
    if (event.button == BTN_LEFT) {
      if (event.pressed) {
        m_pressed = true;
        m_moved = false;
        m_pressY = event.sy;
        if (m_moveSync == nullptr)
          m_shownTop = m_top;
        m_wantTop = m_top;
      } else {
        m_pressed = false;
        if (std::exchange(m_moved, false)) {
          m_position = m_range ? static_cast<double>(m_wantTop - m_edge) / m_range : 0.5;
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
  if (m_root && (m_root->paintDirty() || m_root->layoutDirty()))
    m_surface->requestRedraw();
  return true;
}

void HoverClickPanel::build() {
  const float s = m_scale;
  m_root = ui::node({});
  m_root->addChild(ui::box({.out = &m_card, .radius = m_radius}));
  m_root->addChild(ui::box({.out = &m_separator, .fill = colorSpecFromRole(ColorRole::Separator)}));
  for (std::size_t i = 0; i < kItems; ++i) {
    const Item& item = kPanelItems[i];
    m_root->addChild(
        ui::button({
            .out = &m_items[i],
            .text = i18n::tr(item.label),
            .glyph = std::string(item.glyph),
            .fontSize = Tokens::typeFootnote.size * s,
            .glyphSize = Tokens::sizeSymbol * s,
            .variant = ButtonVariant::Ghost,
            .paddingH = Tokens::spaceP4 * s,
            .gap = Tokens::componentHoverPanelGap * s,
            .radius = Style::scaledRadius(Tokens::componentHoverPanelItemRadius, s),
            .onClick = [this, choice = item.choice] { m_wayland.pickHoverClick(choice); },
            .configure =
                [](Button& button) {
                  button.setDirection(FlexDirection::Vertical);
                  button.setJustify(FlexJustify::Center);
                },
        })
    );
  }
  m_surface->setSceneRoot(m_root.get());
  m_root->setAnimationManager(&m_motion);
  m_input.setSceneRoot(m_root.get());
  m_input.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland.setCursorShape(serial, std::to_underlying(shape));
  });
}

void HoverClickPanel::prepare() {
  const float w = static_cast<float>(m_surface->width()), h = static_cast<float>(m_surface->height());
  if (w <= 0 || h <= 0)
    return;
  m_context.makeCurrent(m_surface->renderTarget());
  auto& renderer = m_surface->renderTarget().renderer();
  UiPhaseScope phase(UiPhase::Layout);
  const bool first = !m_root;
  if (first)
    build();
  const Metrics m = metrics(m_scale);
  m_root->setSize(w, h);
  m_card->setPosition(0, 0);
  m_card->setSize(w, h);
  const auto& state = m_wayland.hoverClick();
  float y = m.pad;
  for (std::size_t i = 0; i < kItems; ++i) {
    const Item& item = kPanelItems[i];
    if (item.choice == DSK_SHELL_V1_HOVER_CLICK_CHOICE_PAUSE) {
      const float inset = std::round(Tokens::spaceP8 * m_scale);
      m_separator->setPosition(m.pad + inset, y);
      m_separator->setSize(w - 2 * (m.pad + inset), m.separator);
      y += m.separator + m.gap;
    }
    // While paused only Pause is lit: no rest off the panel clicks.
    const bool pause = item.choice == DSK_SHELL_V1_HOVER_CLICK_CHOICE_PAUSE;
    m_items[i]->setSelected(state.paused ? pause : !pause && static_cast<std::uint32_t>(item.choice) == state.action);
    m_items[i]->setText(i18n::tr(item.label));
    m_items[i]->arrange(renderer, LayoutRect{.x = m.pad, .y = y, .width = w - 2 * m.pad, .height = m.item});
    y += m.item + m.gap;
  }
  const InputRect bounds{0, 0, static_cast<int>(w), static_cast<int>(h)};
  m_surface->setInputRegion({bounds});
  const auto material = Style::islandGlass();
  const bool tint = m_surface->setGlassCard(
      GlassCard{
          .rect = GlassRect::from(bounds),
          .radius = m_radius,
          .material = material,
          .node = m_card,
          .role = glass::Role::Panel,
          .shadow = true,
          .inkRoot = m_root.get()
      }
  );
  m_card->setFill(tint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
  m_glass.apply(*m_surface, GlassSurface::Kind::Shape);
  m_input.syncPointerHover();
  if (first) {
    if (spatial()) {
      m_glass.set(Property::Translate, {double(w) + m_edge});
      m_glass.animate(Property::Translate, Curve::SpringOpen, {});
    }
    m_glass.set(Property::Opacity, {});
    m_glass.animate(Property::Opacity, Curve::SpringEffects, {1.0});
  }
}
