#include "shell/bar/widgets/stats_widget.h"

#include "compositors/andromeda/andromeda_games.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/bar/bar_fixed_start.h"
#include "system/system_monitor_service.h"
#include "tokens/bar.h"
#include "tokens/menu.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/surface.h"
#include "wayland/wayland_seat.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>

namespace {

  using stats_pick::Metric;

  constexpr float kEnd = 9.0F;                    // the first symbol to the start of the pill, the last value to its end
  const float& kGap = Tokens::spaceP8;            // between two values of their usual width
  const float& kSymbolGap = Tokens::spaceP4;      // a symbol to its value
  constexpr float kSignGap = 1.0F;                // digits to their sign
  // The same as the live pill on the other side of the clock: a narrower bar has room for one value, then for none.
  constexpr float kNarrowestBar = 1224.0F;
  constexpr float kNarrowestOne = 968.0F;
  constexpr std::chrono::milliseconds kSettle{250}; // the readings of a round take a few milliseconds

  std::string nameOf(Metric metric) { return i18n::tr(stats_pick::nameKey(metric)); }

  // What a reading holds, without the numbers that stand in for a missing sensor.
  stats_pick::Reading readingOf(const SystemStats& stats) {
    return {
        .cpu = stats.cpuUsageAvailable ? std::optional(stats.cpuUsagePercent) : std::nullopt,
        .memoryUsedMb = stats.ramTotalMb > 0 ? std::optional(stats.ramUsedMb) : std::nullopt,
        .memoryTotalMb = stats.ramTotalMb,
        .cpuTemperature = stats.cpuTempAvailable ? stats.cpuTempC : std::nullopt,
        .gpu = stats.gpuUsagePercent,
        .gpuTemperature = stats.gpuTempC,
        .networkBytesPerSecond = stats.netRxBytesPerSec + stats.netTxBytesPerSec,
    };
  }

} // namespace

StatsWidget::StatsWidget(Form form, Services services, wl_output* output, std::string barPosition, Options options)
    : m_form(form), m_services(services), m_output(output), m_barPosition(std::move(barPosition)),
      m_options(std::move(options)), m_game(gameOpen()),
      m_metrics(stats_pick::parse(m_game ? m_options.showInGame : m_options.show)) {
  if (m_services.games != nullptr) {
    m_listener = m_services.games->listen([this] {
      followGame();
      if (m_game) {
        read();
      }
    });
  }
}

StatsWidget::~StatsWidget() {
  if (m_services.games != nullptr) {
    m_services.games->forget(m_listener);
  }
  retain(false);
}

bool StatsWidget::gameOpen() const {
  return m_services.games != nullptr && m_services.games->current().has_value() && !m_options.showInGame.empty();
}

void StatsWidget::useSet(bool game) {
  const bool retained = m_retained;
  retain(false);
  m_game = game;
  m_metrics = stats_pick::parse(game ? m_options.showInGame : m_options.show);
  m_shown.clear();
  m_texts.clear();
  m_hot.clear();
  retain(retained);
  read();
}

void StatsWidget::followGame() {
  if (gameOpen() == m_game || m_area == nullptr) {
    return;
  }
  const auto fade = [this](float to, const Tokens::Spring& spring, std::function<void()> done) {
    const auto apply = [this](float shown) {
      m_valuesShown = shown;
      for (Slot& slot : m_slots) {
        slot.root->setOpacity(std::clamp(shown, 0.0F, 1.0F));
      }
      requestRedraw();
    };
    m_animations->cancelForOwner(m_slots.front().root);
    m_animations->animateSpring(m_valuesShown, to, Style::spring(spring), apply, std::move(done), m_slots.front().root);
    requestRedraw();
  };
  if (m_animations == nullptr || m_paused) {
    useSet(gameOpen());
    return;
  }
  fade(0.0F, Tokens::springFadeOut, [this, fade] {
    if (gameOpen() != m_game) {
      useSet(gameOpen());
    }
    fade(1.0F, Tokens::springFade, {});
  });
}

float StatsWidget::round() const noexcept {
  return Style::scaledRadius(m_form == Form::Pill ? Tokens::radiusR16 : Tokens::radiusR12, m_contentScale);
}

