#include "i18n/i18n.h"
#include "render/scene/countdown_ring_node.h"
#include "stopwatch.h"
#include "time_pages.h"
#include "time_parts.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

using namespace time_words;

namespace {

  constexpr float kRing = 208.0F; // as the first timer's
  constexpr float kRingLine = 8.0F;
  constexpr float kTime = 44.0F;
  constexpr float kLongTime = 32.0F; // from an hour on
  constexpr float kColumn = 96.0F;   // of a lap's times

  std::string lapName(std::size_t number) { return i18n::tr("time.stopwatch.lap-name", "number", number); }

  // Digits of one width: they stand still while they count.
  std::unique_ptr<Label> digits(std::string value, const time_parts::Text& style, float s) {
    auto label = time_parts::text(std::move(value), style, s);
    label->setFontFeatures("tnum");
    return label;
  }

  std::unique_ptr<Label> column(std::unique_ptr<Label> label, float s) {
    label->setMinWidth(kColumn * s);
    label->setTextAlign(TextAlign::End);
    return label;
  }

} // namespace

std::unique_ptr<Flex> TimePages::stopwatchCard(const Stopwatch& watch) {
  const float s = m_scale;
  auto card = ui::column(
      {.align = FlexAlign::Center,
       .gap = Tokens::spaceP24 * s,
       .padding = Tokens::spaceP32 * s,
       .fill = colorSpecFromRole(ColorRole::Fill1),
       .radius = Style::scaledRadius(Tokens::radiusR16, s)}
  );
  auto big = ring(kRing, kRingLine, m_stopwatchShown);
  auto time = digits({}, {.size = kTime, .weight = FontWeight::SemiBold}, s);
  m_stopwatchShown.time = static_cast<Label*>(big->addChild(std::move(time)));
  card->addChild(std::move(big));

  // The first button starts and pauses it, and stays where it is.
  auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  m_timerButtons.push_back(buttons->addChild(timerButton(
      watch.running() ? "player-pause" : "player-play",
      tr(watch.running()     ? "timer.pause"
             : watch.fresh() ? "stopwatch.start"
                             : "timer.resume"),
      true, m_actions.stopwatch.toggle
  )));
  auto second = watch.running() ? timerButton("flag", tr("stopwatch.lap"), true, m_actions.stopwatch.lap)
                                : timerButton("rotate", tr("stopwatch.reset"), true, m_actions.stopwatch.reset);
  second->setEnabled(watch.running() ? watch.laps().size() < Stopwatch::kMostLaps : !watch.fresh());
  m_timerButtons.push_back(buttons->addChild(std::move(second)));
  card->addChild(std::move(buttons));
  return card;
}

std::unique_ptr<Flex> TimePages::lapList(const Stopwatch& watch) {
  const float s = m_scale;
  const ColorSpec grey = colorSpecFromRole(ColorRole::Label2);
  auto list = ui::column({.align = FlexAlign::Stretch});
  const auto row = [&](const std::string& name, const std::string& mark, std::unique_ptr<Label> lap,
                       std::unique_ptr<Label> whole, bool now) {
    auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s});
    line->setPadding(Tokens::spaceP12 * s, 0.0F, Tokens::spaceP12 * s, 0.0F);
    auto words = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .flexGrow = 1.0F});
    words->addChild(time_parts::text(name, {.weight = now ? FontWeight::SemiBold : FontWeight::Normal}, s));
    if (!mark.empty()) {
      words->addChild(time_parts::text(mark, {.color = grey}, s));
    }
    line->addChild(std::move(words));
    Label* const shown = static_cast<Label*>(line->addChild(column(std::move(lap), s)));
    line->addChild(column(std::move(whole), s));
    list->addChild(std::move(line));
    return shown;
  };

  row(tr("stopwatch.laps"), {}, time_parts::text(tr("stopwatch.lap-time"), {.color = grey}, s),
      time_parts::text(tr("stopwatch.whole"), {.color = grey}, s), true);
  const Stopwatch::Moment now = Stopwatch::now();
  const auto& laps = watch.laps();
  const auto extremes = watch.extremes();
  // The one under way is on top; a paused one has it too, as Resume goes on with it.
  if (laps.size() < Stopwatch::kMostLaps) {
    list->addChild(time_parts::line(s));
    m_lapShown =
        row(lapName(laps.size() + 1), {},
            digits(Stopwatch::text(watch.lapAt(now)), {.weight = FontWeight::SemiBold}, s), digits({}, {}, s), true);
  }
  for (std::size_t i = laps.size(); i-- > 0;) {
    list->addChild(time_parts::line(s));
    row(lapName(i + 1),
        !extremes.has_value()       ? std::string()
            : i == extremes->first  ? tr("stopwatch.fastest")
            : i == extremes->second ? tr("stopwatch.slowest")
                                    : std::string(),
        digits(Stopwatch::text(watch.lap(i)), {}, s), digits(Stopwatch::text(laps[i]), {.color = grey}, s), false);
  }
  return list;
}

std::unique_ptr<Node> TimePages::stopwatch(const Stopwatch& watch, float width, float height, float scale) {
  m_scale = scale;
  const float s = scale;
  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  page->addChild(title(tr("stopwatch.title"), tr("stopwatch.note"), timerViews(true)));
  page->addChild(stopwatchCard(watch));
  if (watch.laps().empty()) {
    page->addChild(
        time_parts::text(tr("stopwatch.keys"), {.color = colorSpecFromRole(ColorRole::Label2), .lines = 2}, s)
    );
  } else {
    page->addChild(lapList(watch));
  }
  countStopwatch(watch);
  return scrolled(std::move(page), m_stopwatchScroll, width, height);
}

void TimePages::countStopwatch(const Stopwatch& watch) {
  if (m_stopwatchShown.time == nullptr) {
    return;
  }
  const Stopwatch::Moment now = Stopwatch::now();
  const Stopwatch::Length whole = watch.at(now);
  m_stopwatchShown.time->setFontSize((whole < std::chrono::hours{1} ? kTime : kLongTime) * m_scale);
  m_stopwatchShown.time->setText(Stopwatch::text(whole));
  // Once around is a minute.
  constexpr float kAround = 60'000.0F;
  m_stopwatchShown.ring->setColor(resolveColorSpec(
      colorSpecFromRole(watch.running() ? ColorRole::Accent : ColorRole::Label2), m_stopwatchShown.ring
  ));
  m_stopwatchShown.ring->setVisible(whole > Stopwatch::Length::zero()); // no progress still draws its round end
  m_stopwatchShown.ring->setProgress(static_cast<float>(whole.count() % 60'000) / kAround);
  if (m_lapShown != nullptr) {
    m_lapShown->setText(Stopwatch::text(watch.lapAt(now)));
  }
}

std::unique_ptr<Node> TimePages::timerViews(bool stopwatch) {
  auto views = ui::segmented(
      {.options = std::vector<ui::SegmentedOption>{{.label = tr("timer.title")}, {.label = tr("stopwatch.title")}},
       .selectedIndex = stopwatch ? 1U : 0U,
       .scale = m_scale,
       .onChange = [this](std::size_t choice) { m_actions.stopwatch.show(choice == 1); }}
  );
  m_timerViews = views.get();
  m_stopwatchView = stopwatch;
  return views;
}
