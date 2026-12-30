#include "shell/stats/game_part.h"

#include "compositors/andromeda/andromeda_games.h"
#include "i18n/i18n.h"
#include "pipewire/pipewire_service.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "system/game_tools.h"
#include "system/system_monitor_service.h"
#include "tokens/button.h"
#include "tokens/tile.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/graph.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <utility>

namespace {

  constexpr std::size_t kStutters = 8; // dots; more than that is a slow game, which the line shows as well
  constexpr float kLineWidth = Style::borderWidth * 1.5F;
  constexpr std::chrono::seconds kSure{4}; // to press Close a second time

  std::unique_ptr<Label> word(Label** out, std::string text, float size, ColorRole color, FontWeight weight, float grow = 0.0F) {
    return ui::label({
        .out = out,
        .text = std::move(text),
        .fontSize = size,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .flexGrow = grow,
    });
  }

  std::vector<game_tools::Stream> streamsOf(const AudioState& state) {
    std::vector<game_tools::Stream> streams;
    for (const AudioNode& node : state.programOutputs) {
      streams.push_back(
          {.id = node.id, .pid = node.processId, .names = {node.applicationId, node.applicationBinary, node.applicationName}}
      );
    }
    return streams;
  }

} // namespace

std::unique_ptr<Flex> GamePart::volumeRow(Volume& volume, const char* glyph, std::string name) {
  const bool card = m_look == Look::Card;
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * m_scale});
  head->addChild(ui::glyph(
      {.glyph = glyph, .glyphSize = Tokens::sizeSymbolInline * m_scale, .color = colorSpecFromRole(ColorRole::Label2)}
  ));
  auto label = word(nullptr, name, Style::fontSizeBody * m_scale, ColorRole::Label1, FontWeight::Medium);
  if (card) {
    label->setMinWidth(m_width / 4.0F); // the two sliders begin at the same place
  }
  head->addChild(std::move(label));
  auto slider = ui::slider({
      .out = &volume.slider,
      .minValue = 0.0,
      .maxValue = 100.0,
      .step = 1.0,
      .controlHeight = Tokens::sizeControlS * m_scale,
      .wheelAdjustEnabled = true,
      .flexGrow = card ? 1.0F : 0.0F,
      .onValueChanged =
          [this, &volume](double value) {
            if (m_syncing) {
              return; // shows what is so; only a hand changes a volume
            }
            for (const std::uint32_t id : volume.streams) {
              m_hooks.audio->setProgramOutputVolume(id, static_cast<float>(value / 100.0));
            }
          },
  });
  if (InputArea* area = volume.slider->inputArea(); area != nullptr) {
    area->accessibleState().name = std::move(name);
  }
  if (card) {
    head->addChild(std::move(slider));
    volume.row = head.get();
    return head;
  }
  auto column = ui::column({.out = &volume.row, .align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * m_scale});
  column->addChild(std::move(head));
  column->addChild(std::move(slider));
  return column;
}

