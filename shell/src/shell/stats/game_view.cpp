#include "shell/stats/game_view.h"

#include "compositors/andromeda/andromeda_games.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/live_activity/stats_pick.h"
#include "system/system_monitor_service.h"
#include "tokens/button.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace {

  constexpr Logger kLog("game-view");
  // The game's picture: two thirds of the screen in both directions, a little above the middle for the row under it.
  constexpr float kShare = 0.655F;
  constexpr float kTop = 0.132F;
  constexpr float kScrim = 0.6F;

} // namespace

void GameView::initialize(Services services, GamePart::Hooks hooks) {
  m_services = services;
  hooks.relayout = [this] { m_dirty = true; };
  m_part = std::make_unique<GamePart>(std::move(hooks));
}

void GameView::later(void (GameView::*what)()) {
  DeferredCall::callLaterIfAlive(m_aliveToken, [this, what] { (this->*what)(); });
}

bool GameView::show() {
  const auto* games = m_part != nullptr ? m_part->games() : nullptr;
  // A game that nobody sees has nothing to stand around: its tools would cover another window.
  if (games == nullptr || !games->current() || !games->current()->fullscreen || !games->current()->visible) {
    return false;
  }
  if (isActive()) {
    return true;
  }
  // The display the game is on, which need not be the one in use.
  const auto& outputs = m_services.wayland->outputs();
  const auto info = std::ranges::find(outputs, games->current()->output, &WaylandOutput::connectorName);
  if (info == outputs.end() || !info->hasUsableGeometry()) {
    return false;
  }
  wl_output* output = info->output;
  m_output = output;
  m_gameId = games->current()->id;
  const auto width = static_cast<float>(info->effectiveLogicalWidth());
  const auto height = static_cast<float>(info->effectiveLogicalHeight());
  m_game = {
      .x = std::round(width * (1.0F - kShare) * 0.5F),
      .y = std::round(height * kTop),
      .width = std::round(width * kShare),
      .height = std::round(height * kShare),
  };
  m_surface = std::make_unique<LayerSurface>(
      *m_services.wayland,
      LayerSurfaceConfig{
          .nameSpace = "andromeda-game-view", // the compositor gives the game its display back when this goes away
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
          .exclusiveZone = -1,
          .keyboard = LayerShellKeyboard::Exclusive,
          .defaultWidth = static_cast<std::uint32_t>(width),
          .defaultHeight = static_cast<std::uint32_t>(height),
      }
  );
  m_surface->setRenderContext(m_services.renderContext);
  m_surface->setAnimationManager(&m_animations);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) {
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
  });
  m_surface->setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) { prepareFrame(needsUpdate, needsLayout); });
  m_surface->setClosedCallback([this] { later(&GameView::hide); });
  if (!m_surface->initialize(output)) {
    kLog.warn("failed to initialize the view around the game");
    m_surface.reset();
    return false;
  }
  retain(true);
  (void)m_services.platform->andromedaRuntime().requestAction(std::format(
      "window-set-aside:{}/{}/{}/{}/{}", static_cast<int>(m_game.x), static_cast<int>(m_game.y),
      static_cast<int>(m_game.width), static_cast<int>(m_game.height), m_gameId
  ));
  m_tick.startRepeating(std::chrono::seconds(1), [this] {
    if (m_surface != nullptr) {
      m_surface->requestUpdate();
    }
  });
  return true;
}

void GameView::hide() {
  if (m_surface == nullptr) {
    return;
  }
  // First, so that the game grows back while the tools fade.
  (void)m_services.platform->andromedaRuntime().requestAction("window-set-aside:off/" + m_gameId);
  m_tick.stop();
  retain(false);
  m_part->reset();
  m_input.setSceneRoot(nullptr);
  m_animations.cancelAll();
  m_surface->setClosedCallback(nullptr);
  m_surface->setPrepareFrameCallback(nullptr);
  m_surface.reset();
  m_root.reset();
  m_title = m_leave = m_left = m_sound = m_own = m_limit = m_tools = nullptr;
  m_readings = {};
  m_gameId.clear();
}

void GameView::retain(bool on) {
  if (std::exchange(m_retained, on) == on) {
    return;
  }
  m_part->watch(on);
  SystemMonitorService* monitor = m_services.monitor;
  if (monitor == nullptr) {
    return;
  }
  if (on) {
    monitor->retainCpuTemp();
    monitor->retainGpuUsage();
    monitor->retainGpuTemp();
    monitor->retainSampling();
    return;
  }
  monitor->releaseSampling();
  monitor->releaseGpuTemp();
  monitor->releaseGpuUsage();
  monitor->releaseCpuTemp();
}

void GameView::onGamesChanged() {
  if (!isActive()) {
    return;
  }
  const auto& game = m_part->games()->current();
  if (!game || game->id != m_gameId || !game->fullscreen || !game->visible) {
    later(&GameView::hide);
    return;
  }
  m_surface->requestUpdate();
}

