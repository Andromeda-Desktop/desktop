#include "shell/settings/settings_content_datetime.h"

#include "calendar/calendar_settings.h"
#include "config/locale_settings.h"
#include "control_center/control_center_settings.h"
#include "core/timer_manager.h"
#include "i18n/i18n.h"
#include "notes/notes_settings.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "time/time_format.h"
#include "tokens/settings.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <format>
#include <fstream>
#include <langinfo.h>
#include <locale.h>
#include <optional>

namespace settings {

  namespace {

    std::string zoneName() {
      try {
        return std::string(std::chrono::current_zone()->name());
      } catch (const std::exception&) {
        return {};
      }
    }

  } // namespace

  std::string zoneCity() {
    std::string name = zoneName();
    name = name.substr(name.rfind('/') + 1);
    std::ranges::replace(name, '_', ' ');
    return name;
  }

  namespace {

    using namespace page_rows;

    // "Kathmandu, UTC+5:45": the place and how far it is from UTC now, since a short code names several zones.
    std::string zonePlace(std::time_t when) {
      std::tm tm{};
      localtime_r(&when, &tm);
      const long minutes = std::labs(tm.tm_gmtoff) / 60;
      std::string offset = "UTC";
      if (minutes != 0) {
        offset += std::format("{}{}", tm.tm_gmtoff < 0 ? '-' : '+', minutes / 60);
        if (minutes % 60 != 0) {
          offset += std::format(":{:02}", minutes % 60);
        }
      }
      const std::string city = zoneCity();
      return city.empty() || city == offset ? offset : city + ", " + offset;
    }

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

    // The time as it runs, large, with the day and the zone's short name beside it.
    class LiveClock final : public Flex {
    public:
      LiveClock(std::string timeFormat, std::function<void()> changed, float scale)
          : m_timeFormat(std::move(timeFormat)), m_changed(std::move(changed)) {
        setDirection(FlexDirection::Horizontal);
        setAlign(FlexAlign::Center);
        setGap(Tokens::spaceP24 * scale);
        addChild(
            ui::label({
                .out = &m_time,
                .text = {},
                .fontSize = Tokens::componentSettingsFigure * scale,
                .fontWeight = FontWeight::SemiBold,
                .color = colorSpecFromRole(ColorRole::Label1),
                .maxLines = 1,
            })
        );
        auto day = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * scale});
        day->addChild(
            ui::label({
                .out = &m_date,
                .text = {},
                .fontSize = Tokens::typeTitle3.size * scale,
                .color = colorSpecFromRole(ColorRole::Label1),
                .maxLines = 1,
            })
        );
        day->addChild(
            ui::label({
                .out = &m_zone,
                .text = {},
                .fontSize = Style::fontSizeBody * scale,
                .color = colorSpecFromRole(ColorRole::Label2),
                .maxLines = 1,
            })
        );
        addChild(std::move(day));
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
        tzset(); // localtime_r alone keeps the zone it first read
        std::string time = formatLocal(m_timeFormat.c_str(), now);
        if (time == m_shown) {
          return false;
        }
        m_shown = std::move(time);
        m_time->setText(m_shown);
        m_date->setText(formatLocal("%A, %e %B %Y", now));
        m_zone->setText(zonePlace(now));
        return true;
      }