GamePart::Parts GamePart::createParts(Look look, float scale, float width) {
  m_look = look;
  m_scale = scale;
  m_width = width;
  const bool card = look == Look::Card;
  Parts parts;
  const float body = Style::fontSizeBody * scale;
  const float small = Tokens::typeFootnote.size * scale;

  parts.title = ui::column({.align = FlexAlign::Stretch});
  parts.title->addChild(
      card ? word(&m_title, {}, small, ColorRole::Label2, FontWeight::Medium)
           : word(&m_title, {}, Style::fontSizeTitle * scale, ColorRole::Label1, FontWeight::SemiBold)
  );

  // What it does now. Beside the game the column is narrow, and the words stand under the number.
  auto speed = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale});
  auto rate = word(&m_rate, {}, (card ? Style::fontSizeHeader : Tokens::typeLarge.size) * scale, ColorRole::Label1, FontWeight::Bold);
  auto low = word(&m_low, {}, body, ColorRole::Label1, FontWeight::SemiBold);
  m_rate->setFontFeatures("tnum");
  m_low->setFontFeatures("tnum");
  if (card) {
    auto now = ui::row({.align = FlexAlign::End, .gap = Tokens::spaceP8 * scale});
    now->addChild(std::move(rate));
    now->addChild(word(nullptr, i18n::tr("stats.game.rate"), body, ColorRole::Label2, FontWeight::Medium, 1.0F));
    now->addChild(std::move(low));
    speed->addChild(std::move(now));
  } else {
    speed->addChild(std::move(rate));
    speed->addChild(word(nullptr, i18n::tr("stats.game.rate"), body, ColorRole::Label2, FontWeight::Medium));
    speed->addChild(std::move(low));
  }

  auto line = std::make_unique<Node>();
  line->setSize(width, Tokens::sizeControlS * scale);
  auto graph = std::make_unique<Graph>();
  graph->setColor(colorSpecFromRole(ColorRole::Label2));
  graph->setLineWidth(kLineWidth * scale);
  graph->setFillOpacity(0.0F);
  graph->setSize(width, Tokens::sizeControlS * scale);
  m_graph = static_cast<Graph*>(line->addChild(std::move(graph)));
  const float dot = Tokens::spaceP4 * scale;
  for (std::size_t i = 0; i < kStutters; ++i) {
    m_stutters.push_back(static_cast<Box*>(line->addChild(ui::box({
        .fill = colorSpecFromRole(ColorRole::Warning),
        .radius = dot / 2.0F,
        .width = dot,
        .height = dot,
        .visible = false,
    }))));
  }
  m_line = speed->addChild(std::move(line));
  speed->addChild(word(&m_holds, {}, small, ColorRole::Label2, FontWeight::Medium));
  if (!card) {
    m_holds->setMaxLines(2);
  }
  parts.speed = std::move(speed);

  auto limit = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
  auto limitHead = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  limitHead->addChild(word(nullptr, i18n::tr("stats.game.limit"), body, ColorRole::Label1, FontWeight::SemiBold, 1.0F));
  limitHead->addChild(word(nullptr, i18n::tr("stats.game.limit-why"), small, ColorRole::Label2, FontWeight::Medium));
  limit->addChild(std::move(limitHead));
  limit->addChild(ui::segmented({
      .out = &m_limit,
      .options = std::vector<ui::SegmentedOption>{{.label = i18n::tr("stats.game.off")}},
      .selectedIndex = 0U,
      .scale = scale,
      .equalSegmentWidths = true,
      .onChange =
          [this](std::size_t index) {
            if (!m_syncing && index <= m_steps.size()) {
              m_hooks.games->setLimit(index == 0 ? 0.0 : static_cast<double>(m_steps[index - 1]));
            }
          },
  }));
  parts.limit = std::move(limit);

  parts.sound = ui::column({.out = &m_sound, .align = FlexAlign::Stretch, .gap = (card ? Tokens::spaceP12 : Tokens::spaceP16) * scale});
  if (m_hooks.audio != nullptr) {
    parts.sound->addChild(volumeRow(m_game, "device-gamepad-2", i18n::tr("stats.game.volume")));
    parts.sound->addChild(volumeRow(m_voice, "headphones", i18n::tr("stats.game.voice")));
  }

  parts.own = ownRows();

  // Four things to do, each a press away.
  auto tools = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale});
  const auto tool = [&](Button** out, const char* glyph, std::string text, std::function<void()> press) {
    return ui::button({
        .out = out,
        .text = std::move(text),
        .glyph = glyph,
        .fontSize = card ? small : body,
        .glyphSize = Tokens::sizeSymbol * scale,
        .variant = ButtonVariant::Tonal,
        .paddingH = (card ? Tokens::spaceP4 : Tokens::spaceP12) * scale,
        .gap = (card ? Tokens::spaceP4 : Tokens::spaceP8) * scale,
        .radius = (card ? Tokens::componentTileRadius : Tokens::componentButtonHeightM * 0.5F) * scale,
        .height = card ? Tokens::sizeControlL * scale * 1.25F : Tokens::componentButtonHeightM * scale,
        .flexGrow = card ? 1.0F : 0.0F,
        .onClick = std::move(press),
        .configure =
            [card](Button& button) {
              if (card) {
                button.setDirection(FlexDirection::Vertical);
              }
            },
    });
  };
  tools->addChild(tool(nullptr, "screenshot", i18n::tr("stats.game.screenshot"), m_hooks.screenshot));
  if (m_hooks.record) {
    tools->addChild(tool(&m_record, "player-record", i18n::tr("stats.game.record"), m_hooks.record));
  }
  if (m_hooks.audio != nullptr) {
    tools->addChild(tool(&m_mic, "microphone", i18n::tr("stats.game.mic-on"), [this] {
      if (const AudioNode* source = m_hooks.audio->defaultSource(); source != nullptr) {
        m_hooks.audio->setMicMuted(!source->muted);
      }
    }));
  }
  parts.tools = std::move(tools);
  parts.close = tool(&m_close, "x", i18n::tr("stats.game.close"), [this] {
    const auto& game = m_hooks.games->current();
    if (!game) {
      return;
    }
    // Many games close without asking to save.
    if (!std::exchange(m_closing, true)) {
      m_close->setText(i18n::tr("stats.game.close-sure"));
      m_close->setVariant(ButtonVariant::Destructive);
      m_closeTimer.start(kSure, [this] {
        m_closing = false;
        if (m_close != nullptr) {
          m_close->setText(i18n::tr("stats.game.close"));
          m_close->setVariant(ButtonVariant::Tonal);
          m_hooks.relayout();
        }
      });
      m_hooks.relayout();
      return;
    }
    m_hooks.closeWindow(game->id);
  });
  return parts;
}

