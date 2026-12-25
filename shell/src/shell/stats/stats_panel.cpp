#include "shell/stats/stats_panel.h"

#include "i18n/i18n.h"
#include "render/scene/node.h"
#include "shell/live_activity/stats_pick.h"
#include "shell/panel/panel_manager.h"
#include "system/system_monitor_service.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/graph.h"
#include "ui/controls/label.h"
#include "ui/controls/separator.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <span>
#include <utility>

namespace {

  constexpr const char* kId = "stats";
  const float& kPadding = Tokens::spaceP16;
  const float& kGap = Tokens::spaceP12;
  const float& kLineHeight = Tokens::sizeControlS;
  constexpr float kLineWidth = Style::borderWidth * 1.5F;
  constexpr std::chrono::seconds kSpan{180}; // what the lines show
  constexpr std::size_t kPoints = 90;

  // One value of the history as a line over kSpan. The readings are not evenly spaced: the pill reads less often.
  template <typename Read> std::vector<float> line(std::span<const SystemStats> history, Read read) {
    std::vector<stats_pick::Sample> samples;
    samples.reserve(history.size());
    for (const SystemStats& stats : history) {
      if (stats.sampledAt == std::chrono::steady_clock::time_point{}) {
        continue; // a slot that was never written
      }
      if (const std::optional<double> value = read(stats); value.has_value()) {
        samples.push_back({.at = stats.sampledAt, .share = static_cast<float>(*value / 100.0)});
      }
    }
    // Soon after the start there is less than kSpan to show, and the line shows only that.
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<double> known =
        samples.empty() ? std::chrono::duration<double>(kSpan) : std::chrono::duration<double>(now - samples.front().at);
    return stats_pick::series(samples, now, std::clamp(known, std::chrono::duration<double>(1.0), std::chrono::duration<double>(kSpan)), kPoints);
  }

} // namespace

StatsPanel::StatsPanel(SystemMonitorService* monitor, Hooks hooks, GamePart::Hooks game)
    : m_monitor(monitor), m_hooks(std::move(hooks)), m_game([&game] {
        game.relayout = [] { PanelManager::instance().requestLayout(); };
        return std::move(game);
      }()) {}

StatsPanel::~StatsPanel() { retain(false); }

float StatsPanel::preferredWidth() const {
  return scaled(2.0F * Tokens::componentIslandCenterRestWidth + kPadding); // as wide as the other cards under the pills
}

float StatsPanel::preferredHeight() const { return 12.0F * preferredWidth(); } // the screen ends it

float StatsPanel::contentPadding() const noexcept { return kPadding; }

