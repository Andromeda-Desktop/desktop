#include "capture/recording_controls.h"

#include "capture/capture_exclusion.h"
#include "capture/recording_controls_layout.h"
#include "compositors/compositor_platform.h"
#include "compositors/window_switcher_membership.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/deferred_call.h"
#include "core/ui_phase.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/node.h"
#include "tokens/recording.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <utility>

using namespace std::chrono_literals;

namespace {

  using Property = DskSurfaceClient::Property;

  // Room for 00:00, so the pill keeps its size for an hour.
  float timeWidth() { return Tokens::sizeControlXl; }
  float stopWidth() { return Tokens::spaceP32 + Tokens::spaceP40; }

  DskSurfaceClient::Value scalar(double v) { return {v, 0.0, 0.0, 0.0}; }

  LogicalRect rectOf(const WaylandOutput& output) {
    return {.x = output.logicalX, .y = output.logicalY, .width = output.logicalWidth, .height = output.logicalHeight};
  }

  std::int64_t shared(const LogicalRect& a, const LogicalRect& b) {
    const std::int64_t width = std::min(a.x + a.width, b.x + b.width) - std::max(a.x, b.x);
    const std::int64_t height = std::min(a.y + a.height, b.y + b.height) - std::max(a.y, b.y);
    return width > 0 && height > 0 ? width * height : 0;
  }

  bool same(const LogicalRect& a, const LogicalRect& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  }

} // namespace

RecordingControls::~RecordingControls() {
  m_alive.reset();
  hide(m_bar);
  hide(m_edge);
}

void RecordingControls::initialize(
    WaylandConnection& wayland, const CompositorPlatform& platform, ConfigService* config, RenderContext* renderContext,
    Actions actions
) {
  m_wayland = &wayland;
  m_platform = &platform;
  m_config = config;
  m_renderContext = renderContext;
  m_actions = std::move(actions);
}

float RecordingControls::uiScale() const {
  return m_config != nullptr ? std::max(0.1F, accessibilitySettings(m_config->config()).uiScale) : 1.0F;
}

float RecordingControls::barWidth() const {
  return Tokens::componentRecordingLead
      + Tokens::componentRecordingDot
      + Tokens::spaceP8
      + timeWidth()
      + 2.0F * Tokens::spaceP12
      + 1.0F
      + 4.0F * Tokens::componentRecordingButton
      + Tokens::spaceP12
      + stopWidth()
      + Tokens::componentRecordingPadding;
}

// ---- where they stand
// ------------------------------------------------------------------------------------------------

std::optional<RecordingControls::Placement> RecordingControls::place() const {
  std::vector<const WaylandOutput*> outputs;
  for (const WaylandOutput& output : m_platform->outputs()) {
    if (output.done && output.output != nullptr && output.hasUsableGeometry()) {
      outputs.push_back(&output);
    }
  }
  if (outputs.empty()) {
    return std::nullopt;
  }

  // The screen with the largest part of `rect`.
  const auto screenOf = [&](const LogicalRect& rect) {
    return *std::ranges::max_element(outputs, {}, [&](const WaylandOutput* output) {
      return shared(rectOf(*output), rect);
    });
  };
  const float s = uiScale();
  recording::ControlsRoom room{
      .screen = {},
      .recorded = {},
      .avoid = !capture::canExcludeSurfaces(),
      .width = static_cast<int>(std::ceil(barWidth() * s)),
      .height = static_cast<int>(std::ceil(Tokens::componentRecordingHeight * s)),
      .gap = static_cast<int>(std::round(Tokens::componentRecordingGap * s)),
  };
  Placement placement;
  const int edge = static_cast<int>(Tokens::componentRecordingEdgeOffset + Tokens::componentRecordingEdgeWidth);

  if (const auto* area = std::get_if<capture_session::AreaTarget>(&*m_view.source)) {
    placement.output = screenOf(area->rect);
    room.recorded = area->rect;
    placement.edge = recording::grow(area->rect, edge);
    // The line stays outside the corners of the area.
    placement.edgeRadius = Style::scaledRadius(Tokens::radiusR4, s);
  } else if (const auto* window = std::get_if<capture_session::WindowTarget>(&*m_view.source)) {
    // A video of one window shows nothing that is over it.
    room.avoid = false;
    if (const auto shown = m_platform->menuWindow(window->identifier);
        shown.has_value() && shown->width > 0 && shown->height > 0) {
      const bool minimized = shown->minimizeState.has_value() && shown->minimizeState->minimized;
      const LogicalRect rect{.x = shown->x, .y = shown->y, .width = shown->width, .height = shown->height};
      const WaylandOutput* output = screenOf(rect);
      const switcher_membership::OutputMembership membership{
          .workspaces = m_platform->workspaces(output->output),
          .overlayKeys = m_platform->openOverlayWorkspaceKeys(output->output),
          .focusedKey = {},
          .assignments = {},
      };
      const bool onWorkspace = shown->workspaceKey.empty()
          ? membership.workspaces.empty()
          : switcher_membership::assignmentOnVisibleWorkspace(membership, shown->workspaceKey);
      if (!minimized && onWorkspace) {
        room.recorded = rect;
        placement.output = output;
        placement.edge = recording::grow(room.recorded, edge);
        placement.edgeRadius = Style::scaledRadius(Tokens::radiusR12, s) + static_cast<float>(edge);
      }
    }
  } else {
    const std::string& name = std::get<capture_session::ScreenTarget>(*m_view.source).output;
    const auto recorded = std::ranges::find(outputs, name, &WaylandOutput::connectorName);
    const auto other =
        std::ranges::find_if(outputs, [&](const WaylandOutput* output) { return output->connectorName != name; });
    if (recorded == outputs.end()) {
      return std::nullopt;
    }
    if (room.avoid && other != outputs.end()) {
      placement.output = *other;
      room.avoid = false;
    } else {
      placement.output = *recorded;
    }
    room.recorded = rectOf(*placement.output);
  }
  if (placement.output == nullptr) {
    placement.output = outputs.front();
    room.recorded = rectOf(*placement.output);
  }
  room.screen = rectOf(*placement.output);
  const auto bar = recording::placeControls(room);
  if (!bar.has_value()) {
    return std::nullopt;
  }
  placement.bar = *bar;
  return placement;
}

