#include "shell/desktop/cards/card_samples.h"

#include "i18n/i18n.h"

#include <array>
#include <cmath>
#include <ctime>
#include <format>

namespace desktop_cards::sample {
  namespace {

    // Today at 10:09 where the user is.
    std::chrono::system_clock::time_point at(int hour, int minute) {
      const std::time_t clock = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
      std::tm local{};
      localtime_r(&clock, &local);
      local.tm_hour = hour;
      local.tm_min = minute;
      local.tm_sec = 0;
      local.tm_isdst = -1;
      return std::chrono::system_clock::from_time_t(std::mktime(&local));
    }

    std::chrono::sys_days localDay() {
      const std::time_t clock = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
      std::tm local{};
      localtime_r(&clock, &local);
      return std::chrono::sys_days{
          std::chrono::year{local.tm_year + 1900}
          / std::chrono::month{static_cast<unsigned>(local.tm_mon + 1)}
          / std::chrono::day{static_cast<unsigned>(local.tm_mday)}
      };
    }

    CalendarEvent event(const char* id, const char* titleKey, const char* color, int hour, int minute, int length) {
      CalendarEvent out;
      out.id = id;
      out.title = i18n::tr(titleKey);
      out.colorHex = color;
      out.start = at(hour, minute);
      out.end = out.start + std::chrono::minutes(length);
      return out;
    }

  } // namespace

  std::chrono::system_clock::time_point now() { return at(10, 9); }

  const WeatherSnapshot& weather() {
    static WeatherSnapshot snapshot;
    static std::chrono::sys_days built{};
    const std::chrono::sys_days today = localDay();
    if (built == today) {
      return snapshot;
    }
    built = today;
    snapshot = {};
    snapshot.valid = true;
    snapshot.locationName = "Kathmandu";
    // The snapshot's clock is the user's, so that its hours match now().
    const auto wall = std::chrono::sys_seconds{today} + std::chrono::hours(10) + std::chrono::minutes(9);
    const auto instant = std::chrono::floor<std::chrono::seconds>(now());
    snapshot.utcOffsetSeconds = static_cast<std::int32_t>((wall - instant).count());
    snapshot.fetchedAt = now();
    snapshot.current.timeIso = std::format("{:%F}T10:00", today);
    snapshot.current.temperatureC = 18.0;
    snapshot.current.weatherCode = 1;
    constexpr std::array kHours = {11, 13, 14, 15, 16, 17, 18, 18, 17, 15, 13, 12};
    for (int day = 0; day < 2; ++day) {
      for (int hour = 0; hour < 24; ++hour) {
        snapshot.forecastHours.push_back({
            .timeIso = std::format("{:%F}T{:02}:00", today + std::chrono::days(day), hour),
            .weatherCode = 1,
            .temperatureC = static_cast<double>(kHours[static_cast<std::size_t>(hour / 2)]),
            .isDay = hour >= 6 && hour < 18,
        });
      }
    }
    constexpr std::array<std::array<int, 3>, 6> kDays = {
        {{1, 21, 9}, {2, 20, 10}, {61, 17, 11}, {3, 18, 10}, {0, 22, 9}, {1, 21, 9}}
    };
    for (std::size_t i = 0; i < kDays.size(); ++i) {
      const auto date = today + std::chrono::days(static_cast<int>(i));
      snapshot.forecastDays.push_back({
          .dateIso = std::format("{:%F}", date),
          .weatherCode = kDays[i][0],
          .temperatureMaxC = static_cast<double>(kDays[i][1]),
          .temperatureMinC = static_cast<double>(kDays[i][2]),
          .sunriseIso = std::format("{:%F}T06:20", date),
          .sunsetIso = std::format("{:%F}T17:40", date),
      });
    }
    return snapshot;
  }

  const std::vector<CalendarEvent>& events() {
    static std::vector<CalendarEvent> list;
    static std::chrono::sys_days built{};
    if (const std::chrono::sys_days today = localDay(); built != today) {
      built = today;
      list = {
          event("review", "desktop-widgets.edit.sample.review", "#b9a6ff", 10, 30, 45),
          event("lunch", "desktop-widgets.edit.sample.lunch", "#8fe3b8", 13, 0, 60),
          event("call", "desktop-widgets.edit.sample.call", "#ffd98a", 17, 30, 30),
      };
    }
    return list;
  }