void GameView::onOutputChange() {
  if (!isActive()) {
    return;
  }
  const auto& outputs = m_services.wayland->outputs();
  if (std::ranges::find(outputs, m_output, &WaylandOutput::output) == outputs.end()) {
    hide();
  }
}

void GameView::prepareFrame(bool needsUpdate, bool needsLayout) {
  if (m_surface == nullptr) {
    return;
  }
  const auto width = static_cast<float>(m_surface->width());
  const auto height = static_cast<float>(m_surface->height());
  if (width <= 0.0F || height <= 0.0F) {
    return;
  }
  m_services.renderContext->makeCurrent(m_surface->renderTarget());
  const bool rebuild = m_root == nullptr || m_root->width() != width || m_root->height() != height;
  if (rebuild) {
    UiPhaseScope phase(UiPhase::Layout);
    build(width, height);
  }
  if (rebuild || needsUpdate || needsLayout) {
    UiPhaseScope phase(UiPhase::Update);
    sync();
  }
  if (rebuild || needsLayout || std::exchange(m_dirty, false)) {
    UiPhaseScope phase(UiPhase::Layout);
    m_dirty = false;
    place();
  }
  m_part->syncGraph(m_surface->renderTarget().renderer());
}

void GameView::build(float width, float height) {
  const float s = accessibilitySettings(m_services.config->config()).uiScale;
  m_part->reset();
  m_readings = {};
  m_margin = std::round(width * 0.022F);
  m_side = m_game.x - m_margin - m_margin;
  m_root = ui::node({});
  m_root->setSize(width, height);

  // A press on the game's picture goes back to it.
  auto back = ui::inputArea({
      .width = m_game.width,
      .height = m_game.height,
      .onClick = [this](const InputArea::PointerData&) { later(&GameView::hide); },
  });
  back->setPosition(m_game.x, m_game.y);
  m_root->addChild(std::move(back));

  // The desktop behind, dimmed and blurred, everywhere but over the game.
  const std::array<Area, 4> around{{
      {0.0F, 0.0F, width, m_game.y},
      {0.0F, m_game.y + m_game.height, width, height - m_game.y - m_game.height},
      {0.0F, m_game.y, m_game.x, m_game.height},
      {m_game.x + m_game.width, m_game.y, width - m_game.x - m_game.width, m_game.height},
  }};
  std::vector<InputRect> blur;
  for (const Area& box : around) {
    auto dim = ui::box({.fill = colorSpecFromRole(ColorRole::Card, kScrim), .width = box.width, .height = box.height});
    dim->setPosition(box.x, box.y);
    dim->setHitTestVisible(false);
    m_root->addChild(std::move(dim));
    blur.push_back({
        .x = static_cast<int>(box.x), .y = static_cast<int>(box.y),
        .width = static_cast<int>(box.width), .height = static_cast<int>(box.height),
    });
  }
  m_surface->setBlurRegion(blur);

  GamePart::Parts parts = m_part->createParts(GamePart::Look::Around, s, m_side);
  m_title = static_cast<Flex*>(m_root->addChild(std::move(parts.title)));
  auto leave = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  leave->addChild(ui::button({
      .text = i18n::tr("stats.game.back"),
      .fontSize = Style::fontSizeBody * s,
      .variant = ButtonVariant::Tonal,
      .paddingH = Tokens::spaceP12 * s,
      .radius = Tokens::componentButtonHeightM * 0.5F * s,
      .height = Tokens::componentButtonHeightM * s,
      .onClick = [this] { later(&GameView::hide); },
  }));
  leave->addChild(std::move(parts.close));
  m_leave = static_cast<Flex*>(m_root->addChild(std::move(leave)));

  auto left = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  left->addChild(std::move(parts.speed));
  auto readings = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
  constexpr std::array<std::pair<stats_pick::Metric, const char*>, 3> kReadings{{
      {stats_pick::Metric::Gpu, "stats.graphics"},
      {stats_pick::Metric::Cpu, "stats.processor"},
      {stats_pick::Metric::Memory, "stats.memory"},
  }};
  for (std::size_t i = 0; i < kReadings.size(); ++i) {
    Reading& reading = m_readings[i];
    auto row = ui::row({.out = &reading.row, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    reading.symbol = std::make_unique<StatsSymbol>(kReadings[i].first, Tokens::sizeSymbol, s);
    row->addChild(reading.symbol->takeRoot());
    row->addChild(ui::label({
        .text = i18n::tr(kReadings[i].second), .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::Medium,
        .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .flexGrow = 1.0F,
    }));
    row->addChild(ui::label({
        .out = &reading.value, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
    }));
    reading.value->setFontFeatures("tnum");
    readings->addChild(std::move(row));
  }
  left->addChild(std::move(readings));
  m_left = static_cast<Flex*>(m_root->addChild(std::move(left)));
  m_sound = static_cast<Flex*>(m_root->addChild(std::move(parts.sound)));
  m_own = static_cast<Flex*>(m_root->addChild(std::move(parts.own)));
  m_limit = static_cast<Flex*>(m_root->addChild(std::move(parts.limit)));
  m_tools = static_cast<Flex*>(m_root->addChild(std::move(parts.tools)));

  m_root->setAnimationManager(&m_animations);
  m_surface->setSceneRoot(m_root.get());
  m_input.setSceneRoot(m_root.get());
}

void GameView::sync() {
  const SystemStats now = m_services.monitor != nullptr ? m_services.monitor->latest() : SystemStats{};
  m_part->sync(now);
  const std::optional<double> cpu = now.cpuUsageAvailable ? std::optional(now.cpuUsagePercent) : std::nullopt;
  // The temperature where there is a sensor, for that is what a game changes.
  const auto part = [](const std::optional<double>& celsius, const std::optional<double>& load) {
    return celsius ? stats_pick::degrees(*celsius) : load ? stats_pick::percent(*load) : std::string();
  };
  const std::array<std::string, 3> values{
      part(now.gpuTempC, now.gpuUsagePercent),
      part(now.cpuTempAvailable ? now.cpuTempC : std::nullopt, cpu),
      now.ramTotalMb > 0 ? std::format("{:.1f} GB", static_cast<double>(now.ramUsedMb) / 1024.0) : std::string(),
  };
  for (std::size_t i = 0; i < values.size(); ++i) {
    Reading& reading = m_readings[i];
    const std::string& text = values[i];
    if (reading.row->visible() != !text.empty()) {
      reading.row->setVisible(!text.empty());
      reading.row->setParticipatesInLayout(!text.empty());
      m_dirty = true;
    }
    if (reading.value->text() != text) {
      reading.value->setText(text);
      m_dirty = true;
    }
  }
}

void GameView::place() {
  Renderer& renderer = m_surface->renderTarget().renderer();
  const auto lay = [&renderer](Flex* part, float width) {
    if (width > 0.0F) {
      LayoutConstraints constraints;
      constraints.setExactWidth(width);
      part->setSize(width, part->measure(renderer, constraints).height);
    }
    part->layout(renderer);
  };
  const float right = m_game.x + m_game.width;
  const float under = m_game.y + m_game.height + m_margin;
  lay(m_leave, 0.0F);
  m_leave->setPosition(std::round(right - m_leave->width()), std::round(m_game.y - m_margin * 0.75F - m_leave->height()));
  lay(m_title, std::round(m_game.width - m_leave->width() - m_margin));
  m_title->setPosition(m_game.x, std::round(m_leave->y() + (m_leave->height() - m_title->height()) * 0.5F));
  lay(m_left, m_side);
  m_left->setPosition(m_margin, m_game.y);
  lay(m_sound, m_side);
  m_sound->setPosition(right + m_margin, m_game.y);
  lay(m_own, m_side);
  const float underSound = m_sound->visible() && m_sound->height() > 0.0F ? m_sound->height() + m_margin : 0.0F;
  m_own->setPosition(right + m_margin, std::round(m_game.y + underSound));
  lay(m_tools, 0.0F);
  lay(m_limit, std::round(m_game.width * 0.44F));
  m_limit->setPosition(m_game.x, under);
  m_tools->setPosition(
      std::round(right - m_tools->width()), std::round(under + m_limit->height() - m_tools->height())
  );
}

bool GameView::ownsSurface(const wl_surface* surface) const noexcept {
  return m_surface != nullptr && surface != nullptr && m_surface->wlSurface() == surface;
}

bool GameView::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isActive()) {
    return false;
  }
  if (event.pressed && event.sym == XKB_KEY_Escape) {
    later(&GameView::hide);
    return true;
  }
  if (event.pressed && (event.sym == XKB_KEY_Tab || event.sym == XKB_KEY_ISO_Left_Tab)) {
    (void)m_input.cycleTabFocus(event.sym == XKB_KEY_ISO_Left_Tab);
  } else {
    m_input.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  }
  if (m_surface != nullptr) { // a button may have closed the view
    m_surface->requestRedraw();
  }
  return true;
}

bool GameView::onPointerEvent(const PointerEvent& event) {
  if (!isActive()) {
    return false;
  }
  const bool onTarget = event.surface != nullptr && event.surface == m_surface.get();
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  switch (event.type) {
  case PointerEvent::Type::Enter:
    if (onTarget) {
      m_input.pointerEnter(x, y, event.serial);
    }
    break;
  case PointerEvent::Type::Leave:
    if (onTarget) {
      m_input.pointerLeave();
    }
    break;
  case PointerEvent::Type::Motion:
    if (onTarget) {
      m_input.pointerMotion(x, y, 0);
    }
    break;
  case PointerEvent::Type::Button:
    if (onTarget) {
      (void)m_input.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    }
    break;
  case PointerEvent::Type::Axis:
    if (onTarget) {
      (void)m_input.pointerAxis(
          x, y, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines
      );
    }
    break;
  }
  if (onTarget && m_surface != nullptr) {
    m_surface->requestRedraw();
  }
  return onTarget;
}

std::string GameView::describe() const {
  return isActive() ? "view|open|\n" + m_part->describe() : std::string();
}
