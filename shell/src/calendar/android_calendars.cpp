#include "calendar/android_calendars.h"

#include <nlohmann/json.hpp>

namespace calendar {

  std::optional<AndroidCalendars> parseAndroidCalendars(std::string_view json) {
    try {
      const auto said = nlohmann::json::parse(json);
      AndroidCalendars out{.databases = said.at("databases").get<std::string>()};
      for (const auto& calendar : said.at("calendars")) {
        out.calendars.push_back({
            .source = {.id = calendar.at("id").get<std::string>(), .name = calendar.at("name").get<std::string>()},
            .colorHex = calendar.at("color").get<std::string>(),
            .ics = calendar.at("ics").get<std::string>(),
        });
      }
      return out;
    } catch (const nlohmann::json::exception&) {
      return std::nullopt;
    }
  }

} // namespace calendar