// ---- windows
// ---------------------------------------------------------------------------------------------------------

void RecordingControls::update(const View& view) {
  const bool placed = view.source == m_view.source;
  const bool changed = view != m_view;
  m_view = view;
  if (!changed || m_wayland == nullptr || m_renderContext == nullptr) {
    return;
  }
  if (!placed || !view.source.has_value()) {
    onPlacesChanged();
  } else {
    tick();
  }
  if (m_bar.surface != nullptr) {
    m_bar.surface->requestLayout();
  }
}

void RecordingControls::onPlacesChanged() {
  if (m_wayland == nullptr || m_renderContext == nullptr) {
    return;
  }
  const auto placement = m_view.source.has_value() ? place() : std::nullopt;
  if (!placement.has_value()) {
    hide(m_bar);
    hide(m_edge);
    tick();
    notifyVisibility();
    return;
  }
  m_edgeRadius = placement->edgeRadius;
  if (placement->edge.has_value()) {
    show(m_edge, "andromeda-recording-edge", *placement->output, *placement->edge, true);
  } else {
    hide(m_edge);
  }
  show(m_bar, "andromeda-recording-controls", *placement->output, placement->bar, false);
  tick();
  notifyVisibility();
}

void RecordingControls::notifyVisibility() {
  const bool shown = visible();
  if (shown != m_barShown) {
    m_barShown = shown;
    if (m_actions.onVisibilityChanged) {
      m_actions.onVisibilityChanged();
    }
  }
}

void RecordingControls::show(
    Piece& piece, const char* name, const WaylandOutput& output, const LogicalRect& place, bool clickThrough
) {
  const int left = place.x - output.logicalX;
  const int top = place.y - output.logicalY;
  if (piece.surface != nullptr && piece.output == output.output) {
    if (!same(piece.place, place)) {
      piece.place = place;
      piece.surface->setMargins(top, 0, 0, left);
      piece.surface->requestSize(static_cast<std::uint32_t>(place.width), static_cast<std::uint32_t>(place.height));
      piece.surface->requestLayout();
    }
    return;
  }
  hide(piece);
  piece.place = place;
  piece.output = output.output;
  piece.surface = std::make_unique<LayerSurface>(
      *m_wayland,
      LayerSurfaceConfig{
          .nameSpace = name,
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
          .width = static_cast<std::uint32_t>(place.width),
          .height = static_cast<std::uint32_t>(place.height),
          // -1: the margins count from the output edge, not from the bar's exclusive zone.
          .exclusiveZone = -1,
          .marginTop = top,
          .marginLeft = left,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = static_cast<std::uint32_t>(place.width),
          .defaultHeight = static_cast<std::uint32_t>(place.height),
          .prewarmBlur = !clickThrough,
      }
  );
  piece.surface->setRenderContext(m_renderContext);
  piece.surface->setConfigureCallback([&piece](std::uint32_t, std::uint32_t) { piece.surface->requestLayout(); });
  piece.surface->setPrepareFrameCallback([this, clickThrough](bool, bool) {
    clickThrough ? prepareEdge() : prepareBar();
  });
  // The compositor closes them with their screen; onPlacesChanged() finds another.
  piece.surface->setClosedCallback([this, &piece] {
    hide(piece);
    if (&piece == &m_bar) {
      tick();
      notifyVisibility();
    }
  });
  piece.surface->setAnimationManager(&piece.animations);
  if (!piece.surface->initialize(output.output)) {
    piece.surface.reset();
    return;
  }
  capture::excludeSurface(*piece.surface);
  if (clickThrough) {
    piece.surface->setClickThrough(true);
    piece.surface->setInputRegion({});
  }
}

