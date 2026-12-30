#include "shell/calendar_panel/calendar_panel.h"

#include "tokens/calendar.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <charconv>
#include <chrono>
#include <utility>

namespace {

  // "YYYY-MM-DD", as a card names the day it opens.
  std::optional<calendar_view::Date> dateIn(std::string_view text) {
    int year = 0;
    unsigned month = 0;
    unsigned day = 0;
    if (text.size() != 10 || std::from_chars(text.data(), text.data() + 4, year).ec != std::errc{}
        || std::from_chars(text.data() + 5, text.data() + 7, month).ec != std::errc{}
        || std::from_chars(text.data() + 8, text.data() + 10, day).ec != std::errc{}) {
      return std::nullopt;
    }
    if (!std::chrono::year_month_day{std::chrono::year{year}, std::chrono::month{month}, std::chrono::day{day}}.ok()) {
      return std::nullopt;
    }
    return calendar_view::Date{.year = year, .month = static_cast<int>(month) - 1, .day = static_cast<int>(day)};
  }

} // namespace

float CalendarPanel::preferredWidth() const { return scaled(Tokens::componentCalendarWidth); }

void CalendarPanel::create() {
  m_page.setContentScale(contentScale());
  m_page.setPanelCardOpacity(panelCardOpacity());
  setRoot(m_page.create());
  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }
}

void CalendarPanel::beforeOutputRetarget() { m_navigationAtRetarget = m_page.navigation(); }

void CalendarPanel::onOpen(std::string_view context) {
  const auto navigation = std::exchange(m_navigationAtRetarget, std::nullopt);
  m_page.setActive(true);
  if (continuingPage() && navigation.has_value()) {
    m_page.restoreNavigation(*navigation);
  } else if (const auto date = dateIn(context); date.has_value()) {
    m_page.selectDate(*date);
  }
}

void CalendarPanel::onClose() {
  m_page.setActive(false);
  m_page.onClose();
}
