#include "shell/desktop/cards/world_clock_model.h"

#include "i18n/i18n.h"
#include "time/time_format.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <format>
#include <stdexcept>
#include <utility>

namespace desktop_cards {

  namespace {

    using namespace std::chrono;

    const time_zone* zoneOf(std::string_view name) {
      if (name.empty()) {
        return nullptr;
      }
      try {
        return locate_zone(name);
      } catch (const std::runtime_error&) {
        return nullptr;
      }
    }

    // Seconds east of UTC where the user is.
    seconds localOffset(system_clock::time_point now) {
      const std::time_t raw = system_clock::to_time_t(now);
      std::tm tm{};
      localtime_r(&raw, &tm);
      return seconds{tm.tm_gmtoff};
    }

    std::string offsetText(minutes difference) {
      const auto total = std::abs(difference.count());
      const char* sign = difference.count() < 0 ? "−" : "+";
      return total % 60 == 0 ? std::format("{}{}", sign, total / 60)
                             : std::format("{}{}:{:02}", sign, total / 60, total % 60);
    }

    // Names in these groups are no places.
    bool isPlace(std::string_view name) {
      return name.contains('/') && !name.starts_with("Etc/") && !name.starts_with("SystemV/")
          && !name.starts_with("US/");
    }

  } // namespace

  std::string zoneCity(std::string_view zone) {
    const std::size_t slash = zone.rfind('/');
    std::string city(slash == std::string_view::npos ? zone : zone.substr(slash + 1));
    std::ranges::replace(city, '_', ' ');
    return city;
  }

  WorldClockFace worldClockFace(std::string_view zone, system_clock::time_point now, bool hour24) {
    const time_zone* tz = zoneOf(zone);
    const seconds home = localOffset(now);
    const seconds there = tz != nullptr ? tz->get_info(floor<seconds>(now)).offset : home;
    const auto local = local_seconds{floor<seconds>(now).time_since_epoch() + there};
    const auto day = floor<days>(local);
    const hh_mm_ss time{local - day};

    WorldClockFace face{
        .hour = static_cast<int>(time.hours().count()),
        .minute = static_cast<int>(time.minutes().count()),
    };
    face.night = face.hour < 6 || face.hour >= 18;
    const std::string_view name = tz != nullptr ? zone : std::string_view{};
    const std::int64_t unix = duration_cast<seconds>(now.time_since_epoch()).count();
    face.time = formatTimezoneUnixTime(unix, hour24 ? "%H:%M" : "%-I:%M %p", name);
    if (tz == nullptr) {
      face.name = formatTimezoneUnixTime(unix, "%A", {});
      face.line = formatTimezoneUnixTime(unix, "%-d %B", {});
      return face;
    }
    face.name = zoneCity(zone);
    const auto today = floor<days>(local_seconds{floor<seconds>(now).time_since_epoch() + home});
    // "Yesterday, −10:45" is wider than a dial: another day goes by its short name.
    const std::string shownDay =
        day == today ? i18n::tr("desktop-widgets.cards.day.today") : formatTimezoneUnixTime(unix, "%a", name);
    const minutes difference = duration_cast<minutes>(there - home);
    face.line = difference == minutes{0}
        ? shownDay
        : i18n::tr("desktop-widgets.cards.world.line", "day", shownDay, "offset", offsetText(difference));
    return face;
  }

  const std::vector<ZoneChoice>& zoneChoices() {
    static const std::vector<ZoneChoice> kChoices = [] {
      std::vector<ZoneChoice> choices;
      try {
        for (const time_zone& zone : get_tzdb().zones) {
          const std::string_view name = zone.name();
          if (isPlace(name)) {
            choices.push_back({
                .zone = std::string(name),
                .label = std::format("{} ({})", zoneCity(name), name.substr(0, name.find('/'))),
            });
          }
        }
      } catch (const std::runtime_error&) {
        // No time zone database: only the user's own time can be shown.
      }
      std::ranges::sort(choices, {}, &ZoneChoice::label);
      return choices;
    }();
    return kChoices;
  }

} // namespace desktop_cards