StatsPanel::Row StatsPanel::addRow(Flex& column, stats_pick::Metric metric, std::string name) {
  const float scale = contentScale();
  Row row{.name = name};
  auto root = ui::column({.out = &row.root, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  row.symbol = std::make_unique<StatsSymbol>(metric, scale); // the one of the pill
  head->addChild(row.symbol->takeRoot());
  const auto word = [scale](Label** out, std::string text, ColorRole color, FontWeight weight, float grow) {
    return ui::label({
        .out = out,
        .text = std::move(text),
        .fontSize = Style::fontSizeBody * scale,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .flexGrow = grow,
    });
  };
  head->addChild(word(nullptr, std::move(name), ColorRole::Label1, FontWeight::SemiBold, 1.0F));
  head->addChild(word(&row.value, {}, ColorRole::Label1, FontWeight::SemiBold, 0.0F));
  head->addChild(word(&row.caption, {}, ColorRole::Label2, FontWeight::Normal, 0.0F));
  row.caption->setFontFeatures("tnum");
  row.value->setFontFeatures("tnum");
  root->addChild(std::move(head));
  auto graph = std::make_unique<Graph>();
  graph->setColor(colorSpecFromRole(ColorRole::Label2));
  graph->setLineWidth(kLineWidth * scale);
  graph->setFillOpacity(0.0F);
  graph->setSize(preferredWidth() - (kPadding + kPadding) * scale, kLineHeight * scale);
  row.graph = static_cast<Graph*>(root->addChild(std::move(graph)));
  column.addChild(std::move(root));
  return row;
}

void StatsPanel::create() {
  const float scale = contentScale();
  auto column = ui::column({.out = &m_column, .align = FlexAlign::Stretch, .gap = kGap * scale});
  column->addChild(m_game.create(scale, preferredWidth() - (kPadding + kPadding) * scale));
  m_gameEnd = column->addChild(ui::separator({}));
  m_processor = addRow(*column, stats_pick::Metric::Cpu, i18n::tr("stats.processor"));
  m_graphics = addRow(*column, stats_pick::Metric::Gpu, i18n::tr("stats.graphics"));
  m_memory = addRow(*column, stats_pick::Metric::Memory, i18n::tr("stats.memory"));

  auto busy = ui::column({.out = &m_busyRow, .align = FlexAlign::Stretch, .gap = kGap * scale});
  busy->addChild(ui::separator({}));
  auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  const auto word = [scale](Label** out, std::string text, ColorRole color, FontWeight weight, float grow) {
    return ui::label({
        .out = out,
        .text = std::move(text),
        .fontSize = Tokens::typeFootnote.size * scale,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .flexGrow = grow,
    });
  };
  line->addChild(word(nullptr, i18n::tr("stats.busiest"), ColorRole::Label2, FontWeight::Medium, 1.0F));
  line->addChild(word(&m_busyName, {}, ColorRole::Label1, FontWeight::SemiBold, 0.0F));
  line->addChild(word(&m_busyValue, {}, ColorRole::Label2, FontWeight::Medium, 0.0F));
  m_busyValue->setFontFeatures("tnum");
  busy->addChild(std::move(line));
  column->addChild(std::move(busy));

  column->addChild(ui::button({
      .text = i18n::tr("stats.open-activity"),
      .variant = ButtonVariant::Tonal,
      .radius = Style::scaledRadius(Tokens::componentTileRadius, scale),
      .height = Tokens::sizeControlM * scale,
      .onClick =
          [this] {
            PanelManager::instance().closePanelById(kId);
            if (m_hooks.openActivity) {
              m_hooks.openActivity();
            }
          },
  }));
  setRoot(std::move(column));
  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }
  sync();
}

void StatsPanel::retain(bool on) {
  if (std::exchange(m_retained, on) == on) {
    return;
  }
  if (m_hooks.watchApps) {
    m_hooks.watchApps(on);
  }
  m_game.watch(on);
  if (m_monitor == nullptr) {
    return;
  }
  if (on) {
    m_monitor->retainCpuTemp();
    m_monitor->retainGpuUsage();
    m_monitor->retainGpuTemp();
    m_monitor->retainSampling();
    return;
  }
  m_monitor->releaseSampling();
  m_monitor->releaseGpuTemp();
  m_monitor->releaseGpuUsage();
  m_monitor->releaseCpuTemp();
}

void StatsPanel::onOpen(std::string_view /*context*/) {
  retain(true);
  m_tick.startRepeating(std::chrono::seconds(1), [] { PanelManager::instance().requestUpdateOnly(); });
}

void StatsPanel::onClose() {
  m_tick.stop();
  retain(false);
  m_game.reset();
  m_gameEnd = nullptr;
  m_column = nullptr;
  m_busyRow = nullptr;
  m_processor = {};
  m_graphics = {};
  m_memory = {};
  clearReleasedRoot();
}

void StatsPanel::show(Row& row, const std::string& value, const std::string& caption, std::vector<float> line) {
  const bool shown = !value.empty();
  row.root->setVisible(shown);
  row.root->setParticipatesInLayout(shown);
  if (!shown) {
    return;
  }
  if (row.value->text() != value || row.caption->text() != caption) {
    row.value->setText(value);
    row.caption->setText(caption);
    row.caption->setVisible(!caption.empty());
    row.caption->setParticipatesInLayout(!caption.empty());
    PanelManager::instance().requestLayout();
  }
  row.symbol->set(line.empty() ? 0.0F : line.back(), false);
  if (const bool history = !m_game.shown(); row.graph->visible() != history) {
    row.graph->setVisible(history);
    row.graph->setParticipatesInLayout(history);
    PanelManager::instance().requestLayout();
  }
  row.graph->setValues(std::move(line));
}

void StatsPanel::sync() {
  if (m_column == nullptr || m_monitor == nullptr) {
    return;
  }
  const SystemStats now = m_monitor->latest();
  m_game.sync(now);
  if (m_gameEnd->visible() != m_game.shown()) {
    m_gameEnd->setVisible(m_game.shown());
    m_gameEnd->setParticipatesInLayout(m_game.shown());
    PanelManager::instance().requestLayout();
  }
  const std::vector<SystemStats> history = m_monitor->history();
  const auto busy = [](double percent) { return i18n::tr("stats.in-use", "percent", std::to_string(std::lround(percent))); };
  // With a sensor the temperature is the value and the load stands beside it; without one the load is the value.
  const auto part = [&](const std::optional<double>& temperature, const std::optional<double>& load) {
    if (temperature.has_value()) {
      return std::pair(std::format("{} °C", std::lround(*temperature)), load.has_value() ? busy(*load) : std::string());
    }
    return std::pair(load.has_value() ? stats_pick::percent(*load) : std::string(), std::string());
  };
  const auto [cpuValue, cpuCaption] = part(
      now.cpuTempAvailable ? now.cpuTempC : std::nullopt,
      now.cpuUsageAvailable ? std::optional(now.cpuUsagePercent) : std::nullopt
  );
  show(m_processor, cpuValue, cpuCaption, line(history, [](const SystemStats& stats) {
         return stats.cpuUsageAvailable ? std::optional(stats.cpuUsagePercent) : std::nullopt;
       }));
  const auto [gpuValue, gpuCaption] = part(now.gpuTempC, now.gpuUsagePercent);
  show(m_graphics, gpuValue, gpuCaption, line(history, [](const SystemStats& stats) { return stats.gpuUsagePercent; }));
  const auto gigabytes = [](std::uint64_t megabytes) { return std::format("{:.1f} GB", static_cast<double>(megabytes) / 1024.0); };
  show(
      m_memory, now.ramTotalMb > 0 ? gigabytes(now.ramUsedMb) : std::string(),
      i18n::tr("stats.of", "total", std::format("{} GB", std::lround(static_cast<double>(now.ramTotalMb) / 1024.0))),
      line(history, [](const SystemStats& stats) {
        return stats.ramTotalMb > 0 ? std::optional(stats.ramUsagePercent) : std::nullopt;
      })
  );

  const std::optional<Busiest> app = m_hooks.busiest && !m_game.shown() ? m_hooks.busiest() : std::nullopt;
  if (m_busyRow->visible() != app.has_value()) {
    m_busyRow->setVisible(app.has_value());
    m_busyRow->setParticipatesInLayout(app.has_value());
    PanelManager::instance().requestLayout();
  }
  if (app.has_value()) {
    const std::string percent = stats_pick::percent(app->cpuPercent);
    if (m_busyName->text() != app->name || m_busyValue->text() != percent) {
      m_busyName->setText(app->name);
      m_busyValue->setText(percent);
      PanelManager::instance().requestLayout();
    }
  }
  PanelManager::instance().requestRedraw();
}

std::string StatsPanel::describe() const {
  if (m_column == nullptr) {
    return "none";
  }
  std::string out = m_game.describe();
  for (const Row* row : {&m_processor, &m_graphics, &m_memory}) {
    if (row->root->visible()) {
      out += std::format("{}{}|{}|{}", out.empty() || out.ends_with('\n') ? "" : "\n", row->name, row->value->text(), row->caption->text());
    }
  }
  if (m_busyRow->visible()) {
    out += std::format("\nbusiest|{}|{}", m_busyName->text(), m_busyValue->text());
  }
  return out;
}

float StatsPanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_column == nullptr) {
    return 0.0F;
  }
  m_column->setSize(contentWidth, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(contentWidth);
  return m_column->measure(renderer, constraints).height;
}

void StatsPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_column == nullptr) {
    return;
  }
  m_column->setSize(width, height);
  m_column->layout(renderer);
}

void StatsPanel::doUpdate(Renderer& renderer) {
  sync();
  m_game.syncGraph(renderer);
  for (Row* row : {&m_processor, &m_graphics, &m_memory}) {
    if (row->graph != nullptr) {
      row->graph->sync(renderer);
    }
  }
}
