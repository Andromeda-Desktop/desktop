#pragma once

#include "dbus/upower/upower_service.h"
#include "shell/desktop/cards/card_model.h"
#include "shell/desktop/widget_grid.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace desktop_cards {

  // The battery that powers the computer.
  struct BatteryComputer {
    double percent = 0.0;
    BatteryState state = BatteryState::Unknown;
    bool pluggedIn = false;
    std::int64_t timeToEmpty = 0;
    std::int64_t timeToFull = 0;
    // The user's low warning level, 0 for none.
    int lowThreshold = 0;
  };

  struct BatteryDevice {
    std::string id;
    std::string name;
    std::string glyph;
    double percent = 0.0;
    bool charging = false;
    int lowThreshold = 0;
    // Where it stands among the devices when all of them fit: phones, sound, pointing and typing, the rest.
    int order = 0;
  };

  struct BatteryInput {
    std::optional<BatteryComputer> computer;
    std::vector<BatteryDevice> devices;
    // The computer's charge history, in any order.
    std::span<const UPowerHistoryPoint> history;
    // When the history was read: the curve stands at that time until the next reading.
    std::chrono::system_clock::time_point curveAt;
    bool hour24 = true;
    std::chrono::system_clock::time_point now;
  };

  struct BatteryRow {
    std::string name;
    std::string glyph;
    std::string percent;
    float level = 0.0F;
    bool low = false;
    bool charging = false;

    bool operator==(const BatteryRow&) const = default;
  };

  // Where "Now" stands across the day curve: two thirds of it are behind, one third ahead.
  inline constexpr float kBatteryNowAt = 2.0F / 3.0F;

  struct BatteryCurve {
    // (place across the curve, level), both 0 to 1, oldest first; ends at now.
    std::vector<std::pair<float, float>> past;
    // Where the present rate leads; empty when there is no estimate.
    std::optional<std::pair<float, float>> ahead;
    float level = 0.0F;

    bool operator==(const BatteryCurve&) const = default;
  };

  struct BatteryCardData {
    // Nothing has a battery; the rest is empty then.
    CardNotice notice;
    bool computer = false;
    std::string percent;
    float level = 0.0F;
    bool low = false;
    bool charging = false;
    // "5 h 20 min left", "1 h 5 min until full", "Fully charged"; empty without an estimate.
    std::string time;
    // "Until about 15:30".
    std::string until;
    // The devices that show, and how many do not.
    std::vector<BatteryRow> rows;
    std::string more;
    BatteryCurve curve;
    // Under the curve: its start, the middle of the past, now and its end.
    std::vector<std::string> hours;

    bool operator==(const BatteryCardData&) const = default;
  };

  [[nodiscard]] BatteryCardData batteryCard(const BatteryInput& input, desktop_widgets::WidgetSize size);

  // How long the curve's past reaches back: to midnight, and at least six hours.
  [[nodiscard]] std::chrono::seconds batteryCurvePast(std::chrono::system_clock::time_point now);

} // namespace desktop_cards
