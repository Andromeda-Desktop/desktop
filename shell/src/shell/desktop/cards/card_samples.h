#pragma once

#include "calendar/calendar_types.h"
#include "dbus/mpris/mpris_service.h"
#include "shell/desktop/cards/battery_card_model.h"
#include "shell/desktop/cards/countdown_card.h"
#include "shell/desktop/cards/notes_card_model.h"
#include "shell/desktop/cards/phone_card.h"
#include "shell/desktop/cards/recent_card.h"
#include "shell/desktop/cards/system_card_model.h"
#include "system/weather_service.h"

#include <chrono>
#include <vector>

// The made-up day the gallery's previews show: the same on every machine, whatever it knows.
namespace desktop_cards::sample {

  [[nodiscard]] std::chrono::system_clock::time_point now();
  [[nodiscard]] const WeatherSnapshot& weather();
  [[nodiscard]] const std::vector<CalendarEvent>& events();
  [[nodiscard]] const MprisPlayerInfo& player();
  [[nodiscard]] BatteryInput battery();
  [[nodiscard]] NotesFacts note();
  [[nodiscard]] NotesFacts tasks();
  [[nodiscard]] CountdownSettings countdown();
  [[nodiscard]] SystemInput system();
  [[nodiscard]] PhoneInput phone();
  [[nodiscard]] std::vector<RecentFile> files();

} // namespace desktop_cards::sample
