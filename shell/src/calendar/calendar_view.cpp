#include "calendar/calendar_view.h"

#include "calendar/bikram_sambat.h"
#include "calendar/calendar_types.h"
#include "compositors/compositor_platform.h"
#include "core/deferred_call.h"
#include "core/ui_phase.h"
#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "render/core/color.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/grid_tile.h"
#include "ui/controls/grid_view.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/separator.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

  int daysInMonth(int year, int month) {
    const auto last =
        std::chrono::year{year} / std::chrono::month{static_cast<unsigned>(month + 1)} / std::chrono::last;
    return static_cast<int>(static_cast<unsigned>(last.day()));
  }

  std::string monthName(int month) {
    if (month < 0 || month > 11) {
      return {};
    }
    std::tm value{};
    value.tm_mon = month;
    value.tm_mday = 1;
#ifdef __GLIBC__
    return formatStrftime("%OB", value);
#else
    return formatStrftime("%B", value);
#endif
  }

  constexpr float kPassedEventAlpha = 0.55F;

  std::chrono::system_clock::time_point nextLocalMidnight(std::chrono::system_clock::time_point time) {
    const std::time_t raw = std::chrono::system_clock::to_time_t(time);
    std::tm local{};
    if (localtime_r(&raw, &local) == nullptr) {
      return time + std::chrono::hours{24};
    }
    local.tm_hour = 0;
    local.tm_min = 0;
    local.tm_sec = 0;
    ++local.tm_mday;
    local.tm_isdst = -1;
    const std::time_t next = std::mktime(&local);
    return next == static_cast<std::time_t>(-1) ? time + std::chrono::hours{24}
                                                : std::chrono::system_clock::from_time_t(next);
  }

  std::chrono::system_clock::time_point eventEndInstant(const CalendarEvent& event) {
    if (!event.allDay) {
      return std::max(event.end, event.start);
    }
    if (event.end > event.start) {
      return event.end;
    }
    return nextLocalMidnight(event.start);
  }

  int localDateKey(std::chrono::system_clock::time_point time) {
    const std::time_t raw = std::chrono::system_clock::to_time_t(time);
    std::tm value{};
    localtime_r(&raw, &value);
    return calendar_view::dateKey({.year = value.tm_year + 1900, .month = value.tm_mon, .day = value.tm_mday});
  }

  std::pair<int, int> localEventDayRange(const CalendarEvent& event) {
    const int start = localDateKey(event.start);
    auto endTime = event.end;
    if (event.allDay && event.end > event.start) {
      endTime -= std::chrono::hours{24};
    }
    return {start, std::max(start, localDateKey(endTime))};
  }

  ColorSpec eventColor(const CalendarEvent& event, float alpha = 1.0F) {
    ColorSpec spec = colorSpecFromRole(ColorRole::Accent);
    if (Color color; !event.colorHex.empty() && tryParseHexColor(event.colorHex, color)) {
      spec = fixedColorSpec(color);
    } else if (const auto role = colorRoleFromToken(event.colorHex); role.has_value()) {
      spec = colorSpecFromRole(*role);
    }
    spec.alpha = alpha;
    return spec;
  }

  std::unique_ptr<Flex> spacer(float width, float height) {
    auto result = ui::column({});
    result->setSize(width, height);
    return result;
  }

  calendar_view::Date dateOf(std::chrono::sys_days day) {
    const std::chrono::year_month_day ymd{day};
    return {
        .year = static_cast<int>(ymd.year()),
        .month = static_cast<int>(static_cast<unsigned>(ymd.month())) - 1,
        .day = static_cast<int>(static_cast<unsigned>(ymd.day())),
    };
  }

  std::chrono::sys_days sysDaysOf(calendar_view::Date date) {
    return std::chrono::sys_days{
        std::chrono::year{date.year} / std::chrono::month{static_cast<unsigned>(date.month + 1)}
        / std::chrono::day{static_cast<unsigned>(date.day)}
    };
  }

  // The shown month as Gregorian days: its first day, its length, its title and the weekday its rows start on.
  struct MonthSpan {
    std::chrono::sys_days first;
    int days = 0;
    std::string title;
    int firstDayOfWeek = 0;
  };

  MonthSpan gregorianSpan(int monthOffset) {
    const calendar_view::State state = calendar_view::stateForOffset(monthOffset);
    return {
        .first = sysDaysOf({.year = state.displayYear, .month = state.displayMonth, .day = 1}),
        .days = daysInMonth(state.displayYear, state.displayMonth),
        .title = monthName(state.displayMonth) + " " + std::to_string(state.displayYear),
        .firstDayOfWeek = localeFirstDayOfWeek(),
    };
  }

  // The B.S. month `monthOffset` months from today's; none outside the table.
  std::optional<MonthSpan> nepaliSpan(int monthOffset) {
    const auto today = bikram_sambat::fromGregorian(sysDaysOf(calendar_view::stateForOffset(0).current));
    if (!today.has_value()) {
      return std::nullopt;
    }
    const int index = bikram_sambat::monthIndex(today->year, today->month) + monthOffset;
    const int year = index / 12;
    const int month = index % 12;
    const auto first = bikram_sambat::toGregorian({.year = year, .month = month, .day = 1});
    if (!first.has_value()) {
      return std::nullopt;
    }
    // Nepali calendars print the week from Sunday, with Saturday, the weekly holiday, last.
    return MonthSpan{
        .first = *first,
        .days = bikram_sambat::daysInMonth(year, month),
        .title = std::string(bikram_sambat::monthName(month)) + " " + std::to_string(year),
        .firstDayOfWeek = 0,
    };
  }

  MonthSpan monthSpan(int monthOffset, calendar_view::CalendarSystem system) {
    if (system == calendar_view::CalendarSystem::Nepali) {
      if (auto span = nepaliSpan(monthOffset); span.has_value()) {
        return std::move(*span);
      }
    }
    return gregorianSpan(monthOffset);
  }

} // namespace

