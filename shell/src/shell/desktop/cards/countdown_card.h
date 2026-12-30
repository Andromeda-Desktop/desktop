#pragma once

#include "config/widget_setting_value.h"
#include "shell/desktop/cards/widget_card.h"

#include <chrono>
#include <optional>
#include <string>
#include <unordered_map>

namespace desktop_cards {

  struct CountdownSettings {
    // What is counted to; may be empty.
    std::string name;
    std::optional<std::chrono::year_month_day> date;
    // A birthday: the next one is counted to.
    bool yearly = false;
  };

  [[nodiscard]] CountdownSettings
  countdownSettingsFrom(const std::unordered_map<std::string, WidgetSettingValue>& settings);

  // The day it counts to, seen from `today`. The 29th of February comes on the 28th in most years.
  [[nodiscard]] std::optional<std::chrono::sys_days>
  countdownDay(const CountdownSettings& settings, std::chrono::sys_days today);

  struct CountdownCardData {
    CardNotice notice;
    std::string name;
    // The number, or "Today" with no unit.
    std::string count;
    std::string unit;
    bool today = false;
    std::string date;
    // The same in weeks, from two on; the medium card has room for it.
    std::string weeks;

    bool operator==(const CountdownCardData&) const = default;
  };

  [[nodiscard]] CountdownCardData countdownCard(const CountdownSettings& settings, std::chrono::sys_days today);

  // The days to an exam, a trip or a birthday, and the days since once it is past.
  class CountdownCard final : public WidgetCard {
  public:
    CountdownCard(desktop_widgets::WidgetSize size, CountdownSettings settings);

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    CountdownSettings m_settings;
    CountdownCardData m_card;
    Label* m_name = nullptr;
    Label* m_count = nullptr;
    Label* m_unit = nullptr;
    Label* m_date = nullptr;
    Label* m_weeks = nullptr;
  };

} // namespace desktop_cards