void RecordingControls::hide(Piece& piece) {
  if (&piece == &m_bar) {
    m_glassConn = {};
    m_inputDispatcher.setSceneRoot(nullptr);
    m_row = nullptr;
    m_dot = nullptr;
    m_time = nullptr;
    m_pause = m_microphone = m_computer = m_pencil = nullptr;
  }
  piece.animations.cancelAll();
  piece.glass.reset();
  piece.surface.reset();
  piece.root.reset();
  piece.output = nullptr;
}

void RecordingControls::prepareEdge() {
  if (m_edge.surface == nullptr || m_edge.surface->width() == 0 || m_edge.surface->height() == 0) {
    return;
  }
  m_renderContext->makeCurrent(m_edge.surface->renderTarget());
  UiPhaseScope layoutPhase(UiPhase::Layout);
  const auto width = static_cast<float>(m_edge.surface->width());
  const auto height = static_cast<float>(m_edge.surface->height());
  if (m_edge.root == nullptr) {
    m_edge.root = ui::box({
        .fill = clearColorSpec(),
        .border = colorSpecFromRole(ColorRole::Danger),
        .borderWidth = Tokens::componentRecordingEdgeWidth,
        .radius = m_edgeRadius,
    });
    m_edge.surface->setSceneRoot(m_edge.root.get());
  }
  m_edge.root->setSize(width, height);
}

void RecordingControls::buildBar() {
  const float s = uiScale();
  const float height = Tokens::componentRecordingHeight * s;
  const float button = Tokens::componentRecordingButton * s;
  // A click may end the recording and free the button that is running it.
  const auto later = [this](std::function<void()> Actions::* action) {
    return [this, action] {
      DeferredCall::callLaterIfAlive(m_alive, [this, action] {
        if (m_actions.*action) {
          (m_actions.*action)();
        }
      });
    };
  };
  const auto round = [&](Button** out, std::function<void()> Actions::* action) {
    return ui::button({
        .out = out,
        .glyph = std::string("pencil"),
        .glyphSize = Tokens::sizeSymbolL * s,
        .controlHeight = button,
        .variant = ButtonVariant::Ghost,
        .minWidth = button,
        .padding = 0.0F,
        .radius = button * 0.5F,
        .width = button,
        .onClick = later(action),
    });
  };

  m_bar.root = ui::node({});
  m_bar.root->addChild(
      ui::row({
          .out = &m_row,
          .align = FlexAlign::Center,
          .gap = Tokens::spaceP12 * s,
          .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
          .radius = height * 0.5F,
          .height = height,
      })
  );
  m_row->setPadding(0.0F, Tokens::componentRecordingPadding * s, 0.0F, Tokens::componentRecordingLead * s);
  m_row->addChild(
      ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s},
          ui::box({
              .out = &m_dot,
              .fill = colorSpecFromRole(ColorRole::Danger),
              .radius = Tokens::componentRecordingDot * 0.5F * s,
              .width = Tokens::componentRecordingDot * s,
              .height = Tokens::componentRecordingDot * s,
          }),
          ui::label({
              .out = &m_time,
              .fontSize = Tokens::typeBody.size * s,
              .fontWeight = FontWeight::SemiBold,
              .fontFeatures = std::string("tnum"),
              .color = colorSpecFromRole(ColorRole::Label1),
              .minWidth = timeWidth() * s,
              .maxLines = 1,
          })
      )
  );
  m_row->addChild(
      ui::box({
          .fill = colorSpecFromRole(ColorRole::Separator),
          .width = 1.0F,
          .height = Tokens::componentRecordingDividerHeight * s,
      })
  );
  m_row->addChild(
      ui::row(
          {.align = FlexAlign::Center}, round(&m_pause, &Actions::togglePause),
          round(&m_microphone, &Actions::toggleMicrophone), round(&m_computer, &Actions::toggleComputer),
          round(&m_pencil, &Actions::toggleDrawing)
      )
  );
  m_row->addChild(
      ui::button({
          .text = i18n::tr("recording.stop"),
          .fontSize = Tokens::typeBody.size * s,
          .controlHeight = button,
          .variant = ButtonVariant::Destructive,
          .minWidth = stopWidth() * s,
          .radius = button * 0.5F,
          .onClick = later(&Actions::stop),
      })
  );

  m_glassConn = bindIslandTone(m_bar.root, [this] {
    if (m_bar.surface != nullptr) {
      m_bar.surface->requestLayout();
    }
  });
  m_bar.surface->setSceneRoot(m_bar.root.get());
  m_bar.root->setAnimationManager(&m_bar.animations);
  m_inputDispatcher.setSceneRoot(m_bar.root.get());
  m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland->setCursorShape(serial, std::to_underlying(shape));
  });
}

