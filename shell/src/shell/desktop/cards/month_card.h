#pragma once

#include "shell/desktop/cards/widget_card.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

class Box;

namespace desktop_cards {

  struct MonthCardData {
    std::string month;
    std::array<std::string, 7> weekdays;
    // Before the first day, in the first row.
    int offset = 0;
    int days = 0;
    int today = 0;
    int weeks = 0;
    // On the medium card.
    std::string weekday;
    std::string year;
    // The days as written, where they are no Latin numbers.
    std::vector<std::string> numbers;
    // A column of days off; -1 marks none.
    int restColumn = -1;
    // The same day in the other calendar, at the right of a small card's month.
    std::string other;

    bool operator==(const MonthCardData&) const = default;
  };

  [[nodiscard]] MonthCardData monthCard(std::chrono::system_clock::time_point now, int firstDayOfWeek);

  enum class MonthCalendar : std::uint8_t { Gregorian, Nepali, NepaliLatin };

  // The Bikram Sambat month, weeks from Sunday and Saturdays marked; `latin` writes it in Latin letters and digits. The
  // Gregorian month where its table ends.
  [[nodiscard]] MonthCardData nepaliMonthCard(std::chrono::system_clock::time_point now, bool latin);

  // The month as a grid with today marked; the medium card has the date beside it. It needs no calendar account.
  class MonthCard final : public WidgetCard {
  public:
    explicit MonthCard(desktop_widgets::WidgetSize size, MonthCalendar calendar = MonthCalendar::Gregorian);

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    MonthCalendar m_calendar;
    MonthCardData m_card;
    Label* m_weekday = nullptr;
    Label* m_date = nullptr;
    Label* m_month = nullptr;
    Label* m_year = nullptr;
    Label* m_other = nullptr;
    Box* m_today = nullptr;
    std::array<Label*, 7> m_weekdays{};
    // A Nepali month has up to 32 days.
    std::array<Label*, 32> m_days{};
  };

} // namespace desktop_cards