  const MprisPlayerInfo& player() {
    static const MprisPlayerInfo info = [] {
      MprisPlayerInfo out;
      out.busName = "sample";
      out.playbackStatus = PlaybackStatus::Playing;
      out.title = i18n::tr("desktop-widgets.edit.sample.track");
      out.artists = {i18n::tr("desktop-widgets.edit.sample.artist")};
      out.positionUs = 84'000'000;
      out.lengthUs = 230'000'000;
      out.canPlay = out.canPause = out.canGoNext = out.canGoPrevious = true;
      return out;
    }();
    return info;
  }

  BatteryInput battery() {
    BatteryInput input;
    input.now = now();
    input.curveAt = input.now;
    input.computer = BatteryComputer{.percent = 82.0, .state = BatteryState::Discharging, .timeToEmpty = 5 * 3600};
    const auto device = [&input](const char* id, const char* nameKey, const char* glyph, double percent, int order) {
      input.devices.push_back({
          .id = id, .name = i18n::tr(nameKey), .glyph = glyph, .percent = percent, .lowThreshold = 20, .order = order
      });
    };
    device("phone", "desktop-widgets.edit.sample.phone", "device-mobile", 64.0, 0);
    device("buds", "desktop-widgets.edit.sample.buds", "device-airpods", 91.0, 1);
    device("mouse", "desktop-widgets.edit.sample.mouse", "mouse-2", 14.0, 2);
    return input;
  }

  NotesFacts note() {
    NotesFacts facts{.found = NotesFound::Read, .title = i18n::tr("desktop-widgets.edit.sample.note")};
    const auto line = [&facts](const char* key, bool done) {
      facts.lines.push_back(
          {.words = i18n::tr(key), .kind = desk::notes::LineKind::Check, .done = done, .when = std::nullopt}
      );
    };
    line("desktop-widgets.edit.sample.note-tickets", true);
    line("desktop-widgets.edit.sample.note-tent", false);
    line("desktop-widgets.edit.sample.note-asha", false);
    return facts;
  }

  NotesFacts tasks() {
    NotesFacts facts = note();
    facts.title = i18n::tr("desktop-widgets.gallery.names.todo");
    // As a list shows them: the ticked ones last.
    std::ranges::stable_partition(facts.lines, [](const NotesFactLine& line) { return !line.done; });
    return facts;
  }

  CountdownSettings countdown() {
    const auto day = std::chrono::floor<std::chrono::days>(now()) + std::chrono::days{24};
    return {.name = i18n::tr("desktop-widgets.edit.sample.note"), .date = std::chrono::year_month_day{day}};
  }

  SystemInput system() {
    SystemInput input{
        .cpuPercent = 24.0,
        .cores = 8,
        .memoryPercent = 48.0,
        .memoryUsedMb = 7864,
        .memoryTotalMb = 16384,
        .diskPercent = 63.0,
        .diskFreeBytes = 189'000'000'000,
        .downBytesPerSec = 2'400'000.0,
        .upBytesPerSec = 180'000.0,
    };
    for (int i = 0; i < 60; ++i) {
      const auto at = static_cast<float>(i);
      input.history.push_back({
          .cpu = 0.26F + 0.12F * std::sin(at * 0.31F) + 0.08F * std::sin(at * 0.83F),
          .memory = 0.46F + 0.02F * std::sin(at * 0.12F),
      });
    }
    return input;
  }

  PhoneInput phone() {
    return {
        .name = i18n::tr("desktop-widgets.edit.sample.phone"),
        .symbol = "device-mobile",
        .connection = i18n::tr("bar.widgets.phone.transport-wifi"),
        .connected = true,
        .battery = 64,
        .notifications = 2,
        .alerts = {
            {.id = 1,
             .app = i18n::tr("desktop-widgets.edit.sample.alert-app"),
             .title = i18n::tr("desktop-widgets.edit.sample.alert-one")},
            {.id = 2,
             .app = i18n::tr("desktop-widgets.edit.sample.alert-app-two"),
             .title = i18n::tr("desktop-widgets.edit.sample.alert-two")},
        },
    };
  }

  std::vector<RecentFile> files() {
    std::vector<RecentFile> out;
    // No such files: each shows the art of its type.
    for (const auto& [name, type] : std::to_array<std::pair<const char*, const char*>>({
             {"Tickets.pdf", "application/pdf"},
             {"Budget.xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
             {"Trail.jpg", "image/jpeg"},
             {"Packing.docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
             {"First Bloom.mp3", "audio/mpeg"},
             {"Slides.pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
         })) {
      FileInfo info;
      info.name = name;
      info.contentType = type;
      out.push_back({.path = name, .info = std::move(info)});
    }
    return out;
  }

} // namespace desktop_cards::sample