std::unique_ptr<Flex> GamePart::ownRows() {
  const float body = Style::fontSizeBody * m_scale;
  const bool card = m_look == Look::Card;
  auto column = ui::column({.out = &m_own, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * m_scale});
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * m_scale});
  head->addChild(word(nullptr, i18n::tr("stats.game.feel"), body, ColorRole::Label1, FontWeight::SemiBold, 1.0F));
  // In the order of syncOwn: as Settings has it, whole pictures, each frame at once.
  auto feel = ui::segmented({
      .out = &m_feel,
      .options =
          std::vector<ui::SegmentedOption>{
              {.label = i18n::tr("stats.game.feel-usual")},
              {.label = i18n::tr("stats.game.feel-smooth")},
              {.label = i18n::tr("stats.game.feel-fast")},
          },
      .selectedIndex = 0U,
      .text = Segmented::Text::Caption,
      .scale = m_scale,
      .equalSegmentWidths = true,
      .onChange =
          [this](std::size_t index) {
            changeRule([index](WindowRuleSettings& rule) {
              rule.tearing = index == 0 ? std::nullopt : std::optional(index == 2);
            });
          },
  });
  m_feel->setSegmentPadding(Tokens::spaceP4 * 0.5F); // three words in the narrow column beside the game
  // The card is short of height, so the frame rate shares the heading's line; the column beside the game is narrow.
  auto fps = card ? std::move(head) : ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * m_scale});
  fps->addChild(word(nullptr, i18n::tr("stats.game.show-rate"), body, ColorRole::Label1, FontWeight::Medium, card ? 0.0F : 1.0F));
  fps->addChild(ui::toggle({
      .out = &m_fps,
      .scale = m_scale,
      .onChange =
          [this](bool on) {
            changeRule([on](WindowRuleSettings& rule) {
              rule.showFps = on ? std::optional(true) : std::nullopt;
            });
          },
  }));
  if (card) {
    column->addChild(std::move(fps));
    column->addChild(std::move(feel));
  } else {
    column->addChild(std::move(head));
    column->addChild(std::move(feel));
    column->addChild(std::move(fps));
  }
  auto refused = ui::row({.out = &m_refused, .align = FlexAlign::Start, .gap = Tokens::spaceP8 * m_scale});
  refused->addChild(ui::glyph(
      {.glyph = "alert-triangle",
       .glyphSize = Tokens::sizeSymbolInline * m_scale,
       .color = colorSpecFromRole(ColorRole::Danger)}
  ));
  refused->addChild(ui::label({
      .out = &m_refusedWhy,
      .fontSize = Style::fontSizeCaption * m_scale,
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 3,
      .flexGrow = 1.0F,
  }));
  refused->setVisible(false);
  refused->setParticipatesInLayout(false);
  column->addChild(std::move(refused));
  return column;
}

