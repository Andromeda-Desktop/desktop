#include "shell/desktop/cards/month_card.h"

#include "calendar/bikram_sambat.h"
#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "util/string_utils.h"

#include <array>
#include <cmath>
#include <ctime>
#include <string_view>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr float kColumn = 19.0F;
    // Saturdays in a Nepali month.
    constexpr Color kRest{1.0F, 0.66F, 0.62F, 1.0F};
    constexpr Color kOnToday{0.08F, 0.09F, 0.12F, 1.0F};

    std::tm localTime(std::chrono::system_clock::time_point at) {
      const std::time_t raw = std::chrono::system_clock::to_time_t(at);
      std::tm tm{};
      localtime_r(&raw, &tm);
      return tm;
    }

    std::string named(const char* format, const std::tm& tm) {
      std::array<char, 128> buffer{};
      const std::size_t length = std::strftime(buffer.data(), buffer.size(), format, &tm);
      return {buffer.data(), length};
    }

    std::string dayText(const MonthCardData& card, int day) {
      const auto at = static_cast<std::size_t>(day - 1);
      return at < card.numbers.size() ? card.numbers[at] : std::to_string(day);
    }

  } // namespace

  MonthCardData monthCard(std::chrono::system_clock::time_point now, int firstDayOfWeek) {
    using namespace std::chrono;
    const std::tm tm = localTime(now);
    const year_month month{year{tm.tm_year + 1900}, std::chrono::month{static_cast<unsigned>(tm.tm_mon + 1)}};
    const weekday first{sys_days{month / 1}};
    MonthCardData card{
        .month = named("%OB", tm),
        .offset = (static_cast<int>(first.c_encoding()) - firstDayOfWeek + 7) % 7,
        .days = static_cast<int>(static_cast<unsigned>((month / last).day())),
        .today = tm.tm_mday,
        .weekday = named("%A", tm),
        .year = std::to_string(tm.tm_year + 1900),
    };
    card.weeks = (card.offset + card.days + 6) / 7;
    for (int i = 0; i < 7; ++i) {
      std::tm day = tm;
      day.tm_wday = (firstDayOfWeek + i) % 7;
      card.weekdays[static_cast<std::size_t>(i)] = StringUtils::truncateUtf8CodePoints(named("%a", day), 1);
    }
    return card;
  }

  MonthCardData nepaliMonthCard(std::chrono::system_clock::time_point now, bool latin) {
    using namespace std::chrono;
    const std::tm tm = localTime(now);
    const sys_days gregorian{
        year{tm.tm_year + 1900} / std::chrono::month{static_cast<unsigned>(tm.tm_mon + 1)}
        / day{static_cast<unsigned>(tm.tm_mday)}
    };
    const auto today = bikram_sambat::fromGregorian(gregorian);
    if (!today.has_value()) {
      return monthCard(now, 0);
    }
    const weekday first{gregorian - days{today->day - 1}};
    const auto number = [latin](int value) {
      return latin ? std::to_string(value) : bikram_sambat::nepaliNumber(value);
    };
    constexpr std::array<std::string_view, 7> kNames{"आइतबार", "सोमबार",   "मंगलबार", "बुधबार",
                                                     "बिहीबार", "शुक्रबार", "शनिबार"};
    constexpr std::array<std::string_view, 7> kShort{"आ", "सो", "मं", "बु", "बि", "शु", "श"};
    MonthCardData card{
        .month = std::string(
            latin ? bikram_sambat::monthName(today->month) : bikram_sambat::nepaliMonthName(today->month)
        ),
        .offset = static_cast<int>(first.c_encoding()),
        .days = bikram_sambat::daysInMonth(today->year, today->month),
        .today = today->day,
        .weekday = latin ? named("%A", tm) : std::string(kNames[static_cast<std::size_t>(tm.tm_wday)]),
        .year = number(today->year),
        .restColumn = 6,
        .other = named("%-d %b", tm),
    };
    card.weeks = (card.offset + card.days + 6) / 7;
    for (int i = 0; i < 7; ++i) {
      std::tm each = tm;
      each.tm_wday = i;
      card.weekdays[static_cast<std::size_t>(i)] =
          latin ? StringUtils::truncateUtf8CodePoints(named("%a", each), 1) : kShort[static_cast<std::size_t>(i)];
    }
    for (int i = 1; !latin && i <= card.days; ++i) {
      card.numbers.push_back(number(i));
    }
    return card;
  }

  MonthCard::MonthCard(WidgetSize size, MonthCalendar calendar) : WidgetCard(size), m_calendar(calendar) {}

  void MonthCard::build(Node& content) {
    setGlassInks({{.ink = white(kInkDimmed)}, {.ink = m_calendar == MonthCalendar::Gregorian ? white(kInk) : kRest}});
    m_today = static_cast<Box*>(content.addChild(ui::box({})));
    m_today->setHitTestVisible(false);
    m_weekday = addText(content);
    m_date = addText(content);
    m_month = addText(content);
    m_year = addText(content);
    m_other = addText(content);
    for (Label*& label : m_weekdays) {
      label = addText(content);
    }
    for (Label*& label : m_days) {
      label = addText(content);
    }
  }

  bool MonthCard::sync() {
    const auto now = sampled() ? sample::now() : std::chrono::system_clock::now();
    MonthCardData card = m_calendar == MonthCalendar::Gregorian
        ? monthCard(now, localeFirstDayOfWeek())
        : nepaliMonthCard(now, m_calendar == MonthCalendar::NepaliLatin);
    if (card == m_card) {
      return false;
    }
    m_card = std::move(card);
    setCardAction(
        i18n::tr("desktop-widgets.cards.day.open") + ", " + m_card.weekday + " " + dayText(m_card, m_card.today) + " "
            + m_card.month,
        [] {
          if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
            panels->openPanel("calendar", PanelOpenRequest{});
          }
        }
    );
    return true;
  }

  std::optional<std::chrono::milliseconds> MonthCard::nextChange() const {
    const std::tm tm = localTime(std::chrono::system_clock::now());
    // A second past midnight; a night with a clock change comes a little early or late, and the next one is right.
    return std::chrono::seconds{86401 - tm.tm_hour * 3600 - tm.tm_min * 60 - tm.tm_sec};
  }

  void MonthCard::present(Renderer& renderer) {
    const bool medium = size() == WidgetSize::Medium;
    const float left = medium ? 184.0F : 13.5F;
    const auto column = [left](int index) { return left + (static_cast<float>(index) + 0.5F) * kColumn; };

    if (medium) {
      text(*m_weekday, renderer, CardText::Track, m_card.weekday, 20.0F, 18.0F, 140.0F);
      m_weekday->setColor(kAmber);
      text(*m_date, renderer, CardText::Hero, dayText(m_card, m_card.today), 18.0F, 44.0F, 140.0F);
      text(*m_month, renderer, CardText::Title, m_card.month, 20.0F, 106.0F, 140.0F);
      text(*m_year, renderer, CardText::Footnote, m_card.other.empty() ? m_card.year : m_card.year + " · " + m_card.other, 20.0F, 128.0F, 140.0F, kInkSecondary);
    } else {
      textRight(
          *m_other, renderer, CardText::Footnote, m_card.other, column(6) + 6.0F, 14.0F, 60.0F, kInkSecondary
      );
      text(
          *m_month, renderer, CardText::Track,
          m_card.other.empty() ? m_card.month : m_card.month + " " + m_card.year, column(0) - 4.0F, 12.0F,
          m_card.other.empty() ? 128.0F : 86.0F
      );
      m_month->setColor(kAmber);
      for (Label* unused : {m_weekday, m_date, m_year}) {
        unused->setVisible(false);
      }
    }

    // Six weeks fit where four or five stand wider apart.
    const float top = medium ? 16.0F : 33.0F;
    const float head = 17.0F;
    const float pitch = (medium ? 128.0F - head : 113.0F - head) / static_cast<float>(std::max(m_card.weeks, 5));
    for (int i = 0; i < 7; ++i) {
      textCentred(
          *m_weekdays[static_cast<std::size_t>(i)], renderer, CardText::Caption,
          m_card.weekdays[static_cast<std::size_t>(i)], column(i), top, kColumn + 4.0F, kInkDimmed
      );
      if (i == m_card.restColumn) {
        m_weekdays[static_cast<std::size_t>(i)]->setColor(kRest);
      }
    }
    for (int day = 1; day <= static_cast<int>(m_days.size()); ++day) {
      Label& label = *m_days[static_cast<std::size_t>(day - 1)];
      const int at = m_card.offset + day - 1;
      const float y = top + head + static_cast<float>(at / 7) * pitch;
      textCentred(
          label, renderer, CardText::Caption, day <= m_card.days ? dayText(m_card, day) : std::string{}, column(at % 7),
          y, kColumn + 4.0F
      );
      if (at % 7 == m_card.restColumn) {
        label.setColor(kRest);
      }
      if (day == m_card.today) {
        const float disc = 18.0F;
        m_today->setPosition(
            std::round(px(column(at % 7) - disc * 0.5F)),
            std::round(label.y() + label.height() * 0.5F - px(disc * 0.5F))
        );
        m_today->setSize(px(disc), px(disc));
        m_today->setRadius(px(disc * 0.5F));
        m_today->setFill(white(1.0F));
        label.setColor(kOnToday);
      }
    }
  }

} // namespace desktop_cards