void StatsWidget::create() {
  auto root = ui::inputArea({.out = &m_area});
  m_area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
  m_area->setOnEnter([this](const InputArea::PointerData&) { setHovered(true); });
  m_area->setOnLeave([this] { setHovered(false); });
  m_area->setOnClick([this](const InputArea::PointerData& data) {
    if (data.button == BTN_RIGHT) {
      openMenu();
    } else {
      requestPanelToggle("stats");
    }
  });
  const auto fill = [&](Box*& out, ColorRole color, float opacity) {
    m_area->addChild(ui::box({
        .out = &out,
        .fill = colorSpecFromRole(color),
        .radius = round(),
        .opacity = opacity,
        .configure = [](Box& box) { box.setHitTestVisible(false); },
    }));
  };
  if (m_form != Form::Pill) {
    fill(m_plate, ColorRole::Fill1, 1.0F);
  }
  fill(m_wash, ColorRole::Fill2, 0.0F);
  for (Slot& slot : m_slots) {
    auto value = std::make_unique<Node>();
    value->setHitTestVisible(false);
    value->setVisible(false);
    const auto word = [&](Label*& out, float size, ColorRole color) {
      value->addChild(ui::label({
          .out = &out,
          .fontSize = size * m_contentScale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(color),
          .maxLines = 1,
          .autoScroll = false,
      }));
      out->setFontFeatures("tnum");
    };
    word(slot.word, Tokens::typeCaption.size, ColorRole::Label2);
    word(slot.digits, Style::fontSizeBody, ColorRole::Label1);
    word(slot.sign, Tokens::typeCaption.size, ColorRole::Label2);
    slot.root = m_area->addChild(std::move(value));
  }
  setRoot(std::move(root));
  retain(true);
  read();
}

void StatsWidget::retain(bool on) {
  SystemMonitorService* monitor = m_services.monitor;
  if (monitor == nullptr || std::exchange(m_retained, on) == on) {
    return;
  }
  const auto both = [&](Metric metric, void (SystemMonitorService::*take)(), void (SystemMonitorService::*give)()) {
    // The processor's temperature may stand in for a graphics card without a sensor.
    if (std::ranges::contains(m_metrics, metric)
        || (metric == Metric::CpuTemperature && m_game && std::ranges::contains(m_metrics, Metric::GpuTemperature))) {
      (monitor->*(on ? take : give))();
    }
  };
  both(Metric::CpuTemperature, &SystemMonitorService::retainCpuTemp, &SystemMonitorService::releaseCpuTemp);
  both(Metric::Gpu, &SystemMonitorService::retainGpuUsage, &SystemMonitorService::releaseGpuUsage);
  both(Metric::GpuTemperature, &SystemMonitorService::retainGpuTemp, &SystemMonitorService::releaseGpuTemp);
  if (const bool watch = on && std::ranges::contains(m_metrics, Metric::FrameRate); std::exchange(m_watching, watch) != watch) {
    watch ? m_services.games->watch() : m_services.games->unwatch();
  }
  if (!on) {
    m_tick.stop();
    monitor->releaseResting();
    return;
  }
  monitor->retainResting();
  look();
}

// The readings land on another thread. One look a moment after each is enough; the first share of the processor comes
// with the second reading, a second after the bar.
void StatsWidget::look() {
  if (!m_retained) {
    return;
  }
  const bool onBattery = m_services.upower != nullptr && m_services.upower->state().onBattery;
  const std::chrono::milliseconds pace = SystemMonitorService::restingInterval(onBattery);
  const auto due = std::chrono::ceil<std::chrono::milliseconds>(m_sampledAt - std::chrono::steady_clock::now()) + pace + kSettle;
  m_tick.start(m_sampled ? std::clamp(due, pace / 2, pace + kSettle) : std::chrono::seconds(1), [this] {
    read();
    look();
  });
}

void StatsWidget::setPaused(bool paused) {
  if (std::exchange(m_paused, paused) != paused) {
    retain(!paused);
    if (!paused) {
      read();
    }
  }
}