void GamePart::changeRule(const std::function<void(WindowRuleSettings&)>& change) {
  if (m_syncing || !m_hooks.rule || !m_hooks.setRule) {
    return;
  }
  const auto& game = m_hooks.games->current();
  if (!game) {
    return;
  }
  if (std::optional<WindowRuleSettings> rule = m_hooks.rule(game->appId)) {
    change(*rule);
    m_refusedReason.clear();
    m_hooks.setRule(
        game->appId, *rule,
        [this, alive = std::weak_ptr<int>(m_alive), appId = game->appId](std::string reason) {
          if (!alive.expired()) {
            m_refusedApp = appId;
            m_refusedReason = std::move(reason);
          }
        }
    );
  }
}

void GamePart::syncOwn() {
  const std::string& appId = m_hooks.games->current()->appId;
  const std::optional<WindowRuleSettings> rule =
      m_hooks.rule && !appId.empty() ? m_hooks.rule(appId) : std::nullopt;
  setShown(m_own, rule.has_value());
  if (!rule) {
    return;
  }
  const bool refused = !m_refusedReason.empty() && m_refusedApp == appId;
  setShown(m_refused, refused);
  if (refused) {
    setText(m_refusedWhy, m_refusedReason);
  }
  const std::size_t feel = !rule->tearing ? 0U : *rule->tearing ? 2U : 1U;
  if (m_feel->selectedIndex() != feel) {
    m_feel->setSelectedIndex(feel);
  }
  if (const bool on = rule->showFps.value_or(false); m_fps->checked() != on) {
    m_fps->setChecked(on);
  }
}

std::unique_ptr<Flex> GamePart::create(float scale, float width) {
  Parts parts = createParts(Look::Card, scale, width);
  auto root = ui::column({.out = &m_root, .align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale});
  auto head = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale});
  head->addChild(std::move(parts.title));
  head->addChild(std::move(parts.speed));
  root->addChild(std::move(head));
  root->addChild(std::move(parts.limit));
  root->addChild(std::move(parts.sound));
  root->addChild(std::move(parts.own));
  parts.tools->addChild(std::move(parts.close));
  root->addChild(std::move(parts.tools));
  return root;
}

void GamePart::watch(bool on) {
  if (m_hooks.games == nullptr || std::exchange(m_watching, on) == on) {
    return;
  }
  if (!on) {
    m_refusedReason.clear();
  }
  on ? m_hooks.games->watch() : m_hooks.games->unwatch();
  if (m_hooks.watchApps) {
    m_hooks.watchApps(on);
  }
}

void GamePart::reset() {
  m_closeTimer.stop();
  m_closing = false;
  m_shown = false;
  m_root = nullptr;
  m_sound = nullptr;
  m_title = m_rate = m_low = m_holds = nullptr;
  m_line = nullptr;
  m_graph = nullptr;
  m_stutters.clear();
  m_limit = nullptr;
  m_own = nullptr;
  m_feel = nullptr;
  m_fps = nullptr;
  m_refused = nullptr;
  m_refusedWhy = nullptr;
  m_steps.clear();
  m_game = {};
  m_voice = {};
  m_mic = m_record = m_close = nullptr;
  m_recordingShown = m_micOffShown = false;
}

