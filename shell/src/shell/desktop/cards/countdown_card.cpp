#include "shell/desktop/cards/countdown_card.h"

#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "ui/controls/label.h"
#include "widgets/setting_date.h"

#include <cstdlib>
#include <ctime>
#include <utility>
#include <variant>

namespace desktop_cards {

  namespace {

    using namespace std::chrono;
    using desktop_widgets::WidgetSize;

    // From here on the weeks say more than the days.
    constexpr int kWeeksFrom = 14;

    std::tm localTime(system_clock::time_point at) {
      const std::time_t raw = system_clock::to_time_t(at);
      std::tm tm{};
      localtime_r(&raw, &tm);
      return tm;
    }

    sys_days localDay(system_clock::time_point at) {
      const std::tm tm = localTime(at);
      return sys_days{
          year{tm.tm_year + 1900} / month{static_cast<unsigned>(tm.tm_mon + 1)} / day{static_cast<unsigned>(tm.tm_mday)}
      };
    }

    std::string dateText(sys_days day) {
      const year_month_day date{day};
      std::tm tm{};
      tm.tm_year = static_cast<int>(date.year()) - 1900;
      tm.tm_mon = static_cast<int>(static_cast<unsigned>(date.month())) - 1;
      tm.tm_mday = static_cast<int>(static_cast<unsigned>(date.day()));
      tm.tm_wday = static_cast<int>(weekday{day}.c_encoding());
      return formatStrftime("%a, %-d %b %Y", tm);
    }

    sys_days inYear(year_month_day date, year in) {
      const year_month_day moved{in, date.month(), date.day()};
      return moved.ok() ? sys_days{moved} : sys_days{in / date.month() / last};
    }

  } // namespace

  CountdownSettings countdownSettingsFrom(const std::unordered_map<std::string, WidgetSettingValue>& settings) {
    const auto words = [&settings](const char* key) {
      const auto it = settings.find(key);
      const auto* value = it != settings.end() ? std::get_if<std::string>(&it->second) : nullptr;
      return value != nullptr ? *value : std::string{};
    };
    const auto yearly = settings.find("yearly");
    const bool* every = yearly != settings.end() ? std::get_if<bool>(&yearly->second) : nullptr;
    return {
        .name = words("name"), .date = settings::parseSettingDate(words("date")), .yearly = every != nullptr && *every
    };
  }

  std::optional<sys_days> countdownDay(const CountdownSettings& settings, sys_days today) {
    if (!settings.date.has_value()) {
      return std::nullopt;
    }
    const sys_days once{*settings.date};
    if (!settings.yearly) {
      return once;
    }
    const year now = year_month_day{today}.year();
    const sys_days thisYear = inYear(*settings.date, now);
    return thisYear >= today ? thisYear : inYear(*settings.date, now + years{1});
  }

  CountdownCardData countdownCard(const CountdownSettings& settings, sys_days today) {
    const std::optional<sys_days> day = countdownDay(settings, today);
    if (!day.has_value()) {
      return {
          .notice = {
              .symbol = "calendar",
              .title = i18n::tr("desktop-widgets.cards.countdown.none-title"),
              .line = i18n::tr("desktop-widgets.cards.countdown.none-line"),
          },
      };
    }
    const int left = static_cast<int>((*day - today).count());
    const int days = std::abs(left);
    CountdownCardData card{
        .name = settings.name.empty() ? i18n::tr("desktop-widgets.gallery.names.countdown") : settings.name,
        .today = left == 0,
        .date = dateText(*day),
    };
    if (card.today) {
      card.count = i18n::tr("desktop-widgets.cards.day.today");
      return card;
    }
    card.count = std::to_string(days);
    card.unit = i18n::trp(left > 0 ? "desktop-widgets.cards.countdown.left" : "desktop-widgets.cards.countdown.ago", days);
    if (days >= kWeeksFrom) {
      card.weeks = i18n::trp("desktop-widgets.cards.countdown.weeks", days / 7);
      if (days % 7 != 0) {
        card.weeks += ", " + i18n::trp("desktop-widgets.cards.countdown.days", days % 7);
      }
    }
    return card;
  }

  CountdownCard::CountdownCard(WidgetSize size, CountdownSettings settings)
      : WidgetCard(size), m_settings(std::move(settings)) {}

  void CountdownCard::build(Node& content) {
    setGlassInks({{.ink = white(kInkDimmed)}, {.ink = kAmber}});
    if (sampled() && !m_settings.date.has_value()) {
      m_settings = sample::countdown();
    }
    m_name = addText(content);
    m_count = addText(content);
    m_unit = addText(content);
    m_date = addText(content);
    m_weeks = addText(content);
  }

  bool CountdownCard::sync() {
    CountdownCardData card = countdownCard(m_settings, localDay(sampled() ? sample::now() : system_clock::now()));
    if (card == m_card) {
      return false;
    }
    m_card = std::move(card);
    return true;
  }

  std::optional<milliseconds> CountdownCard::nextChange() const {
    const std::tm tm = localTime(system_clock::now());
    // A second past midnight; a night with a clock change comes a little early or late, and the next one is right.
    return seconds{86401 - tm.tm_hour * 3600 - tm.tm_min * 60 - tm.tm_sec};
  }

  void CountdownCard::present(Renderer& renderer) {
    showNotice(renderer, m_card.notice, {});
    const bool here = m_card.notice.title.empty();
    setCardAction(
        here ? m_card.name + ", " + m_card.count + (m_card.unit.empty() ? "" : " " + m_card.unit) + ", " + m_card.date
             : m_card.notice.title,
        [] {
          if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
            panels->openPanel("calendar", PanelOpenRequest{});
          }
        }
    );
    const bool medium = size() == WidgetSize::Medium;
    const float left = medium ? 20.0F : 16.0F;
    const float width = cardUnits(size()).width - 2.0F * left;
    text(*m_name, renderer, medium ? CardText::TrackMedium : CardText::Track, m_card.name, left, 16.0F, width);
    if (m_card.today) {
      text(*m_count, renderer, CardText::Timer, m_card.count, left - 1.0F, 56.0F, width);
      m_count->setColor(kAmber);
    } else {
      text(*m_count, renderer, CardText::Hero, m_card.count, left - 2.0F, 44.0F, width + 4.0F);
    }
    if (medium && m_count->visible()) {
      // Beside the number, on its foot.
      const float after = left + m_count->width() / px(1.0F) + 6.0F;
      text(*m_unit, renderer, CardText::Title, m_card.unit, after, 67.0F, left + width - after, kInkSecondary);
      textRight(*m_weeks, renderer, CardText::Footnote, m_card.weeks, left + width, 126.0F, width * 0.5F, kInkDimmed);
      text(*m_date, renderer, CardText::Footnote, m_card.date, left, 126.0F, width * 0.5F, kInkSecondary);
      return;
    }
    text(*m_unit, renderer, CardText::Body, m_card.unit, left, 97.0F, width, kInkSecondary);
    text(*m_date, renderer, CardText::Footnote, m_card.date, left, 128.0F, width, kInkDimmed);
    m_weeks->setVisible(false);
  }

} // namespace desktop_cards
