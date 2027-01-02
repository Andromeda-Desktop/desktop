#pragma once

#include "calendar/calendar_service.h"
#include "shell/desktop/cards/day_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class ConfigService;
class Label;
class LockCalendarClient;

namespace desktop_cards {

  // The "Your day" card: the month over the next events, the next event on the day's timeline, or only that event.
  class DayCard : public WidgetCard {
  public:
    // `lockCalendar`: where the lock process, which has no calendar service, has the events from.
    DayCard(
        desktop_widgets::WidgetSize size, CalendarService* calendar, LockCalendarClient* lockCalendar,
        const ConfigService* config
    );
    ~DayCard() override;

  protected:
    void build(Node& parent) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    struct RowNodes {
      Box* bar = nullptr;
      Label* title = nullptr;
      Label* when = nullptr;
    };

    struct CellNodes {
      std::unique_ptr<Button> button;
      Box* today = nullptr;
      Label* number = nullptr;
      std::array<Box*, 3> dots{};
    };

    [[nodiscard]] DayInput facts() const;
    void presentSmall(Renderer& renderer);
    void presentMedium(Renderer& renderer);
    void presentLarge(Renderer& renderer);
    void updateGround();

    CalendarService* m_calendar;
    LockCalendarClient* m_lockCalendar;
    const ConfigService* m_config;
    std::optional<CalendarService::ChangeCallbackId> m_callback;
    std::optional<std::uint64_t> m_lockCallback;

    DayCardData m_card;
    bool m_synced = false;
    // The timeline the ground is painted from.
    DayTimeline m_painted;
    bool m_hasGround = false;

    // Everything but the notice.
    Node* m_events = nullptr;
    Label* m_stale = nullptr;
    Label* m_weekday = nullptr;
    Label* m_dayNumber = nullptr;
    Label* m_caption = nullptr;
    Label* m_title = nullptr;
    Label* m_line = nullptr;
    Label* m_side = nullptr;
    Box* m_colorBar = nullptr;
    Box* m_now = nullptr;
    std::array<Label*, kDayHourLabels> m_hours{};
    Label* m_month = nullptr;
    std::array<Label*, 7> m_weekdays{};
    std::array<CellNodes, 31> m_cells;
    Box* m_rule = nullptr;
    std::array<RowNodes, 3> m_rows{};
  };

} // namespace desktop_cards
