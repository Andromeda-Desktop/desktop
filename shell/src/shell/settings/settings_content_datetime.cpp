#include "shell/settings/settings_content_datetime.h"

#include "control_center/control_center_settings.h"
#include "core/timer_manager.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <ctime>
#include <format>
#include <fstream>
#include <langinfo.h>
#include <locale.h>
#include <optional>

namespace settings {

  namespace {

    using namespace page_rows;

    constexpr float kSelectWidth = 240.0F;
    constexpr float kInputWidth = kSelectWidth * 0.7F;
    constexpr auto kDatePresets = std::to_array<const char*>({"%A, %x", "%a %e %b", "%e %b", "%a %e %b %Y", "%x"});

    std::string formatUtc(std::int64_t usec) {
      const std::time_t seconds = static_cast<std::time_t>(usec / 1'000'000);
      std::tm tm{};
      gmtime_r(&seconds, &tm);
      return std::format(
          "{:04}-{:02}-{:02} {:02}:{:02}:{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
          tm.tm_sec
      );
    }

    std::string formatLocal(const char* format, std::time_t when) {
      std::tm tm{};
      localtime_r(&when, &tm);
      char buf[128]{};
      return std::strftime(buf, sizeof(buf), format, &tm) > 0 ? std::string(buf) : std::string{};
    }

    // The region localed sets (/etc/locale.conf LC_TIME, else LANG).
    std::string systemRegion() {
      std::ifstream conf("/etc/locale.conf");
      std::string lang;
      std::string time;
      for (std::string line; std::getline(conf, line);) {
        if (line.starts_with("LC_TIME=")) {
          time = line.substr(8);
        } else if (line.starts_with("LANG=")) {
          lang = line.substr(5);
        }
      }
      std::string region = time.empty() ? lang : time;
      std::erase(region, '"');
      return region;
    }

    // The region's first weekday: glibc first_weekday counts from week_1stday (19971130 = a Sunday).
    std::string firstWeekday() {
      locale_t loc = newlocale(LC_TIME_MASK, systemRegion().c_str(), nullptr);
      if (loc == nullptr) {
        return {};
      }
      constexpr long kSundayBase = 19971130;
      const auto week1 = reinterpret_cast<std::intptr_t>(nl_langinfo_l(_NL_TIME_WEEK_1STDAY, loc));
      const int base = week1 == kSundayBase ? 0 : 1;
      const int first = static_cast<unsigned char>(*nl_langinfo_l(_NL_TIME_FIRST_WEEKDAY, loc));
      const char* name = nl_langinfo_l(static_cast<nl_item>(DAY_1 + ((base + first - 1) % 7)), loc);
      std::string out = name != nullptr ? name : "";
      freelocale(loc);
      return out;
    }

    std::unique_ptr<Node> select(std::vector<std::string> options, std::optional<std::size_t> selected, float scale,
                                 std::function<void(std::size_t)> onChange) {
      return ui::select({
          .options = std::move(options),
          .selectedIndex = selected,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Style::fontSizeBody * scale,
          .width = kSelectWidth * scale,
          .onSelectionChanged = [onChange = std::move(onChange)](std::size_t index, std::string_view) {
            onChange(index);
          },
      });
    }

    // The time as it runs.
    class LiveClock final : public Flex {
    public:
      LiveClock(std::string timeFormat, std::function<void()> changed, float scale)
          : m_timeFormat(std::move(timeFormat)), m_changed(std::move(changed)) {
        setDirection(FlexDirection::Vertical);
        setAlign(FlexAlign::Start);
        setGap(Tokens::spaceP2 * scale);
        addChild(
            ui::label({
                .out = &m_time,
                .text = {},
                .fontSize = Tokens::typeTitle2.size * scale,
                .fontWeight = FontWeight::SemiBold,
                .color = colorSpecFromRole(ColorRole::Label1),
                .maxLines = 1,
            })
        );
        addChild(
            ui::label({
                .out = &m_date,
                .text = {},
                .fontSize = Style::fontSizeCaption * scale,
                .color = colorSpecFromRole(ColorRole::Label2),
                .maxLines = 1,
            })
        );
        (void)show();
        m_timer.startRepeating(std::chrono::seconds(1), [this] {
          if (show() && m_changed) {
            m_changed();
          }
        });
      }

