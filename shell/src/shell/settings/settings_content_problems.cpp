#include "shell/settings/settings_content_problems.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_selection_style.h"
#include "system/crash_report.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <filesystem>

#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace settings {

  namespace {

    // Rows shown; each is one app and one kind of problem, with the newest.
    constexpr std::size_t kMaxRows = 20;

    // Units the desktop starts: the session services it ships and the app units it launches (app-*.scope, app-*.service).
    bool isDesktopUnit(std::string_view unit) {
      return unit == "andromeda.service" || unit == "xdg-desktop-portal-andromeda.service"
          || (unit.starts_with("andromeda-") && unit.ends_with(".service")) || unit.starts_with("app-");
    }

    std::string displayName(const std::string& exe) {
      const std::string base = std::filesystem::path(exe).filename().string();
      if (base == "andromeda") {
        return i18n::tr("settings.problems.desktop");
      }
      if (base == "andromeda-shell" || base == "noctalia") {
        return i18n::tr("settings.problems.shell");
      }
      // The system service's reports: a boot that never shut down, a kernel crash, a graphics hang.
      if (base == "boot" || base == "kernel") {
        return i18n::tr("settings.problems.pc");
      }
      if (base == "devcoredump") {
        return i18n::tr("settings.problems.graphics");
      }
      return base;
    }

    // "Today 16:43", "Yesterday 16:43", or "02 Nov 16:43".
    std::string whenText(std::int64_t timeUs) {
      const std::time_t then = static_cast<std::time_t>(timeUs / 1000000);
      const std::time_t now = std::time(nullptr);
      std::tm thenTm{};
      std::tm nowTm{};
      localtime_r(&then, &thenTm);
      localtime_r(&now, &nowTm);
      char clock[16];
      std::strftime(clock, sizeof(clock), "%H:%M", &thenTm);
      std::tm yesterday = nowTm;
      yesterday.tm_mday -= 1;
      std::mktime(&yesterday);
      if (thenTm.tm_year == nowTm.tm_year && thenTm.tm_yday == nowTm.tm_yday) {
        return i18n::tr("settings.problems.today", "time", clock);
      }
      if (thenTm.tm_year == yesterday.tm_year && thenTm.tm_yday == yesterday.tm_yday) {
        return i18n::tr("settings.problems.yesterday", "time", clock);
      }
      char date[32];
      std::strftime(date, sizeof(date), "%d %b %H:%M", &thenTm);
      return date;
    }

    // "settings.problems.froze" and, for several, "settings.problems.froze-times".
    std::string whatText(const CrashRecord& newest, std::size_t times) {
      const char* what = newest.kind == ProblemKind::Froze ? "froze"
          : newest.kind == ProblemKind::PowerOff           ? "power-off"
                                                           : "stopped";
      const std::string key = std::string("settings.problems.") + what;
      return times == 1 ? i18n::tr(key, "when", whenText(newest.timeUs))
                        : i18n::tr(key + "-times", "count", std::to_string(times), "when",
                                   whenText(newest.timeUs));
    }

  } // namespace

  std::vector<CrashRecord> parseCrashRecords(std::string_view jsonLines) {
    std::vector<CrashRecord> records;
    std::size_t start = 0;
    while (start < jsonLines.size()) {
      std::size_t end = jsonLines.find('\n', start);
      if (end == std::string_view::npos) {
        end = jsonLines.size();
      }
      const nlohmann::json entry = nlohmann::json::parse(jsonLines.substr(start, end - start), nullptr, false);
      start = end + 1;
      if (!entry.is_object()) {
        continue;
      }
      const auto field = [&entry](const char* key) {
        const auto it = entry.find(key);
        return it != entry.end() && it->is_string() ? it->get<std::string>() : std::string();
      };
      if (!isDesktopUnit(field("COREDUMP_USER_UNIT"))) {
        continue;
      }
      const std::string timeText = field("COREDUMP_TIMESTAMP");
      const std::string pidText = field("COREDUMP_PID");
      std::int64_t timeUs = 0;
      int pid = 0;
      std::from_chars(timeText.data(), timeText.data() + timeText.size(), timeUs);
      std::from_chars(pidText.data(), pidText.data() + pidText.size(), pid);
      records.push_back({.exe = field("COREDUMP_EXE"), .pid = pid, .timeUs = timeUs});
    }
    std::ranges::sort(records, std::ranges::greater{}, &CrashRecord::timeUs);
    return records;
  }

  void addReportRecords(std::vector<CrashRecord>& records, std::string_view json) {
    constexpr std::int64_t kSameCrashUs = 120'000'000;
    const nlohmann::json list = nlohmann::json::parse(json, nullptr, false);
    if (!list.is_array()) {
      return;
    }
    for (const auto& entry : list) {
      // A core dump without a report of ours is in the journal's list, where its unit says whether it counts.
      if (!entry.is_object() || entry.value("file", std::string()).empty()) {
        continue;
      }
      const std::string signal = entry.value("signal", std::string());
      const CrashRecord record{
          .exe = entry.value("component", std::string()),
          .pid = entry.value("pid", 0),
          .timeUs = entry.value("epoch", std::int64_t{0}) * 1'000'000,
          .kind = signal == "freeze" || signal == "devcoredump"  ? ProblemKind::Froze
              : signal == "power-off" || signal == "kernel-crash" ? ProblemKind::PowerOff
                                                                  : ProblemKind::Stopped,
      };
      const bool known = std::ranges::any_of(records, [&record](const CrashRecord& other) {
        return other.pid == record.pid && other.kind == record.kind
            && std::abs(other.timeUs - record.timeUs) <= kSameCrashUs;
      });
      if (!known) {
        records.push_back(record);
      }
    }
    std::ranges::sort(records, std::ranges::greater{}, &CrashRecord::timeUs);
  }

  void addSettingsProblems(
      Flex& content, float scale, const std::optional<std::vector<CrashRecord>>& records, bool available
  ) {
    if (!records.has_value()) {
      return;
    }
    if (!available || records->empty()) {
      content.addChild(makeLabel(
          i18n::tr(available ? "settings.problems.empty" : "settings.problems.unavailable"),
          Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2)
      ));
    } else {
      Flex* list = addSettingsGroupCard(content, {}, scale);
      // Records are newest first: the first record of an app is its newest crash.
      std::vector<std::pair<const CrashRecord*, std::size_t>> apps;
      for (const CrashRecord& record : *records) {
        // By shown name: the shell's binaries share one name.
        const auto it = std::ranges::find_if(apps, [&record](const auto& app) {
          return app.first->kind == record.kind && displayName(app.first->exe) == displayName(record.exe);
        });
        if (it != apps.end()) {
          ++it->second;
        } else if (apps.size() < kMaxRows) {
          apps.emplace_back(&record, 1);
        }
      }
      for (const auto& [newest, times] : apps) {
        const CrashRecord& record = *newest;
        const std::int64_t at = record.timeUs / 1'000'000;
        list->addChild(ui::row(
            {.align = FlexAlign::Center,
             .gap = Style::spaceMd * scale,
             .minHeight = metrics::kRowHeightTwoLine * scale,
             .fillWidth = true},
            ui::glyph({
                .glyph = "alert-triangle",
                .glyphSize = Style::fontSizeTitle * scale,
                .color = colorSpecFromRole(ColorRole::Label2),
            }),
            ui::column(
                {.align = FlexAlign::Start, .gap = Style::spaceXs * 0.5F * scale, .flexGrow = 1.0F},
                makeLabel(
                    displayName(record.exe), Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label1),
                    FontWeight::Bold
                ),
                makeLabel(
                    whatText(record, times), Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2)
                )
            ),
            ui::button({
                .text = i18n::tr("settings.problems.save-report"),
                .fontSize = Style::fontSizeBody * scale,
                .controlHeight = Style::controlHeight * scale,
                .variant = ButtonVariant::Default,
                .onClick = [at]() { crash_report::save(at); },
            })
        ));
      }
      addSettingsRowSeparators(*list, scale);
    }
    content.addChild(ui::row(
        {.align = FlexAlign::Center, .fillWidth = true},
        ui::button({
            .text = i18n::tr("settings.problems.open-folder"),
            .glyph = "folder",
            .fontSize = Style::fontSizeBody * scale,
            .controlHeight = Style::controlHeight * scale,
            .variant = ButtonVariant::Default,
            .onClick = []() { crash_report::openDirectory(); },
        })
    ));
  }

} // namespace settings