void StatsWidget::setCovered(bool covered) {
  if (std::exchange(m_covered, covered) == covered || m_area == nullptr) {
    return;
  }
  m_area->setEnabled(!covered);
  const auto apply = [this](float opacity) {
    m_area->setOpacity(std::clamp(opacity, 0.0F, 1.0F));
    requestRedraw();
  };
  if (m_animations == nullptr) {
    apply(covered ? 0.0F : 1.0F);
    return;
  }
  m_animations->cancelForOwner(m_area);
  m_animations->animateSpring(
      m_area->opacity(), covered ? 0.0F : 1.0F, Style::spring(covered ? Tokens::springFadeOut : Tokens::springFade), apply,
      {}, m_area
  );
  requestUpdate();
}

void StatsWidget::read() {
  if (m_services.monitor == nullptr || m_area == nullptr) {
    return;
  }
  const SystemStats stats = m_services.monitor->latest();
  m_sampled = stats.cpuUsageAvailable;
  m_sampledAt = stats.sampledAt;
  stats_pick::Reading reading = readingOf(stats);
  if (m_game && m_services.games->frames()) {
    reading.frameRate = m_services.games->frames()->rate;
  }
  std::vector<Metric> shown;
  std::vector<std::string> usual;
  std::vector<std::string> texts;
  std::vector<TooltipRow> rows;
  for (const Metric picked : m_metrics) {
    // Graphics without a sensor of their own share the processor's heat, as in most laptops.
    const bool shared = m_game && picked == Metric::GpuTemperature && !reading.gpuTemperature
        && !std::ranges::contains(m_shown, picked) && !std::ranges::contains(m_metrics, Metric::CpuTemperature);
    const Metric metric = shared ? Metric::CpuTemperature : picked;
    std::optional<std::string> text = stats_pick::text(metric, reading);
    // The first readings come a moment after the bar, and a graphics card that sleeps says nothing: a value that is on
    // its way or was here before keeps its room.
    if (!text.has_value() && (metric == Metric::Cpu || metric == Metric::Memory || metric == Metric::FrameRate || std::ranges::contains(m_shown, metric))) {
      text = "–";
    }
    if (text.has_value()) {
      shown.push_back(metric);
      usual.push_back(stats_pick::usual(metric, reading));
      rows.push_back({.key = nameOf(metric), .value = *text});
      texts.push_back(*std::move(text));
    }
  }
  std::vector<bool> hot;
  for (std::size_t i = 0; i < shown.size(); ++i) {
    hot.push_back(stats_pick::hot(shown[i], reading, m_slots[i].metric == shown[i] && m_slots[i].hot));
  }
  if (texts == m_texts && shown == m_shown && hot == m_hot) {
    return;
  }
  for (std::size_t i = 0; i < shown.size(); ++i) {
    Slot& slot = m_slots[i];
    if (slot.metric != shown[i]) {
      if (slot.symbolNode != nullptr) {
        slot.root->removeChild(slot.symbolNode);
      }
      slot.metric = shown[i];
      slot.symbol = std::make_unique<StatsSymbol>(shown[i], Tokens::componentBarIcon, m_contentScale);
      slot.symbolNode = slot.root->addChild(slot.symbol->takeRoot());
      slot.word->setText(shown[i] == Metric::GpuTemperature ? "GPU" : "");
    }
    slot.hot = hot[i];
    slot.symbol->set(slot.hot);
    for (Label* label : {slot.word, slot.digits, slot.sign}) {
      const ColorRole quiet = label == slot.digits ? ColorRole::Label1 : ColorRole::Label2;
      label->setColor(colorSpecFromRole(slot.hot ? ColorRole::Warning : quiet));
    }
  }
  m_hot = std::move(hot);
  m_shown = std::move(shown);
  m_usual = std::move(usual);
  m_texts = std::move(texts);
  std::string spoken;
  for (const TooltipRow& row : rows) {
    spoken += (spoken.empty() ? "" : ", ") + row.key + " " + row.value;
  }
  m_area->setAccessible({.role = AccessibleRole::Button, .name = std::move(spoken), .actionName = "press"});
  m_area->setTooltip(std::move(rows));
  requestUpdate();
}

void StatsWidget::doLayout(Renderer& renderer, float containerWidth, float /*containerHeight*/) {
  m_room = containerWidth;
  place(renderer);
}

void StatsWidget::doUpdate(Renderer& renderer) { place(renderer); }