    private:
      // True when it reads differently now.
      bool show() {
        const std::time_t now = std::time(nullptr);
        std::string time = formatLocal(m_timeFormat.c_str(), now);
        if (time == m_shown) {
          return false;
        }
        m_shown = std::move(time);
        m_time->setText(m_shown);
        m_date->setText(formatLocal("%A %e %B %Y", now));
        return true;
      }

      std::string m_timeFormat;
      std::string m_shown;
      std::function<void()> m_changed;
      Label* m_time = nullptr;
      Label* m_date = nullptr;
      Timer m_timer;
    };

    constexpr auto kClock24 = "%H:%M";
    constexpr auto kClock12 = "%I:%M %p";

    std::unique_ptr<Flex> switchLine(std::string title, bool on, float scale, std::function<void(bool)> change) {
      return pieces::line(
          {}, std::move(title), ui::toggle({.checked = on, .scale = scale, .onChange = std::move(change)}), scale
      );
    }

    void addTime(Flex& content, const SettingsDateTimeContext& ctx) {
      const float scale = ctx.scale;
      const bool long24 = ctx.config == nullptr || formatIs24Hour(ctx.config->shell.timeFormat);
      auto now = pieces::pairs(scale);
      auto clock =
          pieces::line({}, {}, std::make_unique<LiveClock>(long24 ? kClock24 : kClock12, ctx.relayout, scale), scale);
      clock->setPadding(Tokens::spaceP12 * scale, Tokens::spaceP16 * scale);
      now->addChild(std::move(clock));
      if (ctx.timedate == nullptr || !ctx.timedate->ready()) {
        content.addChild(std::move(now));
        content.addChild(pieces::note(i18n::tr("settings.datetime.unavailable"), scale));
        return;
      }
      const TimeDateService& td = *ctx.timedate;
      // The current zone always shows, also before ListTimezones answers or when it lacks the zone.
      std::vector<std::string> zones = td.timezones();
      auto zoneIt = std::ranges::find(zones, td.timezone());
      if (zoneIt == zones.end() && !td.timezone().empty()) {
        zones.insert(zones.begin(), td.timezone());
        zoneIt = zones.begin();
      }
      now->addChild(
          pieces::titled(
              i18n::tr("settings.datetime.timezone"),
              select(
                  zones, zoneIt != zones.end() ? std::optional<std::size_t>(zoneIt - zones.begin()) : std::nullopt,
                  scale, [set = ctx.setTimezone, zones](std::size_t index) { set(zones[index]); }
              ),
              scale
          )
      );
      content.addChild(std::move(now));

      auto how = pieces::pairs(scale);
      how->addChild(switchLine(i18n::tr("settings.datetime.automatic"), td.ntp(), scale, ctx.setNtp));
      if (!td.ntp()) {
        const std::int64_t usec =
            td.timeUsec() > 0 ? td.timeUsec() : static_cast<std::int64_t>(std::time(nullptr)) * 1'000'000;
        how->addChild(
            pieces::line(
                {}, i18n::tr("settings.datetime.set-time"),
                ui::input({
                    .value = formatUtc(usec),
                    .placeholder = std::string("YYYY-MM-DD HH:MM:SS"),
                    .fontSize = Style::fontSizeBody * scale,
                    .controlHeight = Style::controlHeight * scale,
                    .width = kInputWidth * scale,
                    .onSubmit = [set = ctx.setTimeText](const std::string& text) { set(text); },
                }),
                scale
            )
        );
      }
      content.addChild(std::move(how));
      if (!td.lastError().empty()) {
        content.addChild(pieces::note(td.lastError(), scale, ColorRole::DangerText));
      }
    }

