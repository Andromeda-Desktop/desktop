#include "shell/stats/stats_panel.h"

#include "dbus/power/power_profiles_service.h"
#include "i18n/i18n.h"
#include "render/scene/node.h"
#include "shell/live_activity/stats_pick.h"
#include "shell/live_activity/stats_symbol.h"
#include "shell/panel/panel_manager.h"
#include "shell/stats/stats_card.h"
#include "system/system_monitor_service.h"
#include "tokens/island_center.h"
#include "ui/app_icon.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/graph.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/separator.h"
#include "ui/letter_icon.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/memory_text.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <memory>
#include <span>
#include <utility>

namespace {

  constexpr const char* kId = "stats";
  const float& kPadding = Tokens::spaceP20;
  constexpr float kLineWidth = Style::borderWidth * 2.0F;
  constexpr float kAreaOpacity = 0.35F;
  constexpr std::chrono::seconds kSpan{60}; // what the line shows
  constexpr std::size_t kPoints = 60;

  // The processor's load over kSpan. The readings are not evenly spaced: the pill reads less often.
  std::vector<float> loadLine(std::span<const SystemStats> history) {
    std::vector<stats_pick::Sample> samples;
    samples.reserve(history.size());
    for (const SystemStats& stats : history) {
      // A slot that was never written has no time.
      if (stats.sampledAt != std::chrono::steady_clock::time_point{} && stats.cpuUsageAvailable) {
        samples.push_back({.at = stats.sampledAt, .share = static_cast<float>(stats.cpuUsagePercent / 100.0)});
      }
    }
    // Soon after the start there is less than kSpan to show, and the line starts level.
    return stats_pick::series(samples, std::chrono::steady_clock::now(), kSpan, kPoints);
  }

  std::unique_ptr<Label>
  word(Label** out, std::string text, float size, ColorRole color, FontWeight weight, float grow = 0.0F) {
    auto label = ui::label({
        .out = out,
        .text = std::move(text),
        .fontSize = size,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .flexGrow = grow,
    });
    label->setFontFeatures("tnum");
    return label;
  }

  std::string heatWord(double celsius) {
    switch (stats_card::heat(celsius)) {
    case stats_card::Heat::Cool: return i18n::tr("stats.cool");
    case stats_card::Heat::Warm: return i18n::tr("stats.warm");
    case stats_card::Heat::Hot: return i18n::tr("stats.hot");
    }
    return {};
  }

} // namespace

StatsPanel::StatsPanel(SystemMonitorService* monitor, Hooks hooks, GamePart::Hooks game)
    : m_monitor(monitor), m_hooks(std::move(hooks)), m_game([&game] {
        game.relayout = [] { PanelManager::instance().requestLayout(); };
        return std::move(game);
      }()) {}

StatsPanel::~StatsPanel() { retain(false); }

float StatsPanel::preferredWidth() const {
  return scaled(2.0F * (Tokens::componentIslandCenterRestWidth + Tokens::spaceP16));
}

float StatsPanel::preferredHeight() const { return 12.0F * preferredWidth(); } // the screen ends it

float StatsPanel::contentPadding() const noexcept { return kPadding; }