void GamePart::setText(Label* label, const std::string& text) {
  if (label->text() != text) {
    label->setText(text);
    m_hooks.relayout();
  }
}

void GamePart::setShown(Node* node, bool shown) {
  if (node->visible() != shown || node->participatesInLayout() != shown) {
    node->setVisible(shown);
    node->setParticipatesInLayout(shown);
    m_hooks.relayout();
  }
}

void GamePart::sync(const SystemStats& stats) {
  if (m_title == nullptr) {
    return;
  }
  m_shown = m_hooks.games != nullptr && m_hooks.games->current().has_value();
  if (m_root != nullptr) {
    setShown(m_root, m_shown);
  }
  if (!m_shown) {
    return;
  }
  m_syncing = true;
  setText(m_title, m_hooks.games->current()->title);
  syncFrames(stats);
  syncSound();
  syncOwn();
  m_syncing = false;
  if (m_record != nullptr) {
    const bool on = m_hooks.recording && m_hooks.recording();
    if (std::exchange(m_recordingShown, on) != on) {
      m_record->setText(i18n::tr(on ? "stats.game.record-stop" : "stats.game.record"));
      m_record->setGlyph(on ? "player-stop" : "player-record");
      m_hooks.relayout();
    }
  }
}

void GamePart::syncFrames(const SystemStats& stats) {
  const auto& frames = m_hooks.games->frames();
  setText(m_rate, frames && frames->rate > 0.0 ? std::format("{}", std::lround(frames->rate)) : "–");
  setText(m_low, frames && frames->low ? i18n::tr("stats.game.low", "rate", std::to_string(std::lround(*frames->low))) : "");
  const game_tools::Line line = frames ? game_tools::frameLine(frames->slowest) : game_tools::Line{};
  m_graph->setValues(line.values);
  const float dot = m_stutters.front()->width();
  // The newest, when there are more than dots.
  const std::size_t skipped = line.stutters.size() - std::min(line.stutters.size(), m_stutters.size());
  for (std::size_t i = 0; i < m_stutters.size(); ++i) {
    bool shown = i + skipped < line.stutters.size();
    if (shown) {
      const auto [x, y] = m_graph->samplePoint(line.stutters[i + skipped]);
      shown = x >= 0.0F;
      m_stutters[i]->setPosition(
          std::clamp(x - dot / 2.0F, 0.0F, m_line->width() - dot), std::clamp(y - dot / 2.0F, 0.0F, m_line->height() - dot)
      );
    }
    m_stutters[i]->setVisible(shown);
  }

  std::string holds = i18n::tr("stats.game.line"); // always a line, so that nothing under it moves
  bool trouble = false; // something beside the game slows it
  if (frames) {
    const std::string busy = m_hooks.busyApp ? m_hooks.busyApp(m_hooks.games->current()->pid) : std::string();
    if (const auto what = game_tools::whatHolds(
            frames->rate, frames->limit, frames->refresh, stats.gpuUsagePercent, stats.cpuThrottled, !busy.empty()
        )) {
      trouble = *what == game_tools::Holds::Heat || *what == game_tools::Holds::Busy;
      switch (*what) {
      case game_tools::Holds::Heat:
        holds = busy.empty() ? i18n::tr("stats.game.holds-heat") : i18n::tr("stats.game.holds-heat-busy", "app", busy);
        break;
      case game_tools::Holds::Busy: holds = i18n::tr("stats.game.holds-busy", "app", busy); break;
      case game_tools::Holds::Limit: holds = i18n::tr("stats.game.holds-limit"); break;
      case game_tools::Holds::Display: holds = i18n::tr("stats.game.holds-display"); break;
      case game_tools::Holds::Graphics: holds = i18n::tr("stats.game.holds-graphics"); break;
      case game_tools::Holds::Processor: holds = i18n::tr("stats.game.holds-processor"); break;
      }
    }
    syncSteps(frames->refresh, frames->limit);
  }
  m_holds->setColor(colorSpecFromRole(trouble ? ColorRole::Label1 : ColorRole::Label2));
  setText(m_holds, holds);
}

