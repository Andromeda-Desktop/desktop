#include "shell/settings/settings_away_line.h"

#include "i18n/i18n.h"
#include "shell/settings/duration_choices.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    constexpr double kTogether = 30.0;
    constexpr float kDot = 10.0F;
    constexpr float kLine = 2.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.power-page." + std::string(key)); }

    // The few seconds between a dark screen and its lock are not worth naming.
    std::string timeText(double seconds) {
      const auto whole = static_cast<std::int64_t>(std::llround(seconds));
      return durationLabel(whole >= 60 && whole % 60 < 30 ? whole / 60 * 60 : whole);
    }

    struct Stop {
      double seconds = 0.0;
      std::string name;
      std::string time;
    };

    std::unique_ptr<Flex> stopColumn(Stop stop, bool last, float scale) {
      auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .flexGrow = last ? 0.0F : 1.0F});
      column->addChild(
          ui::label({
              .text = std::move(stop.name),
              .fontSize = Style::fontSizeCaption * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
          })
      );
      auto mark = ui::row({.align = FlexAlign::Center, .fillWidth = true});
      mark->addChild(
          ui::box({
              .fill = colorSpecFromRole(ColorRole::Accent),
              .radius = kDot * 0.5F * scale,
              .width = kDot * scale,
              .height = kDot * scale,
          })
      );
      if (!last) {
        mark->addChild(
            ui::box({
                .fill = colorSpecFromRole(ColorRole::Separator),
                .height = kLine * scale,
                .flexGrow = 1.0F,
            })
        );
      }
      column->addChild(std::move(mark));
      column->addChild(
          ui::label({
              .text = std::move(stop.time),
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          })
      );
      return column;
    }

  } // namespace

  std::unique_ptr<Flex> awayLine(const idle_times::Away& away, float scale) {
    std::array<std::pair<double, std::string_view>, 4> steps{{
        {away.dim, "away-dim"},
        {away.screenOff, "away-screen-off"},
        {away.lock, "away-lock"},
        {away.sleep, "away-sleep"},
    }};
    std::ranges::stable_sort(steps, {}, &std::pair<double, std::string_view>::first);

    std::vector<Stop> stops{{0.0, text("away-start"), i18n::trp("time.units.minute", 0)}};
    for (const auto& [seconds, key] : steps) {
      if (seconds <= 0.0) {
        continue;
      }
      if (stops.size() > 1 && seconds - stops.back().seconds <= kTogether) {
        stops.back().name += " · " + text(key);
      } else {
        stops.push_back({seconds, text(key), timeText(seconds)});
      }
    }
    if (stops.size() == 1) {
      stops.push_back({0.0, text("away-nothing"), text("away-nothing-note")});
    }

    auto line = ui::row({.align = FlexAlign::Start, .fillWidth = true});
    line->setPadding(Tokens::spaceP16 * scale, 0.0F);
    for (std::size_t i = 0; i < stops.size(); ++i) {
      line->addChild(stopColumn(std::move(stops[i]), i + 1 == stops.size(), scale));
    }
    return line;
  }

  std::string locksText(const idle_times::Away& away) {
    return away.lock > 0.0 ? i18n::tr("settings.power.locks-after", "time", timeText(away.lock))
                           : i18n::tr("settings.power.locks-never");
  }

} // namespace settings
