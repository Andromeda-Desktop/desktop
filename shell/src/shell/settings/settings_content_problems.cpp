#include "shell/settings/settings_content_problems.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "system/crash_report.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <charconv>
#include <ctime>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace settings {

  namespace {

    // Apps shown; each row is one app with its newest crash.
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

  void addSettingsProblems(Flex& content, const SettingsProblemsContext& ctx) {
    const float scale = ctx.scale;
    if (ctx.records == nullptr) {
      content.addChild(pieces::note(i18n::tr("settings.services-page.loading"), scale));
    } else if (!ctx.available || ctx.records->empty()) {
      content.addChild(
          pieces::note(i18n::tr(ctx.available ? "settings.problems.empty" : "settings.problems.unavailable"), scale)
      );
    } else {
      // Records are newest first: the first record of an app is its newest crash.
      std::vector<std::pair<const CrashRecord*, std::size_t>> apps;
      for (const CrashRecord& record : *ctx.records) {
        // By shown name: the shell's binaries share one name.
        const auto it = std::ranges::find(apps, displayName(record.exe),
                                          [](const auto& app) { return displayName(app.first->exe); });
        if (it != apps.end()) {
          ++it->second;
        } else if (apps.size() < kMaxRows) {
          apps.emplace_back(&record, 1);
        }
      }
      auto tiles = pieces::pairs(scale);
      for (const auto& [newest, times] : apps) {
        const std::string when = whenText(newest->timeUs);
        tiles->addChild(
            pieces::app(
                page_rows::symbol("alert-triangle", Tokens::spaceP20 * scale, ColorRole::Label2),
                displayName(newest->exe),
                page_rows::plainButton(
                    i18n::tr("settings.problems.save-report"), ButtonVariant::Default, scale,
                    [pid = newest->pid] { crash_report::save(pid); }
                ),
                ui::label({
                    .text = times == 1
                        ? i18n::tr("settings.problems.stopped", "when", when)
                        : i18n::tr("settings.problems.stopped-times", "count", std::to_string(times), "when", when),
                    .fontSize = Style::fontSizeCaption * scale,
                    .color = colorSpecFromRole(ColorRole::Label2),
                    .maxLines = 1,
                    .ellipsize = TextEllipsize::End,
                }),
                scale
            )
        );
      }
      content.addChild(std::move(tiles));
    }
    const RowPieces rows(*ctx.factory, ctx.rows);
    content.addChild(pieces::heading(i18n::tr("settings.problems.reports"), scale));
    auto reports = pieces::pairs(scale);
    reports->addChild(
        pieces::line(
            "folder", i18n::tr("settings.problems.saved"),
            page_rows::plainButton(
                i18n::tr("settings.problems.open-folder"), ButtonVariant::Default, scale,
                [] { crash_report::openDirectory(); }
            ),
            scale
        )
    );
    const SettingEntry* freezes = rows.row("andromeda.general.developer_diagnostics");
    rows.line(*reports, freezes, i18n::tr("settings.problems.freezes"), "clock");
    content.addChild(std::move(reports));
    if (freezes != nullptr) {
      content.addChild(pieces::note(i18n::tr("settings.problems.freezes-note"), scale));
    }
  }

} // namespace settings