namespace calendar_view {

  State stateForOffset(int monthOffset) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);

    State state;
    state.current = {.year = local.tm_year + 1900, .month = local.tm_mon, .day = local.tm_mday};

    const auto currentMonth =
        std::chrono::year{state.current.year} / std::chrono::month{static_cast<unsigned>(state.current.month + 1)};
    const auto displayDate =
        std::chrono::year_month_day((currentMonth + std::chrono::months{monthOffset}) / std::chrono::day{1});
    state.displayYear = static_cast<int>(static_cast<std::int32_t>(displayDate.year()));
    state.displayMonth = static_cast<int>(static_cast<unsigned>(displayDate.month())) - 1;
    state.displayWeekday = static_cast<int>(std::chrono::weekday(std::chrono::sys_days{displayDate}).c_encoding());
    state.isCurrentMonth = state.displayYear == state.current.year && state.displayMonth == state.current.month;
    return state;
  }

  std::optional<int> monthOffsetOf(Date date, CalendarSystem system) {
    const Date today = stateForOffset(0).current;
    if (system == CalendarSystem::Gregorian) {
      return (date.year - today.year) * 12 + (date.month - today.month);
    }
    const auto from = bikram_sambat::fromGregorian(sysDaysOf(today));
    const auto to = bikram_sambat::fromGregorian(sysDaysOf(date));
    if (!from.has_value() || !to.has_value()) {
      return std::nullopt;
    }
    return bikram_sambat::monthIndex(to->year, to->month) - bikram_sambat::monthIndex(from->year, from->month);
  }

  bool monthAvailable(int monthOffset, CalendarSystem system) {
    return system == CalendarSystem::Gregorian || nepaliSpan(monthOffset).has_value();
  }

  std::string nepaliDateText(Date date) {
    if (!date.valid()) {
      return {};
    }
    const auto nepali = bikram_sambat::fromGregorian(sysDaysOf(date));
    if (!nepali.has_value()) {
      return {};
    }
    return std::format("{} {} {}", nepali->day, bikram_sambat::monthName(nepali->month), nepali->year);
  }

  int dateKey(Date date) noexcept { return date.year * 10000 + (date.month + 1) * 100 + date.day; }

  bool eventPassed(const CalendarEvent& event, std::chrono::system_clock::time_point now) {
    return eventEndInstant(event) < now;
  }

  bool eventHiddenAsPast(
      const CalendarEvent& event, std::chrono::system_clock::time_point now, bool hidePast, int thresholdMinutes
  ) {
    if (!hidePast) {
      return false;
    }
    return eventEndInstant(event) < now - std::chrono::minutes{std::max(thresholdMinutes, 0)};
  }

  int countHiddenPastEvents(
      const CalendarSnapshot& snapshot, Date selected, std::chrono::system_clock::time_point now, bool hidePast,
      int thresholdMinutes
  ) {
    const int selectedKey = dateKey(selected);
    if (!hidePast || selectedKey != localDateKey(now)) {
      return 0;
    }
    int count = 0;
    for (const CalendarEvent& event : snapshot.events) {
      const auto [start, end] = localEventDayRange(event);
      if (selectedKey >= start && selectedKey <= end && eventHiddenAsPast(event, now, hidePast, thresholdMinutes)) {
        ++count;
      }
    }
    return count;
  }

  void rebuildMonth(const MonthBuildOptions& options) {
    uiAssertNotRendering("calendar_view::rebuildMonth");
    while (!options.grid.children().empty()) {
      options.grid.removeChild(options.grid.children().front().get());
    }

    const State state = stateForOffset(options.monthOffset);
    const MonthSpan span = monthSpan(options.monthOffset, options.system);
    options.monthLabel.setText(span.title);
    const bool focusedOnToday = options.monthOffset == 0 && options.selected == state.current;
    if (!options.monthLabelTooltip.empty()) {
      options.monthLabel.setTooltip(options.monthLabelTooltip);
    } else if (focusedOnToday) {
      options.monthLabel.clearTooltip();
    } else {
      options.monthLabel.setTooltip(i18n::tr("control-center.calendar.today"));
    }

    const MonthLayout& layout = options.layout;
    const float weekOverhead = options.showWeekNumbers
        ? layout.weekColumnWidth + layout.weekLaneInset + layout.weekDividerWidth + layout.weekDaysGap
        : 0.0F;
    const float dayGridWidth = std::max(0.0F, layout.width - weekOverhead);

    const int firstDayOfWeek = span.firstDayOfWeek;
    std::array<std::string, 7> weekdays;
    for (int index = 0; index < 7; ++index) {
      std::tm value{};
      value.tm_wday = (firstDayOfWeek + index) % 7;
      value.tm_mday = 1;
      // Two letters, as the mockup weekday row (Mo Tu ...).
      weekdays[static_cast<std::size_t>(index)] = StringUtils::truncateUtf8CodePoints(formatStrftime("%a", value), 2);
    }

    auto weekdayRow = std::make_unique<GridView>();
    weekdayRow->setColumns(weekdays.size());
    weekdayRow->setColumnGap(layout.gap);
    weekdayRow->setStretchItems(true);
    weekdayRow->setSize(dayGridWidth, layout.weekdayHeight);
    weekdayRow->setMinCellHeight(layout.weekdayHeight);
    for (std::size_t index = 0; index < weekdays.size(); ++index) {
      auto tile = std::make_unique<GridTile>();
      tile->setDirection(FlexDirection::Vertical);
      tile->setAlign(FlexAlign::Center);
      tile->setJustify(FlexJustify::Center);
      const int weekday = (firstDayOfWeek + static_cast<int>(index)) % 7;
      tile->addChild(
          ui::label({
              .text = weekdays[index],
              .fontSize = Tokens::typeFootnote.size * options.scale,
              .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeFootnote.weight)),
              .fontFamily = options.fontFamily,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          })
      );
      weekdayRow->addChild(std::move(tile));
    }

    // The 42 cells as Gregorian days: the month's own days, led and trailed by its neighbours'.
    const auto weekdayOfFirst = static_cast<int>(std::chrono::weekday(span.first).c_encoding());
    const int firstWeekdayOffset = (weekdayOfFirst - firstDayOfWeek + 7) % 7;
    const std::chrono::sys_days firstCell = span.first - std::chrono::days{firstWeekdayOffset};
    const auto cellDate = [firstCell](int index) { return dateOf(firstCell + std::chrono::days{index}); };
    const auto inMonthCell = [&](int index) {
      return index >= firstWeekdayOffset && index < firstWeekdayOffset + span.days;
    };

    std::array<std::vector<ColorSpec>, 42> eventDots;
    if (options.snapshot != nullptr) {
      const int firstKey = dateKey(cellDate(firstWeekdayOffset));
      const int lastKey = dateKey(cellDate(firstWeekdayOffset + span.days - 1));
      const auto now = std::chrono::system_clock::now();
      for (const CalendarEvent& event : options.snapshot->events) {
        const auto [eventStart, eventEnd] = localEventDayRange(event);
        if (eventEnd < firstKey || eventStart > lastKey) {
          continue;
        }
        const float eventAlpha = eventPassed(event, now) ? kPassedEventAlpha : 1.0F;
        const ColorSpec color = eventColor(event, eventAlpha);
        for (int index = firstWeekdayOffset; index < firstWeekdayOffset + span.days; ++index) {
          const int key = dateKey(cellDate(index));
          auto& dots = eventDots[static_cast<std::size_t>(index)];
          if (key >= eventStart && key <= eventEnd && dots.size() < 3) {
            dots.push_back(color);
          }
        }
      }
    }

    auto dayGrid = std::make_unique<GridView>();
    dayGrid->setColumns(7);
    dayGrid->setColumnGap(layout.gap);
    dayGrid->setStretchItems(true);
    dayGrid->setSize(dayGridWidth, 6.0F * layout.dayCellHeight + 5.0F * layout.gap);
    dayGrid->setMinCellHeight(layout.dayCellHeight);

    for (int index = 0; index < 42; ++index) {
      const Date date = cellDate(index);
      const bool inMonth = inMonthCell(index);
      const int monthShift = inMonth ? 0 : (index < firstWeekdayOffset ? -1 : 1);
      // Each cell shows its day in the shown calendar; the neighbours' days too.
      int dayNumber = date.day;
      if (options.system == CalendarSystem::Nepali) {
        if (const auto nepali = bikram_sambat::fromGregorian(firstCell + std::chrono::days{index}); nepali.has_value()) {
          dayNumber = nepali->day;
        }
      }

      auto tile = std::make_unique<GridTile>();
      tile->setDirection(FlexDirection::Vertical);
      tile->setAlign(FlexAlign::Center);
      tile->setJustify(FlexJustify::Center);

      auto button = ui::button({
          .text = std::to_string(dayNumber),
          .fontSize = Style::fontSizeBody * options.scale,
          .contentAlign = ButtonContentAlign::Center,
          .variant = ButtonVariant::Ghost,
          .minWidth = layout.dayButtonSize,
          .minHeight = layout.dayButtonSize,
          .padding = 0.0F,
          .radius = layout.dayButtonSize * 0.5F,
          .width = layout.dayButtonSize,
          .height = layout.dayButtonSize,
      });
      if (button->label() != nullptr) {
        button->label()->setFontFamily(options.fontFamily);
      }

      // Today = accent circle; the selected day (when not today) = fill_2 circle; other months label_3.
      const bool isToday = inMonth && date == state.current;
      if (!inMonth) {
        Button::ButtonPalette muted = Button::defaultPalette(ButtonVariant::Ghost);
        muted.normal.label = colorSpecFromRole(ColorRole::Label3);
        button->setCustomPalette(muted);
      } else if (isToday) {
        button->setVariant(ButtonVariant::Primary);
        if (button->label() != nullptr) {
          button->label()->setFontWeight(FontWeight::SemiBold);
        }
      } else if (options.selected == date) {
        Button::ButtonPalette selected = Button::defaultPalette(ButtonVariant::Ghost);
        selected.normal.bg = colorSpecFromRole(ColorRole::Fill2);
        selected.hover.bg = selected.pressed.bg = colorSpecFromRole(ColorRole::Fill3);
        button->setCustomPalette(selected);
      }
      if (inMonth && !isToday && button->label() != nullptr) {
        button->label()->setFontWeight(FontWeight::Medium);
      }

      const auto selectDate = [callback = options.onDateSelected, date, monthShift] {
        if (callback) {
          callback(date, monthShift);
        }
      };
      button->setOnClick(selectDate);
      if (options.onDateRightClicked) {
        button->setOnRightClick([callback = options.onDateRightClicked, date] { callback(date); });
      }

      // The dots overlay the button's foot, 2 above the cell bottom (proto .o-d.ev::after), so the digit stays centred.
      if (inMonth) {
        const auto& colors = eventDots[static_cast<std::size_t>(index)];
        const float n = static_cast<float>(colors.size());
        float x = (layout.dayButtonSize - n * layout.dotDiameter - std::max(0.0F, n - 1.0F) * layout.dotGap) * 0.5F;
        const float y = (layout.dayCellHeight + layout.dayButtonSize) * 0.5F - layout.dotGap - layout.dotDiameter;
        for (const ColorSpec& color : colors) {
          auto dot = ui::box({
              .fill = isToday ? colorSpecFromRole(ColorRole::OnAccent) : color,
              .radius = layout.dotDiameter * 0.5F,
              .width = layout.dotDiameter,
              .height = layout.dotDiameter,
          });
          dot->setParticipatesInLayout(false);
          dot->setPosition(x, y);
          button->addChild(std::move(dot));
          x += layout.dotDiameter + layout.dotGap;
        }
      }
      tile->addChild(std::move(button));
      dayGrid->addChild(std::move(tile));
    }

    const float gridHeight = layout.weekdayHeight + layout.gap + 6.0F * layout.dayCellHeight + 5.0F * layout.gap;
    auto days = ui::column({.gap = layout.gap});
    days->setSize(dayGridWidth, gridHeight);
    days->addChild(std::move(weekdayRow));
    days->addChild(std::move(dayGrid));

    if (options.showWeekNumbers) {
      auto weekColumn = ui::column({.align = FlexAlign::Center, .gap = layout.gap});
      weekColumn->addChild(spacer(layout.weekColumnWidth, layout.weekdayHeight));

      const int thursdayColumn = (4 - firstDayOfWeek + 7) % 7;
      const auto firstThursday = firstCell + std::chrono::days{thursdayColumn};
      for (int row = 0; row < 6; ++row) {
        auto labelBox = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center});
        labelBox->setSize(layout.weekColumnWidth, layout.dayButtonSize);
        labelBox->addChild(
            ui::label({
                .text = std::format("{:%V}", firstThursday + std::chrono::days{row * 7}),
                .fontSize = Style::fontSizeCaption * options.scale,
                .fontFamily = options.fontFamily,
                .color = colorSpecFromRole(ColorRole::Label2, 0.7F),
                .maxLines = 1,
            })
        );
        auto weekCell = ui::column({
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .gap = layout.dotGap,
        });
        weekCell->setSize(layout.weekColumnWidth, layout.dayCellHeight);
        weekCell->addChild(std::move(labelBox));
        weekCell->addChild(spacer(layout.weekColumnWidth, layout.dotDiameter));
        weekColumn->addChild(std::move(weekCell));
      }
      weekColumn->setSize(layout.weekColumnWidth, gridHeight);

      auto row = ui::row({.gap = 0.0F});
      row->setSize(layout.width, gridHeight);
      row->addChild(std::move(weekColumn));
      if (layout.weekLaneInset > 0.0F) {
        row->addChild(spacer(layout.weekLaneInset, gridHeight));
      }
      if (layout.weekDividerWidth > 0.0F) {
        row->addChild(
            ui::separator({
                .thickness = layout.weekDividerWidth,
                .orientation = SeparatorOrientation::VerticalRule,
                .width = layout.weekDividerWidth,
                .height = gridHeight,
            })
        );
      }
      if (layout.weekDaysGap > 0.0F) {
        row->addChild(spacer(layout.weekDaysGap, gridHeight));
      }
      row->addChild(std::move(days));
      options.grid.addChild(std::move(row));
    } else {
      options.grid.addChild(std::move(days));
    }
    options.grid.setSize(layout.width, gridHeight);
  }

  namespace {

    // Row at the top of the list: "Show N past events" / "Hide N past events"; clicking flips state->showHiddenPast.
    // Left-aligned with no resting fill so it reads like the event rows below it.
    std::unique_ptr<Flex> buildHiddenPastToggle(const EventListBuildOptions& options, int count, bool expanded) {
      const float scale = options.scale;
      const std::string text = i18n::trp(
          expanded ? "control-center.calendar.hide-past-events" : "control-center.calendar.show-past-events",
          static_cast<long>(count)
      );
      Flex* chip = nullptr;
      Label* label = nullptr;
      Glyph* glyph = nullptr;
      auto node = ui::row(
          {.out = &chip,
           .align = FlexAlign::Center,
           .justify = FlexJustify::Start,
           .gap = Style::spaceSm * scale,
           .paddingV = Style::spaceXs * scale,
           .radius = Style::scaledRadius(Tokens::radiusR8, scale)},
          ui::glyph({
              .out = &glyph,
              .glyph = expanded ? "chevron-up" : "chevron-down",
              .glyphSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .flexGrow = 0.0F,
          }),
          ui::label({
              .out = &label,
              .text = text,
              .fontSize = Style::fontSizeCaption * scale,
              .fontFamily = options.fontFamily,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          })
      );

      auto area = ui::inputArea({});
      area->setParticipatesInLayout(false);
      area->setZIndex(1);
      area->setCursorShape(CursorShape::Pointer);
      const auto setHovered = [chip, label, glyph, requestRedraw = options.requestRedraw](bool hovered) {
        if (hovered) {
          chip->setFill(colorSpecFromRole(ColorRole::Fill3));
        } else {
          chip->clearFill();
        }
        const ColorSpec color = colorSpecFromRole(hovered ? ColorRole::Label1 : ColorRole::Label2);
        label->setColor(color);
        glyph->setColor(color);
        if (requestRedraw) {
          requestRedraw();
        }
      };
      area->setOnEnter([setHovered](const InputArea::PointerData&) { setHovered(true); });
      area->setOnLeave([setHovered] { setHovered(false); });
      area->setOnClick([state = options.state, toggle = options.onToggleHiddenPast](const InputArea::PointerData&) {
        state->showHiddenPast = !state->showHiddenPast;
        if (toggle) {
          toggle();
        }
      });
      options.state->linkOverlays.push_back({.row = chip, .area = area.get()});
      chip->addChild(std::move(area));
      return node;
    }

  } // namespace

  void rebuildEventList(const EventListBuildOptions& options) {
    uiAssertNotRendering("calendar_view::rebuildEventList");
    Flex* content = options.scroll.content();
    if (content == nullptr || !options.selected.valid()) {
      return;
    }
    content->setDirection(FlexDirection::Vertical);
    content->setAlign(FlexAlign::Stretch);
    content->setGap(Style::spaceSm * options.scale);
    if (options.state != nullptr) {
      options.state->linkOverlays.clear();
    }
    while (!content->children().empty()) {
      content->removeChild(content->children().front().get());
    }

    std::tm selected{};
    selected.tm_year = options.selected.year - 1900;
    selected.tm_mon = options.selected.month;
    selected.tm_mday = options.selected.day;
    selected.tm_isdst = -1;
    const std::time_t selectedRaw = std::mktime(&selected);
    if (options.title != nullptr) {
      options.title->setText(formatLocalUnixTime(static_cast<std::int64_t>(selectedRaw), options.dateFormat));
    }

    const float dotWidth = Style::spaceXs * options.scale;
    const float rowGap = Style::spaceSm * options.scale;
    const float textMaxWidth =
        std::max(40.0F, options.scroll.contentViewportWidth(options.reserveScrollbarGutter) - dotWidth - rowGap);
    const float linkGlyphSize = Style::fontSizeCaption * options.scale;
    const float linkGlyphGap = Style::spaceXs * options.scale;
    const int selectedKey = dateKey(options.selected);
    const auto now = std::chrono::system_clock::now();
    const bool selectedIsToday = selectedKey == localDateKey(now);
    bool hasEvents = false;
    const bool expanded = options.state != nullptr && options.state->showHiddenPast;
    if (options.snapshot != nullptr && options.state != nullptr) {
      const int hiddenCount = countHiddenPastEvents(
          *options.snapshot, options.selected, now, options.hidePastEvents, options.pastEventsThresholdMinutes
      );
      if (hiddenCount > 0) {
        content->addChild(buildHiddenPastToggle(options, hiddenCount, expanded));
      }
    }
    if (options.snapshot != nullptr) {
      for (const CalendarEvent& event : options.snapshot->events) {
        const auto [start, end] = localEventDayRange(event);
        if (selectedKey < start || selectedKey > end) {
          continue;
        }
        if (selectedIsToday
            && !expanded
            && eventHiddenAsPast(event, now, options.hidePastEvents, options.pastEventsThresholdMinutes)) {
          continue;
        }
        hasEvents = true;
        const std::string& link = event.url.empty() ? event.webUrl : event.url;
        const bool hasLink = options.state != nullptr && !link.empty();
        const float timeMaxWidth =
            hasLink ? std::max(40.0F, textMaxWidth - linkGlyphSize - linkGlyphGap) : textMaxWidth;
        const float eventAlpha = eventPassed(event, now) ? kPassedEventAlpha : 1.0F;

        std::string timeText;
        if (event.allDay) {
          timeText = i18n::tr("control-center.calendar.all-day");
        } else {
          const std::time_t raw = std::chrono::system_clock::to_time_t(event.start);
          timeText = formatLocalUnixTime(static_cast<std::int64_t>(raw), options.timeFormat);
        }

        Label* timeLabel = nullptr;
        Glyph* linkGlyph = nullptr;
        Label* titleLabel = nullptr;
        auto time = ui::label({
            .out = &timeLabel,
            .text = timeText,
            .fontSize = Style::fontSizeCaption * options.scale,
            .fontFamily = options.fontFamily,
            .color = colorSpecFromRole(ColorRole::Label2, eventAlpha),
            .maxWidth = timeMaxWidth,
            .maxLines = 1,
        });
        std::unique_ptr<Node> timeLine = std::move(time);
        if (hasLink) {
          timeLine = ui::row(
              {.align = FlexAlign::Center, .gap = linkGlyphGap}, std::move(timeLine),
              ui::glyph({
                  .out = &linkGlyph,
                  .glyph = "external-link",
                  .glyphSize = linkGlyphSize,
                  .color = colorSpecFromRole(ColorRole::Label2, eventAlpha),
                  .flexGrow = 0.0F,
              })
          );
        }

        auto details = ui::column(
            {.align = FlexAlign::Start, .gap = Style::spaceXs * 0.5F * options.scale, .flexGrow = 1.0F},
            ui::label({
                .out = &titleLabel,
                .text = event.title.empty() ? i18n::tr("control-center.calendar.events") : event.title,
                .fontSize = Style::fontSizeBody * options.scale,
                .fontFamily = options.fontFamily,
                .color = colorSpecFromRole(ColorRole::Label1, eventAlpha),
                .maxWidth = textMaxWidth,
                .maxLines = 3,
            }),
            std::move(timeLine)
        );

        Flex* eventRow = nullptr;
        auto eventRowNode = ui::row(
            {.out = &eventRow, .align = FlexAlign::Stretch, .gap = rowGap},
            ui::box({
                .fill = eventColor(event, eventAlpha),
                .radius = dotWidth * 0.5F,
                .width = dotWidth,
                .flexGrow = 0.0F,
            }),
            std::move(details)
        );
        if (hasLink && eventRow != nullptr) {
          auto area = ui::inputArea({});
          area->setParticipatesInLayout(false);
          area->setZIndex(1);
          area->setCursorShape(CursorShape::Pointer);
          area->setTooltip(link);

          Flex* row = eventRow;
          row->setRadius(Style::scaledRadius(Tokens::radiusR8, options.scale));
          const auto setHovered = [row, titleLabel, timeLabel, linkGlyph, eventAlpha,
                                   requestRedraw = options.requestRedraw](bool hovered) {
            if (hovered) {
              row->setFill(colorSpecFromRole(ColorRole::Fill3));
            } else {
              row->clearFill();
            }
            const ColorSpec titleColor =
                colorSpecFromRole(hovered ? ColorRole::Label1 : ColorRole::Label1, eventAlpha);
            const ColorSpec detailColor =
                colorSpecFromRole(hovered ? ColorRole::Label1 : ColorRole::Label2, eventAlpha);
            titleLabel->setColor(titleColor);
            timeLabel->setColor(detailColor);
            linkGlyph->setColor(detailColor);
            if (requestRedraw) {
              requestRedraw();
            }
          };
          area->setOnEnter([setHovered](const InputArea::PointerData&) { setHovered(true); });
          area->setOnLeave([setHovered] { setHovered(false); });
          area->setOnClick([platform = options.platform, url = link](const InputArea::PointerData&) {
            // The token request dispatches Wayland events, which can destroy the input dispatcher running this click.
            DeferredCall::callLater([platform, url] {
              const std::string token = platform != nullptr
                  ? platform->requestActivationToken(platform->lastPointerSurface())
                  : std::string{};
              (void)net::openInBrowser(url, token);
            });
          });

          options.state->linkOverlays.push_back({.row = row, .area = area.get()});
          eventRow->addChild(std::move(area));
        }
        content->addChild(std::move(eventRowNode));
      }
    }

    if (!hasEvents) {
      content->addChild(
          ui::label({
              .text = i18n::tr("control-center.calendar.no-events"),
              .fontSize = Style::fontSizeBody * options.scale,
              .fontFamily = options.fontFamily,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          })
      );
    }
  }

  std::pair<int, int> eventDayRange(const CalendarEvent& event) { return localEventDayRange(event); }

  void layoutEventLinkOverlays(const EventListState& state) {
    for (const auto& [row, area] : state.linkOverlays) {
      if (row == nullptr || area == nullptr) {
        continue;
      }
      area->setPosition(0.0F, 0.0F);
      area->setFrameSize(row->width(), row->height());
    }
  }

} // namespace calendar_view