void StatsWidget::place(Renderer& renderer) {
  if (m_area == nullptr) {
    return;
  }
  // On the taskbar its place stays even while it has nothing to say, so Start never moves.
  const bool cell = m_form == Form::Place;
  const bool fits = m_placed && (cell || !m_shown.empty()) && m_room >= kNarrowestOne * m_contentScale;
  m_area->setVisible(fits);
  m_area->setParticipatesInLayout(fits);
  if (!fits) {
    return;
  }
  m_values = cell || m_room >= kNarrowestBar * m_contentScale ? m_shown.size() : 1;
  const float tall = m_form == Form::Pill ? Tokens::sizeControlM
      : m_form == Form::Capsule          ? Tokens::sizeControlS
                                         : Tokens::sizeControlL;
  const float height = std::round(tall * m_contentScale);
  m_height = height;
  const float around = 2.0F * kEnd * m_contentScale + (static_cast<float>(m_values) - 1.0F) * kGap * m_contentScale;
  if (std::vector<std::string> values(m_usual.begin(), m_usual.begin() + static_cast<std::ptrdiff_t>(m_values));
      values != m_measured || m_shown != m_measuredFor) {
    m_usualWidth = 0.0F;
    for (std::size_t i = 0; i < m_values; ++i) {
      m_usualWidth += arrange(renderer, m_slots[i], m_usual[i]);
    }
    m_measured = std::move(values);
    m_measuredFor = m_shown;
  }
  // A cell of the taskbar is one of its equal places, with the gap to the next one behind it.
  const float width = cell ? std::round(bar_fixed_start::kPlace * m_contentScale) : std::ceil(m_usualWidth + around);
  m_area->setSize(cell ? width + std::round(bar_fixed_start::kGap * m_contentScale) : width, height);
  for (Box* box : {m_plate, m_wash}) {
    if (box != nullptr) {
      box->setSize(width, height);
    }
  }
  std::vector<float> widths;
  for (std::size_t i = 0; i < m_slots.size(); ++i) {
    Slot& slot = m_slots[i];
    slot.root->setVisible(i < m_values);
    if (i < m_values) {
      widths.push_back(arrange(renderer, slot, m_texts[i]));
    }
  }
  const float end = kEnd * m_contentScale;
  const std::vector<float> at =
      cell ? stats_pick::evenPlaces(widths, end, width) : stats_pick::places(widths, end, width - end);
  for (std::size_t i = 0; i < m_values; ++i) {
    m_slots[i].root->setPosition(at[i], 0.0F);
    m_slots[i].root->setSize(widths[i], height);
  }
}

float StatsWidget::arrange(Renderer& renderer, Slot& slot, const std::string& text) {
  const float height = m_height;
  const auto [digits, sign] = stats_pick::split(text);
  slot.symbolNode->setPosition(0.0F, std::round((height - slot.symbol->height()) * 0.5F));
  float x = slot.symbol->width() + std::round(kSymbolGap * m_contentScale);
  const bool degrees = sign == "°"; // its own small mark already
  slot.sign->setFontSize((degrees ? Style::fontSizeBody : Tokens::typeCaption.size) * m_contentScale);
  slot.digits->setText(digits);
  slot.sign->setText(sign);
  for (Label* label : {slot.word, slot.digits, slot.sign}) {
    label->measure(renderer);
  }
  const float top = std::floor((height - slot.digits->height()) * 0.5F);
  // One baseline for the three.
  const auto place = [&](Label& label) {
    label.setPosition(x, std::round(top + slot.digits->baselineOffset() - label.baselineOffset()));
    x += label.width();
  };
  if (!slot.word->text().empty()) {
    place(*slot.word);
    x += std::round(kSymbolGap * m_contentScale);
  }
  place(*slot.digits);
  if (!sign.empty()) {
    x += degrees ? 0.0F : kSignGap * m_contentScale;
    place(*slot.sign);
  }
  return x;
}

void StatsWidget::setHovered(bool hovered) {
  const float to = hovered ? 1.0F : 0.0F;
  const auto apply = [this](float shown) {
    m_washShown = shown;
    m_wash->setOpacity(std::clamp(shown, 0.0F, 1.0F));
    requestRedraw();
  };
  if (m_animations == nullptr) {
    apply(to);
    return;
  }
  m_animations->cancelForOwner(m_wash);
  m_animations->animateSpring(
      m_washShown, to, Style::spring(hovered ? Tokens::springFade : Tokens::springFadeOut), apply, {}, m_wash
  );
  requestRedraw();
}