    void addFormats(Flex& content, const SettingsDateTimeContext& ctx, const RowPieces& rows) {
      const float scale = ctx.scale;
      const ShellConfig& shell = ctx.config->shell;
      const std::time_t now = std::time(nullptr);
      content.addChild(pieces::heading(i18n::tr("settings.datetime.formats"), scale));
      auto formatPieces = pieces::pairs(scale);
      rows.add(
          *formatPieces,
          pieces::titled(
              i18n::tr("settings.datetime.clock"),
              ui::segmented({
                  .options =
                      std::vector<ui::SegmentedOption>{
                          {.label = formatLocal(kClock24, now)},
                          {.label = formatLocal(kClock12, now)},
                      },
                  .selectedIndex = formatIs24Hour(shell.timeFormat) ? std::size_t{0} : std::size_t{1},
                  .scale = scale,
                  .equalSegmentWidths = true,
                  .onChange = [set = ctx.setOverride, format = shell.timeFormat](
                                  std::size_t index
                              ) { set({"shell", "time_format"}, formatWithHourCycle(format, index == 0)); },
              }),
              scale
          ),
          {rows.row("shell.time_format")}
      );

      std::vector<std::string> formats(kDatePresets.begin(), kDatePresets.end());
      std::vector<std::string> labels;
      for (const auto& format : formats) {
        labels.push_back(formatLocal(format.c_str(), now));
      }
      auto current = std::ranges::find(formats, shell.dateFormat);
      if (current == formats.end()) {
        formats.push_back(shell.dateFormat);
        labels.push_back(formatLocal(shell.dateFormat.c_str(), now));
        current = formats.end() - 1;
      }
      const auto selected = static_cast<std::size_t>(current - formats.begin());
      rows.add(
          *formatPieces,
          pieces::titled(
              i18n::tr("settings.datetime.bar-date"),
              select(
                  std::move(labels), selected, scale,
                  [set = ctx.setOverride, formats](std::size_t index) { set({"shell", "date_format"}, formats[index]); }
              ),
              scale
          ),
          {rows.row("shell.date_format")}
      );
      content.addChild(std::move(formatPieces));
    }

    void addCalendar(Flex& content, const SettingsDateTimeContext& ctx, const RowPieces& rows) {
      const float scale = ctx.scale;
      const Config& cfg = *ctx.config;
      const auto writes = [set = ctx.setOverride](std::vector<std::string> path) {
        return [set, path = std::move(path)](bool on) { set(path, on); };
      };
      content.addChild(pieces::heading(i18n::tr("settings.datetime.calendar"), scale));
      auto shows = pieces::pairs(scale);
      auto weekday = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      weekday->addChild(makeLabel(firstWeekday(), Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2)));
      weekday->addChild(chevronButton(i18n::tr("settings.datetime.first-weekday"), scale, ctx.openRegion));
      shows->addChild(pieces::line({}, i18n::tr("settings.datetime.first-weekday"), std::move(weekday), scale));
      rows.add(
          *shows,
          switchLine(
              i18n::tr("settings.datetime.week-numbers"), controlCenterSettings(cfg).calendarTab.showWeekNumbers, scale,
              writes({"control_center", "calendar", "show_week_numbers"})
          ),
          {rows.row("control_center.calendar.show_week_numbers")}
      );
      shows->addChild(switchLine(
          i18n::tr("settings.datetime.nepali-calendar"), controlCenterSettings(cfg).calendarTab.nepaliCalendar, scale,
          writes({"control_center", "calendar", "nepali_calendar"})
      ));
      rows.add(
          *shows,
          switchLine(
              i18n::tr("settings.datetime.events"), cfg.calendar.enabled, scale, writes({"calendar", "enabled"})
          ),
          {rows.row("calendar.enabled")}
      );
      rows.add(
          *shows,
          switchLine(
              i18n::tr("settings.datetime.note-reminders"), cfg.notes.reminders, scale, writes({"notes", "reminders"})
          ),
          {rows.row("notes.reminders")}
      );
      content.addChild(std::move(shows));
      if (!cfg.calendar.enabled) {
        return;
      }