std::unique_ptr<Flex> StatsPanel::createHead(float width) {
  const float scale = contentScale();
  const float body = Style::fontSizeBody * scale;
  auto head = ui::column({.out = &m_head, .align = FlexAlign::Stretch});
  head->addChild(word(nullptr, i18n::tr("stats.this-computer"), body, ColorRole::Label2, FontWeight::Medium));
  auto now = ui::row({.align = FlexAlign::End, .gap = Tokens::spaceP8 * scale});
  now->addChild(word(&m_large, {}, Tokens::typeDisplay.size * scale, ColorRole::Label1, FontWeight::Bold));
  // The small words stand on the baseline of the large value.
  const auto onBaseline = [scale](std::unique_ptr<Label> label, float grow) {
    auto box = ui::column({.align = FlexAlign::Stretch, .flexGrow = grow});
    box->setPadding(0.0F, 0.0F, (Tokens::spaceP4 + Tokens::spaceP2) * scale, 0.0F);
    box->addChild(std::move(label));
    return box;
  };
  now->addChild(onBaseline(word(&m_word, {}, body, ColorRole::Label1, FontWeight::Medium), 1.0F));
  now->addChild(onBaseline(word(&m_draw, {}, body, ColorRole::Label2, FontWeight::Medium), 0.0F));
  head->addChild(std::move(now));

  auto below = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale});
  below->setPadding(Tokens::spaceP8 * scale, 0.0F, 0.0F, 0.0F);
  auto graph = std::make_unique<Graph>();
  graph->setColor(colorSpecFromRole(ColorRole::Label1));
  graph->setLineWidth(kLineWidth * scale);
  graph->setFillOpacity(kAreaOpacity);
  graph->setSize(width, (Tokens::sizeControlL + Tokens::spaceP4) * scale);
  m_history = static_cast<Graph*>(below->addChild(std::move(graph)));
  below->addChild(word(
      nullptr, i18n::tr("stats.history"), Tokens::typeFootnote.size * scale, ColorRole::Label2, FontWeight::Medium
  ));
  head->addChild(std::move(below));
  return head;
}

std::unique_ptr<Flex> StatsPanel::createPieces() {
  const float scale = contentScale();
  auto row = ui::row({.out = &m_pieces, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
  const auto add = [&](Piece& piece, stats_pick::Metric metric, std::string name) {
    piece = {.name = name};
    auto root = ui::column({
        .out = &piece.root,
        .align = FlexAlign::Stretch,
        .gap = Tokens::spaceP4 * scale,
        .fill = colorSpecFromRole(ColorRole::Fill1),
        .radius = Style::scaledRadius(Tokens::radiusR12, scale),
    });
    root->setPadding(
        Tokens::spaceP8 * scale, Tokens::spaceP8 * scale, Tokens::spaceP12 * scale, Tokens::spaceP8 * scale
    );
    auto title = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale});
    title->addChild(ui::glyph({
        .glyph = StatsSymbol::glyphName(metric),
        .glyphSize = Tokens::sizeSymbolInline * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
    }));
    title->addChild(word(
        nullptr, std::move(name), Tokens::typeFootnote.size * scale, ColorRole::Label2, FontWeight::Medium, 1.0F
    ));
    root->addChild(std::move(title));
    root->addChild(word(&piece.value, {}, Tokens::typeTitle2.size * scale, ColorRole::Label1, FontWeight::Bold));
    // A row and a box, so that the level starts on the right in a right-to-left language.
    auto level = ui::row({
        .out = &piece.level,
        .fill = colorSpecFromRole(ColorRole::Fill2),
        .radius = Tokens::spaceP2 * scale,
        .height = Tokens::spaceP4 * scale,
    });
    level->addChild(ui::box({
        .out = &piece.fill,
        .fill = colorSpecFromRole(ColorRole::Label1),
        .radius = Tokens::spaceP2 * scale,
        .width = 0.0F,
        .height = Tokens::spaceP4 * scale,
    }));
    root->addChild(std::move(level));
    row->addChild(std::move(root));
  };
  add(m_processor, stats_pick::Metric::Cpu, i18n::tr("stats.processor"));
  add(m_graphics, stats_pick::Metric::Gpu, i18n::tr("stats.graphics"));
  add(m_memory, stats_pick::Metric::Memory, i18n::tr("stats.memory"));
  m_pieceCount = 0;
  return row;
}