void GamePart::syncSteps(double refresh, double limit) {
  const std::vector<int> steps = game_tools::limitSteps(refresh, limit);
  if (steps != m_steps) {
    m_steps = steps;
    m_limit->clearOptions();
    m_limit->addOption(i18n::tr("stats.game.off"));
    for (const int step : steps) {
      m_limit->addOption(std::to_string(step));
    }
    m_hooks.relayout();
  }
  const auto at = std::ranges::find(m_steps, static_cast<int>(std::lround(limit)));
  const std::size_t index = limit > 0.0 && at != m_steps.end() ? static_cast<std::size_t>(at - m_steps.begin()) + 1 : 0;
  if (m_limit->selectedIndex() != index) {
    m_limit->setSelectedIndex(index);
  }
}

void GamePart::syncSound() {
  if (m_hooks.audio == nullptr) {
    setShown(m_sound, false);
    return;
  }
  const AudioState& state = m_hooks.audio->state();
  const std::vector<game_tools::Stream> streams = streamsOf(state);
  const auto& game = *m_hooks.games->current();
  m_game.streams = game_tools::streamsOf(streams, static_cast<std::uint32_t>(std::max(0, game.pid)), game.appId, game.title);
  std::vector<std::uint32_t> listening;
  for (const PrivacyCapture& capture : m_hooks.audio->privacyState().captures) {
    if (capture.kind == PrivacyCaptureKind::Microphone && capture.processId != 0) {
      listening.push_back(capture.processId);
    }
  }
  m_voice.streams = game_tools::voiceStreams(streams, m_game.streams, listening);
  for (Volume* volume : {&m_game, &m_voice}) {
    setShown(volume->row, !volume->streams.empty());
    float level = 0.0F;
    for (const AudioNode& node : state.programOutputs) {
      if (std::ranges::contains(volume->streams, node.id)) {
        level = std::max(level, node.volume);
      }
    }
    if (!volume->streams.empty() && !volume->slider->dragging()) {
      volume->slider->setValue(std::min(level, 1.0F) * 100.0);
    }
  }
  setShown(m_sound, !m_game.streams.empty() || !m_voice.streams.empty());
  const AudioNode* source = m_hooks.audio->defaultSource();
  setShown(m_mic, source != nullptr);
  if (source != nullptr) {
    if (std::exchange(m_micOffShown, source->muted) != source->muted) {
      m_mic->setText(i18n::tr(source->muted ? "stats.game.mic-off" : "stats.game.mic-on"));
      m_mic->setGlyph(source->muted ? "microphone-mute" : "microphone");
      m_hooks.relayout();
    }
  }
}

void GamePart::syncGraph(Renderer& renderer) {
  if (m_graph != nullptr && m_shown) {
    m_graph->sync(renderer);
  }
}

std::string GamePart::describe() const {
  if (!m_shown) {
    return {};
  }
  std::string out = std::format("game|{}|\nframe-rate|{}|{}", m_title->text(), m_rate->text(), m_low->text());
  std::string steps = "off";
  for (const int step : m_steps) {
    steps += std::format(" {}", step);
  }
  const std::size_t at = m_limit->selectedIndex();
  out += std::format("\nlimit|{}|{}", at == 0 ? std::string("off") : std::to_string(m_steps[at - 1]), steps);
  out += std::format("\nholds|{}|", m_holds->text());
  for (const auto& [name, volume] : {std::pair("volume", &m_game), std::pair("voice", &m_voice)}) {
    if (!volume->streams.empty()) {
      out += std::format("\n{}|{}|", name, std::lround(volume->slider->value()));
    }
  }
  return out + "\n";
}
