#pragma once

#include "shell/desktop/cards/widget_card.h"

#include <array>
#include <chrono>
#include <string>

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

    bool operator==(const MonthCardData&) const = default;
  };

  [[nodiscard]] MonthCardData monthCard(std::chrono::system_clock::time_point now, int firstDayOfWeek);

  // The month as a grid with today marked; the medium card has the date beside it. It needs no calendar account.
  class MonthCard final : public WidgetCard {
  public:
    explicit MonthCard(desktop_widgets::WidgetSize size);

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    MonthCardData m_card;
    Label* m_weekday = nullptr;
    Label* m_date = nullptr;
    Label* m_month = nullptr;
    Label* m_year = nullptr;
    Box* m_today = nullptr;
    std::array<Label*, 7> m_weekdays{};
    std::array<Label*, 31> m_days{};
  };

} // namespace desktop_cards