      std::unique_ptr<Node> add;
      if (ctx.addAccount) {
        add = plainButton(i18n::tr("settings.datetime.add-account"), ButtonVariant::Default, scale, ctx.addAccount);
      }
      content.addChild(pieces::heading(i18n::tr("settings.datetime.accounts"), scale, std::move(add)));
      auto accounts = pieces::pairs(scale);
      for (const auto& account : ctx.accounts) {
        accounts->addChild(
            pieces::app(
                symbol("calendar", Tokens::spaceP20 * scale, ColorRole::Label2), account.name,
                chevronButton(account.name, scale, account.open),
                ui::label({
                    .text = account.status,
                    .fontSize = Style::fontSizeCaption * scale,
                    .color = colorSpecFromRole(ColorRole::Label2),
                    .maxLines = 1,
                    .ellipsize = TextEllipsize::End,
                }),
                scale
            )
        );
      }
      if (accounts->children().empty()) {
        content.addChild(pieces::note(i18n::tr("settings.datetime.no-accounts"), scale));
      } else {
        content.addChild(std::move(accounts));
      }

      // Where the events are kept, when that needs a hand.
      rows.buttons(content, SettingsSection::Calendar);

      content.addChild(pieces::heading(i18n::tr("settings.datetime.events"), scale));
      auto events = pieces::pairs(scale);
      events->addChild(switchLine(
          i18n::tr("settings.datetime.show-events"), controlCenterSettings(cfg).calendarTab.showEventsCard, scale,
          writes({"control_center", "calendar", "show_events_card"})
      ));
      rows.line(*events, rows.row("calendar.dedupe_events"), i18n::tr("settings.datetime.merge-events"));
      rows.add(
          *events,
          switchLine(
              i18n::tr("settings.datetime.reminders"), cfg.calendar.reminders.enabled, scale,
              writes({"calendar", "reminders", "enabled"})
          ),
          {rows.row("calendar.reminders.enabled")}
      );
      rows.line(
          *events, rows.row("calendar.reminders.default_lead_minutes"), i18n::tr("settings.datetime.remind-before")
      );
      content.addChild(std::move(events));
    }

    void addWeather(Flex& content, const SettingsDateTimeContext& ctx, const RowPieces& rows) {
      const SettingEntry* on = rows.row("weather.enabled");
      if (on == nullptr) {
        return;
      }
      content.addChild(pieces::heading(on->title, ctx.scale));
      auto weather = pieces::pairs(ctx.scale);
      rows.line(*weather, on, i18n::tr("settings.datetime.show-weather"));
      rows.line(*weather, rows.row("weather.unit"), i18n::tr("settings.datetime.weather-unit"));
      content.addChild(std::move(weather));
      content.addChild(pieces::note(i18n::tr("settings.datetime.weather-note"), ctx.scale));
    }

  } // namespace

  void addSettingsDateTime(Flex& content, const SettingsDateTimeContext& ctx) {
    const RowPieces rows(*ctx.factory, ctx.rows);
    addTime(content, ctx);
    if (ctx.config != nullptr && ctx.setOverride) {
      addFormats(content, ctx, rows);
      addCalendar(content, ctx, rows);
      addWeather(content, ctx, rows);
    }
    if (const SettingEntry* rtc = rows.row("datetime.local_rtc"); rtc != nullptr) {
      content.addChild(pieces::heading(i18n::tr("settings.datetime.other-system"), ctx.scale));
      rows.line(content, rtc, rtc->title);
      content.addChild(pieces::note(i18n::tr("settings.datetime.local-rtc-description"), ctx.scale));
    }
  }

} // namespace settings