void RecordingControls::prepareBar() {
  if (m_bar.surface == nullptr || m_bar.surface->width() == 0 || m_bar.surface->height() == 0) {
    return;
  }
  m_renderContext->makeCurrent(m_bar.surface->renderTarget());
  Renderer& renderer = m_bar.surface->renderTarget().renderer();
  UiPhaseScope layoutPhase(UiPhase::Layout);
  const auto width = static_cast<float>(m_bar.surface->width());
  const auto height = static_cast<float>(m_bar.surface->height());
  const bool first = m_bar.root == nullptr;
  if (first) {
    buildBar();
  }
  sync();
  m_bar.root->setSize(width, height);
  m_row->layout(renderer);
  const float x = std::round((width - m_row->width()) * 0.5F);
  m_row->setPosition(x, 0.0F);
  const int left = static_cast<int>(x);
  const int pill = static_cast<int>(std::ceil(m_row->width()));
  m_bar.surface->setInputRegion({InputRect{left, 0, pill, static_cast<int>(height)}});
  m_inputDispatcher.syncPointerHover();
  const glass::Material material = Style::islandGlass();
  const bool compositorTint = m_bar.surface->setGlassCard(
      GlassCard{
          .rect = GlassRect::from({left, 0, pill, static_cast<int>(height)}),
          .radius = height * 0.5F,
          .material = material,
          .node = m_row,
          .role = glass::Role::Notice,
          .shadow = true,
          .inkRoot = m_row,
      }
  );
  m_row->setFill(compositorTint ? clearColorSpec() : colorSpecFromRole(materialRole(), material.tint));
  m_bar.glass.apply(*m_bar.surface, GlassSurface::Kind::Shape);
  if (first) {
    m_bar.glass.set(Property::Scale, scalar(Tokens::motionFaceScale));
    m_bar.glass.set(Property::Opacity, scalar(0.0));
    m_bar.glass.animate(Property::Scale, DskSurfaceClient::Curve::SpringOpen, scalar(1.0));
    m_bar.glass.animate(Property::Opacity, DskSurfaceClient::Curve::SpringEffects, scalar(1.0));
  }
}

// ---- what they show
// --------------------------------------------------------------------------------------------------

void RecordingControls::sync() {
  const bool paused = !m_view.since.has_value();
  const auto length = paused ? m_view.recorded : std::chrono::steady_clock::now() - *m_view.since;
  m_time->setText(recording::clockText(length));
  m_dot->setOpacity(paused ? Tokens::stateDisabledOpacity : 1.0F);
  m_pause->setGlyph(paused ? "player-play" : "player-pause");
  m_pause->accessibleState().name = i18n::tr(paused ? "recording.resume" : "recording.pause");
  const auto toggle = [](Button* button, bool on, const char* name, const char* glyphOn, const char* glyphOff) {
    button->setGlyph(on ? glyphOn : glyphOff);
    button->setVariant(on ? ButtonVariant::Tonal : ButtonVariant::Ghost);
    Accessible& accessible = button->accessibleState();
    accessible.role = AccessibleRole::ToggleButton;
    accessible.name = i18n::tr(name);
    accessible.checked = on;
  };
  toggle(m_microphone, m_view.sound.microphone, "recording.microphone", "microphone", "microphone-off");
  toggle(m_computer, m_view.sound.computer, "recording.computer", "volume", "volume-off");
  toggle(m_pencil, m_view.drawing, "recording.draw", "pencil", "pencil");
  m_pencil->setVisible(m_view.canDraw);
}

// Wakes once a second, at the moment the number changes.
void RecordingControls::tick() {
  if (m_bar.surface == nullptr || !m_view.since.has_value()) {
    m_clock.stop();
    return;
  }
  const auto length = std::chrono::steady_clock::now() - *m_view.since;
  const auto next = std::chrono::floor<std::chrono::seconds>(length) + 1s - length;
  m_clock.start(std::chrono::ceil<std::chrono::milliseconds>(next), [this] {
    if (m_bar.surface != nullptr) {
      m_bar.surface->requestLayout();
    }
    tick();
  });
}

bool RecordingControls::onPointerEvent(const PointerEvent& event) {
  if (m_bar.surface == nullptr || m_bar.root == nullptr || event.nativeSurface != m_bar.surface->wlSurface()) {
    return false;
  }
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
  if (m_bar.root->paintDirty() || m_bar.root->layoutDirty()) {
    m_bar.surface->requestRedraw();
  }
  return true;
}