const Node* StatsWidget::panelSource(std::string_view panelId) const { return panelId == "stats" ? root() : nullptr; }

std::string StatsWidget::describe() const {
  if (m_paused) {
    return "paused";
  }
  std::string out;
  for (const std::string& text : m_texts) {
    out += (out.empty() ? "" : "|") + text;
  }
  return out.empty() ? "-" : out;
}

bool StatsWidget::onPointerEvent(const PointerEvent& event) {
  if (m_menu == nullptr || !m_menu->isOpen()) {
    return false;
  }
  const bool consumed = m_menu->onPointerEvent(event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    m_menu->close();
    return true;
  }
  return consumed;
}

// A row for each value. With three showing, the others wait until one of them is off: the pill never swaps out a value
// that shows. A temperature without a sensor cannot be picked and does not count.
void StatsWidget::openMenu() {
  Surface* surface = m_services.platform.wayland().pointerSurface();
  if (m_services.renderContext == nullptr
      || m_services.platform.layerSurfaceFor(WaylandSurface::wlOf(surface)) == nullptr) {
    return;
  }
  const bool full = m_shown.size() >= stats_pick::kMost;
  std::vector<ContextMenuControlEntry> entries;
  entries.push_back({.id = 0, .label = i18n::tr(full ? "stats.menu.full" : m_game ? "stats.menu.pick-game" : "stats.menu.pick"), .enabled = false, .header = true});
  for (const stats_pick::Name& name : stats_pick::names(m_game)) {
    const bool missing = name.metric == Metric::CpuTemperature && !std::ranges::contains(m_shown, name.metric)
        && std::ranges::contains(m_metrics, name.metric);
    const bool on = !missing && std::ranges::contains(m_metrics, name.metric);
    entries.push_back({
        .id = static_cast<std::int32_t>(name.metric) + 1,
        .label = nameOf(name.metric),
        .enabled = !missing && (on ? m_shown.size() > 1 : !full),
        .checkmark = true,
        .toggleState = on ? 1 : 0,
    });
  }
  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(m_services.platform.wayland(), *m_services.renderContext);
  }
  m_menu->setShadowConfig(shadowSettings(m_services.config.config()));
  m_menu->setOnActivate([this](const ContextMenuControlEntry& entry) {
    if (entry.id > 0) {
      pick(static_cast<Metric>(entry.id - 1));
    }
  });
  ContextMenuPopupRequest request{
      .entries = std::move(entries),
      .minMenuWidth = Tokens::componentMenuMinWidth * m_contentScale,
      .maxMenuWidth = Tokens::componentMenuMaxWidth * m_contentScale,
      .parent = PopupParent{.surface = surface, .output = m_services.platform.wayland().outputId(m_output)},
  };
  placeMenu(request, *m_area, m_barPosition);
  m_menu->open(std::move(request));
}

// A new value goes after the ones that show. The write rebuilds the bar and this widget with it, so it waits for the
// menu's own press to end.
void StatsWidget::pick(Metric metric) {
  std::vector<std::string> keys;
  for (const Metric shown : m_metrics) {
    if (shown != metric) {
      keys.emplace_back(stats_pick::keyOf(shown));
    }
  }
  if (!std::ranges::contains(m_metrics, metric)) {
    // One without a reading gives its room to the new one.
    if (keys.size() >= stats_pick::kMost) {
      const auto silent = std::ranges::find_if(m_metrics, [this](Metric each) { return !std::ranges::contains(m_shown, each); });
      if (silent == m_metrics.end()) {
        return;
      }
      std::erase(keys, stats_pick::keyOf(*silent));
    }
    keys.emplace_back(stats_pick::keyOf(metric));
  }
  DeferredCall::callLater(
      [&config = m_services.config, path = std::vector<std::string>{"widget", std::string(configName()), m_game ? "game_values" : "values"},
       keys = std::move(keys)] mutable { (void)config.setOverride(path, std::move(keys)); }
  );
}