std::unique_ptr<Flex> StatsPanel::createPower() {
  const float scale = contentScale();
  auto power = ui::column({.out = &m_power, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  const float size = Style::fontSizeBody * scale;
  head->addChild(word(nullptr, i18n::tr("stats.power"), size, ColorRole::Label2, FontWeight::SemiBold));
  auto why = word(&m_powerWhy, {}, size, ColorRole::Label2, FontWeight::Medium, 1.0F);
  m_powerWhy->setTextAlign(TextAlign::End);
  head->addChild(std::move(why));
  power->addChild(std::move(head));
  power->addChild(ui::segmented({
      .out = &m_mode,
      .scale = scale,
      .equalSegmentWidths = true,
      .onChange =
          [this](std::size_t index) {
            PowerProfilesService* profiles = m_hooks.profiles ? m_hooks.profiles() : nullptr;
            if (!m_syncing && profiles != nullptr && index < m_modes.size()) {
              (void)profiles->setActiveProfile(m_modes[index]);
            }
          },
  }));
  m_modes.clear();
  return power;
}

std::unique_ptr<Flex> StatsPanel::createApps() {
  const float scale = contentScale();
  const float size = Style::fontSizeBody * scale;
  auto list = ui::column({.out = &m_appList, .align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * scale});
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  head->addChild(word(nullptr, i18n::tr("stats.most"), size, ColorRole::Label2, FontWeight::SemiBold, 1.0F));
  head->addChild(word(nullptr, i18n::tr("stats.memory"), size, ColorRole::Label2, FontWeight::Medium));
  list->addChild(std::move(head));
  for (AppRow& row : m_apps) {
    row = {};
    auto root = ui::row({
        .out = &row.root,
        .align = FlexAlign::Center,
        .gap = Tokens::spaceP12 * scale,
        .minHeight = Tokens::sizeControlM * scale,
    });
    auto room = std::make_unique<Node>();
    room->setSize(Tokens::sizeControlS * scale, Tokens::sizeControlS * scale);
    row.iconRoom = root->addChild(std::move(room));
    root->addChild(word(&row.name, {}, size, ColorRole::Label1, FontWeight::Medium, 1.0F));
    const auto column = [&](Label** out, float width, ColorRole color) {
      auto label = word(out, {}, size, color, FontWeight::Medium);
      label->setMinWidth(width * scale);
      label->setTextAlign(TextAlign::End);
      root->addChild(std::move(label));
    };
    column(&row.cpu, Tokens::spaceP40, ColorRole::Label2);
    column(&row.memory, Tokens::spaceP64, ColorRole::Label1);
    list->addChild(std::move(root));
  }
  return list;
}

void StatsPanel::create() {
  const float scale = contentScale();
  const float width = preferredWidth() - (kPadding + kPadding) * scale;
  auto column = ui::column({.out = &m_column, .align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
  column->addChild(m_game.create(scale, width));
  m_gameEnd = column->addChild(ui::separator({}));
  column->addChild(createHead(width));
  column->addChild(createPieces());
  column->addChild(createPower());
  auto end = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale});
  end->addChild(createApps());
  end->addChild(ui::button({
      .text = i18n::tr("stats.open-activity"),
      .variant = ButtonVariant::Tonal,
      .radius = Tokens::sizeControlL * 0.5F * scale,
      .height = Tokens::sizeControlL * scale,
      .onClick =
          [this] {
            PanelManager::instance().closePanelById(kId);
            if (m_hooks.openActivity) {
              m_hooks.openActivity();
            }
          },
  }));
  column->addChild(std::move(end));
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
  m_head = nullptr;
  m_large = nullptr;
  m_word = nullptr;
  m_draw = nullptr;
  m_history = nullptr;
  m_pieces = nullptr;
  m_processor = {};
  m_graphics = {};
  m_memory = {};
  m_power = nullptr;
  m_powerWhy = nullptr;
  m_mode = nullptr;
  m_modes.clear();
  m_appList = nullptr;
  m_apps = {};
  clearReleasedRoot();
}

void StatsPanel::setText(Label* label, const std::string& text) {
  if (label->text() != text) {
    label->setText(text);
    PanelManager::instance().requestLayout();
  }
}

void StatsPanel::setShown(Node* node, bool shown) {
  if (node->visible() != shown || node->participatesInLayout() != shown) {
    node->setVisible(shown);
    node->setParticipatesInLayout(shown);
    PanelManager::instance().requestLayout();
  }
}

void StatsPanel::syncHead(const SystemStats& now) {
  const std::optional<double> temperature = now.cpuTempAvailable ? now.cpuTempC : std::nullopt;
  const std::string load = now.cpuUsageAvailable ? stats_pick::percent(now.cpuUsagePercent) : std::string("–");
  setText(m_large, temperature ? stats_pick::degrees(*temperature) : load);
  setText(m_word, temperature ? heatWord(*temperature) : std::string());
  const std::optional<double> watts = m_hooks.batteryDraw ? m_hooks.batteryDraw() : std::nullopt;
  setText(m_draw, watts ? std::format("{} W", std::lround(*watts)) : std::string());
  m_history->setValues(loadLine(m_monitor->history()));
}

void StatsPanel::syncPieces(const SystemStats& now) {
  const float scale = contentScale();
  m_hasGraphics = m_hasGraphics || now.gpuUsageAvailable;
  const auto share = [](const std::optional<double>& percent) {
    return percent ? std::optional(std::clamp(*percent / 100.0, 0.0, 1.0)) : std::nullopt;
  };
  struct Read {
    Piece* piece;
    bool present;
    std::string value;
    std::optional<double> level;
  };
  const std::optional<double> cpu = now.cpuUsageAvailable ? std::optional(now.cpuUsagePercent) : std::nullopt;
  const bool memory = now.ramTotalMb > 0;
  const std::array<Read, 3> reads{{
      {&m_processor, cpu.has_value(), cpu ? stats_pick::percent(*cpu) : std::string(), share(cpu)},
      {&m_graphics, m_hasGraphics, now.gpuUsagePercent ? stats_pick::percent(*now.gpuUsagePercent) : std::string("–"),
       share(now.gpuUsagePercent)},
      {&m_memory, memory,
       memory ? std::format("{} GB", std::lround(static_cast<double>(now.ramUsedMb) / 1024.0)) : std::string(),
       memory ? share(now.ramUsagePercent) : std::nullopt},
  }};
  const auto count = static_cast<std::size_t>(std::ranges::count(reads, true, &Read::present));
  const float width = preferredWidth() - (kPadding + kPadding) * scale;
  const float gap = Tokens::spaceP8 * scale;
  const float each = count > 0 ? std::floor((width - gap * static_cast<float>(count - 1)) / static_cast<float>(count)) : 0.0F;
  setShown(m_pieces, count > 0);
  for (const Read& read : reads) {
    Piece& piece = *read.piece;
    setShown(piece.root, read.present);
    if (!read.present) {
      continue;
    }
    if (count != m_pieceCount) {
      piece.root->setMinWidth(each);
      piece.root->setMaxWidth(each);
      PanelManager::instance().requestLayout();
    }
    setText(piece.value, read.value);
    const float filled = std::round((each - 2.0F * Tokens::spaceP8 * scale) * static_cast<float>(read.level.value_or(0.0)));
    if (piece.fill->width() != filled) {
      piece.fill->setSize(filled, Tokens::spaceP4 * scale);
      PanelManager::instance().requestLayout();
    }
  }
  m_pieceCount = count;
}

void StatsPanel::syncPower() {
  PowerProfilesService* profiles = m_hooks.profiles ? m_hooks.profiles() : nullptr;
  std::vector<std::string> modes;
  if (profiles != nullptr) {
    for (const std::string_view mode : powerProfileOrder()) {
      if (std::ranges::contains(profiles->profiles(), mode)) {
        modes.emplace_back(mode);
      }
    }
    for (const std::string& mode : profiles->profiles()) {
      if (!std::ranges::contains(modes, mode)) {
        modes.push_back(mode);
      }
    }
  }
  setShown(m_power, !modes.empty());
  if (modes.empty()) {
    return;
  }
  m_syncing = true;
  if (modes != m_modes) {
    m_modes = std::move(modes);
    m_mode->clearOptions();
    for (const std::string& mode : m_modes) {
      m_mode->addOption(profileLabel(mode));
    }
    setText(
        m_powerWhy,
        std::ranges::contains(m_modes, "power-saver")
            ? i18n::tr("stats.saver-why", "mode", profileLabel("power-saver"))
            : std::string()
    );
    PanelManager::instance().requestLayout();
  }
  const auto active = static_cast<std::size_t>(std::ranges::find(m_modes, profiles->activeProfile()) - m_modes.begin());
  if (active >= m_modes.size()) {
    m_mode->clearSelection();
  } else if (m_mode->selectedIndex() != active) {
    m_mode->setSelectedIndex(active);
  }
  m_syncing = false;
}

void StatsPanel::syncApps() {
  const std::vector<App> apps = m_hooks.busiest ? m_hooks.busiest() : std::vector<App>{};
  setShown(m_appList, !apps.empty());
  const float scale = contentScale();
  const float size = Tokens::sizeControlS * scale;
  for (std::size_t i = 0; i < m_apps.size(); ++i) {
    AppRow& row = m_apps[i];
    setShown(row.root, i < apps.size());
    if (i >= apps.size()) {
      continue;
    }
    const App& app = apps[i];
    setText(row.name, app.name);
    setText(row.cpu, stats_pick::percent(app.cpuPercent));
    setText(row.memory, memoryText(app.memoryBytes));
    const int px = static_cast<int>(std::ceil(size));
    std::string path = app.icon.empty() ? std::string() : m_icons.resolve(app.icon, px);
    if (path.empty()) {
      path = app.isApp ? letter_icon::source(app.name) : m_icons.resolve("application-x-executable", px);
    }
    if (path != row.iconPath) {
      if (row.icon != nullptr) {
        row.iconRoom->removeChild(row.icon);
      }
      row.iconPath = path;
      row.icon = row.iconRoom->addChild(std::make_unique<AppIconNode>(path, size));
      PanelManager::instance().requestLayout();
    }
  }
}

void StatsPanel::sync() {
  if (m_column == nullptr || m_monitor == nullptr) {
    return;
  }
  const SystemStats now = m_monitor->latest();
  m_game.sync(now);
  const bool game = m_game.shown();
  setShown(m_gameEnd, game);
  setShown(m_head, !game);
  if (!game) {
    syncHead(now);
  }
  syncPieces(now);
  if (game) {
    setShown(m_power, false);
    setShown(m_appList, false);
  } else {
    syncPower();
    syncApps();
  }
  PanelManager::instance().requestRedraw();
}

std::string StatsPanel::describe() const {
  if (m_column == nullptr) {
    return "none";
  }
  std::string out = m_game.describe();
  const auto line = [&out](std::string_view name, std::string_view value, std::string_view caption) {
    out += std::format("{}{}|{}|{}", out.empty() || out.ends_with('\n') ? "" : "\n", name, value, caption);
  };
  if (m_head->visible()) {
    line(i18n::tr("stats.this-computer"), m_large->text(), m_word->text());
    if (!m_draw->text().empty()) {
      line("draw", m_draw->text(), "");
    }
  }
  for (const Piece* piece : {&m_processor, &m_graphics, &m_memory}) {
    if (piece->root->visible()) {
      line(piece->name, piece->value->text(), "");
    }
  }
  if (m_power->visible()) {
    const std::size_t selected = m_mode->selectedIndex();
    line("power", selected < m_modes.size() ? m_modes[selected] : std::string(), "");
  }
  if (m_appList->visible()) {
    for (const AppRow& row : m_apps) {
      if (row.root->visible()) {
        line("app", row.name->text(), std::format("{}|{}", row.cpu->text(), row.memory->text()));
      }
    }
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
  if (m_history != nullptr) {
    m_history->sync(renderer);
  }
}