      std::string m_timeFormat;
      std::string m_shown;
      std::function<void()> m_changed;
      Label* m_time = nullptr;
      Label* m_date = nullptr;
      Label* m_zone = nullptr;
      Timer m_timer;
    };

    constexpr auto kClock24 = "%H:%M";
    constexpr auto kClock12 = "%I:%M %p";

    std::unique_ptr<Flex> switchRow(std::string title, bool on, float scale, std::function<void(bool)> change) {
      return group::row(
          std::move(title), ui::toggle({.checked = on, .scale = scale, .onChange = std::move(change)}), scale
      );
    }

    // The clock as it will show with its two ways to write it, then the zone.
    void addTime(Flex& content, const SettingsDateTimeContext& ctx, const RowPieces& rows) {
      const float scale = ctx.scale;
      const bool long24 = ctx.config == nullptr || formatIs24Hour(localeSettings(*ctx.config).timeFormat);
      auto now = group::card(scale);
      auto face = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      face->setPadding(Tokens::spaceP16 * scale, 0.0F);
      face->addChild(std::make_unique<LiveClock>(long24 ? kClock24 : kClock12, ctx.relayout, scale));
      face->addChild(ui::row({.flexGrow = 1.0F}));
      if (ctx.config != nullptr && ctx.setOverride) {
        face->addChild(
            ui::segmented({
                .options =
                    std::vector<ui::SegmentedOption>{
                        {.label = i18n::tr("settings.datetime.hour-12")},
                        {.label = i18n::tr("settings.datetime.hour-24")},
                    },
                .selectedIndex = long24 ? std::size_t{1} : std::size_t{0},
                .scale = scale,
                .equalSegmentWidths = true,
                .onChange = [set = ctx.setOverride, format = localeSettings(*ctx.config).timeFormat](
                                std::size_t index
                            ) { set({"shell", "time_format"}, formatWithHourCycle(format, index == 1)); },
            })
        );
      }
      rows.add(*now, std::move(face), {rows.row("shell.time_format")});
      content.addChild(std::move(now));

      if (ctx.timedate == nullptr || !ctx.timedate->ready()) {
        content.addChild(pieces::note(i18n::tr("settings.datetime.unavailable"), scale));
        return;
      }
      const TimeDateService& td = *ctx.timedate;
      auto how = group::card(scale);
      how->addChild(switchRow(i18n::tr("settings.datetime.automatic"), td.ntp(), scale, ctx.setNtp));
      if (!td.ntp()) {
        const std::int64_t usec =
            td.timeUsec() > 0 ? td.timeUsec() : static_cast<std::int64_t>(std::time(nullptr)) * 1'000'000;
        how->addChild(group::row(
            i18n::tr("settings.datetime.set-time"),
            ui::input({
                .value = formatUtc(usec),
                .placeholder = std::string("YYYY-MM-DD HH:MM:SS"),
                .fontSize = Style::fontSizeBody * scale,
                .controlHeight = Style::controlHeight * scale,
                .width = kInputWidth * scale,
                .onSubmit = [set = ctx.setTimeText](const std::string& text) { set(text); },
            }),
            scale
        ));
      }
      // The current zone always shows, also before the time service answers or when its list lacks the zone.
      std::vector<std::string> zones = td.timezones();
      const std::string zone = td.timezone().empty() ? zoneName() : td.timezone();
      auto zoneIt = std::ranges::find(zones, zone);
      if (zoneIt == zones.end() && !zone.empty()) {
        zones.insert(zones.begin(), zone);
        zoneIt = zones.begin();
      }
      how->addChild(group::row(
          i18n::tr("settings.datetime.timezone"),
          select(
              zones, zoneIt != zones.end() ? std::optional<std::size_t>(zoneIt - zones.begin()) : std::nullopt, scale,
              [set = ctx.setTimezone, zones](std::size_t index) { set(zones[index]); }
          ),
          scale
      ));
      group::rule(*how, scale);
      content.addChild(std::move(how));
      if (!td.lastError().empty()) {
        content.addChild(pieces::note(td.lastError(), scale, ColorRole::DangerText));
      }
    }

    // How the date is written, what the calendar shows and reminds of: what "More" by the accounts holds.
    void addCalendarMore(Flex& card, const SettingsDateTimeContext& ctx, const RowPieces& rows) {
      const float scale = ctx.scale;
      const Config& cfg = *ctx.config;
      const auto writes = [set = ctx.setOverride](std::vector<std::string> path) {
        return [set, path = std::move(path)](bool on) { set(path, on); };
      };
      const std::time_t now = std::time(nullptr);
      std::vector<std::string> formats(kDatePresets.begin(), kDatePresets.end());
      std::vector<std::string> labels;
      for (const auto& format : formats) {
        labels.push_back(formatLocal(format.c_str(), now));
      }
      auto current = std::ranges::find(formats, localeSettings(cfg).dateFormat);
      if (current == formats.end()) {
        formats.push_back(localeSettings(cfg).dateFormat);
        labels.push_back(formatLocal(localeSettings(cfg).dateFormat.c_str(), now));
        current = formats.end() - 1;
      }
      const auto selected = static_cast<std::size_t>(current - formats.begin());
      rows.add(
          card,
          group::row(
              i18n::tr("settings.datetime.bar-date"),
              select(
                  std::move(labels), selected, scale,
                  [set = ctx.setOverride, formats](std::size_t index) { set({"shell", "date_format"}, formats[index]); }
              ),
              scale
          ),
          {rows.row("shell.date_format")}
      );
      card.addChild(group::link(i18n::tr("settings.datetime.first-weekday"), firstWeekday(), scale, ctx.openRegion));
      rows.add(
          card,
          switchRow(
              i18n::tr("settings.datetime.week-numbers"), controlCenterSettings(cfg).calendarTab.showWeekNumbers, scale,
              writes({"control_center", "calendar", "show_week_numbers"})
          ),
          {rows.row("control_center.calendar.show_week_numbers")}
      );
      card.addChild(switchRow(
          i18n::tr("settings.datetime.nepali-calendar"), controlCenterSettings(cfg).calendarTab.nepaliCalendar, scale,
          writes({"control_center", "calendar", "nepali_calendar"})
      ));
      const CalendarConfig& calendar = calendarSettings(cfg);
      if (calendar.enabled) {
        rows.add(
            card,
            switchRow(i18n::tr("settings.datetime.events"), calendar.enabled, scale, writes({"calendar", "enabled"})),
            {rows.row("calendar.enabled")}
        );
        card.addChild(switchRow(
            i18n::tr("settings.datetime.show-events"), controlCenterSettings(cfg).calendarTab.showEventsCard, scale,
            writes({"control_center", "calendar", "show_events_card"})
        ));
        rows.control(card, rows.row("calendar.dedupe_events"), i18n::tr("settings.datetime.merge-events"));
        rows.add(
            card,
            switchRow(
                i18n::tr("settings.datetime.reminders"), calendar.reminders.enabled, scale,
                writes({"calendar", "reminders", "enabled"})
            ),
            {rows.row("calendar.reminders.enabled")}
        );
        rows.control(
            card, rows.row("calendar.reminders.default_lead_minutes"), i18n::tr("settings.datetime.remind-before")
        );
      }
      rows.add(
          card,
          switchRow(
              i18n::tr("settings.datetime.note-reminders"), notesSettings(cfg).reminders, scale,
              writes({"notes", "reminders"})
          ),
          {rows.row("notes.reminders")}
      );
      if (const SettingEntry* rtc = rows.row("datetime.local_rtc"); rtc != nullptr) {
        rows.control(card, rtc, rtc->title);
      }
    }

    void addCalendar(Flex& content, const SettingsDateTimeContext& ctx, const RowPieces& rows) {
      const float scale = ctx.scale;
      const Config& cfg = *ctx.config;
      const bool more = rows.opened(
          ctx.parts, "calendar-more",
          {rows.row("shell.date_format"), rows.row("control_center.calendar.show_week_numbers"),
           rows.row("calendar.dedupe_events"), rows.row("calendar.reminders.enabled"),
           rows.row("calendar.reminders.default_lead_minutes"), rows.row("notes.reminders"),
           rows.row("datetime.local_rtc")}
      );
      Flex& card = group::add(
          content, i18n::tr("settings.datetime.accounts"), scale,
          rows.more(ctx.parts, "calendar-more", i18n::tr("settings.datetime.calendar"))
      );
      if (calendarSettings(cfg).enabled) {
        for (const auto& account : ctx.accounts) {
          auto row = group::link(account.name, account.status, scale, account.open);
          lead(*row, "calendar", scale);
          card.addChild(std::move(row));
        }
        if (ctx.addAccount) {
          card.addChild(group::row(
              i18n::tr("settings.datetime.add-account"),
              iconButton("plus", i18n::tr("settings.datetime.add-account"), scale, ctx.addAccount), scale
          ));
        }
      } else {
        rows.add(
            card,
            switchRow(
                i18n::tr("settings.datetime.events"), false, scale,
                [set = ctx.setOverride](bool on) { set({"calendar", "enabled"}, on); }
            ),
            {rows.row("calendar.enabled")}
        );
      }
      if (more) {
        addCalendarMore(card, ctx, rows);
      }
      group::rule(card, scale);
      // Where the events are kept, when that needs a hand.
      rows.buttons(content, SettingsSection::Calendar);
    }

  } // namespace

  void addSettingsDateTime(Flex& content, const SettingsDateTimeContext& ctx) {
    const RowPieces rows(*ctx.factory, ctx.rows);
    addTime(content, ctx, rows);
    if (ctx.config != nullptr && ctx.setOverride) {
      addCalendar(content, ctx, rows);
    }
  }

  void addSettingsWeather(
      Flex& content, SettingsControlFactory& factory, std::vector<const SettingEntry*> entries,
      const std::function<void()>& openPrivacy
  ) {
    const RowPieces rows(factory, std::move(entries));
    const SettingEntry* on = rows.row("weather.enabled");
    if (on == nullptr) {
      return;
    }
    const float scale = rows.scale();
    Flex& card = group::add(content, on->title, scale);
    rows.control(card, on, i18n::tr("settings.datetime.show-weather"));
    rows.control(card, rows.row("weather.unit"), i18n::tr("settings.datetime.weather-unit"));
    card.addChild(group::link(
        i18n::tr("settings.datetime.weather-where"), i18n::tr("settings.pages.privacy"), scale, openPrivacy
    ));
    group::rule(card, scale);
  }

} // namespace settings
