#include "shell/calendar/calendar_page.h"
#include "core/input/cursor_shape.h"
#include "core/input/pointer_axis.h"

#include "calendar/calendar_service.h"
#include "calendar/calendar_settings.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "control_center/control_center_settings.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "render/animation/animation.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "shell/panel/glass_piece.h"
#include "shell/panel/panel_button_style.h"
#include "shell/panel/panel_manager.h"
#include "shell/sheet_page.h"
#include "system/desktop_entry_launch.h"
#include "system/weather_service.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "calendar/calendar_view.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/hover_fade.h"
#include "tokens/round_icon.h"
#include "tokens/sheet.h"
#include "tokens/tile.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <wayland-client-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  // Month card (DESIGN.md "Clock calendar"): nav row 32, weekday row 24, day cells 36 with a 28 circle and a 4 dot.
  TOKENS_LIVE(kCalendarGridGap, Tokens::spaceP4);
  TOKENS_LIVE(kCalendarNavButtonSize, Tokens::sizeControlS);
  TOKENS_LIVE(kCalendarWeekdayRowHeight, Tokens::sizeControlS);
  TOKENS_LIVE(kCalendarHeaderHeight, Tokens::sizeControlM);
  TOKENS_LIVE(kCalendarDayCellHeight, Tokens::sizeControlM + Tokens::spaceP4);
  TOKENS_LIVE(kCalendarDayButtonSize, Tokens::sizeControlS + Tokens::spaceP4);
  // Three event rows show before the list scrolls.
  TOKENS_LIVE(kEventsHeight, Tokens::sizeRow * 3);
  constexpr float kCalendarLayoutEpsilon = 0.5F;
  // Week-number column: a fraction of a day column so it stays visually subordinate, floored at the
  // width of the two digits it holds (as a multiple of the caption font size) so it can never clip.
  constexpr float kCalendarWeekColumnRatio = 0.55F;
  constexpr float kCalendarWeekColumnMinFontScale = 1.45F;

} // namespace

CalendarPage::CalendarPage(
    ConfigService* config, CalendarService* calendar, WeatherService* weather, CompositorPlatform* platform, Layout layout,
    CountdownService* timers
)
    : m_layout(layout), m_config(config), m_calendar(calendar), m_weather(weather), m_platform(platform) {
  if (timers != nullptr) {
    m_timerCard = std::make_unique<TimerCard>(*timers, TimerCard::Hooks{
        .refresh = [] { PanelManager::instance().refresh(); },
        .redraw = [] { PanelManager::instance().requestRedraw(); },
        .other = [] { PanelManager::instance().openPanel("launcher", PanelOpenRequest{.context = "timer "}); },
    });
  }
}

std::unique_ptr<Flex> CalendarPage::create() {
  const float scale = contentScale();

  if (m_calendar != nullptr && !m_changeCallbackRegistered) {
    m_changeCallbackRegistered = true;
    (void)m_calendar->addChangeCallback([this] {
      m_eventsDirty = true;
      PanelManager::instance().refresh();
    });
  }

  if (m_config != nullptr) {
    const auto& calendarTab = controlCenterSettings(m_config->config()).calendarTab;
    m_showEventsCard = calendarTab.showEventsCard;
    m_showWeekNumbers = calendarTab.showWeekNumbers;
    const auto system = calendarTab.nepaliCalendar ? calendar_view::CalendarSystem::Nepali
                                                   : calendar_view::CalendarSystem::Gregorian;
    if (system != m_system) {
      m_system = system;
      focusToday();
    }
  }

  // One-column clock sheet (.agent/DESIGN.md "Clock calendar + CC connectivity", direction A).
  auto tab = ui::column({
      .out = &m_rootLayout,
      .align = FlexAlign::Stretch,
      .gap = Tokens::componentSheetGap * scale,
  });

  const bool pieces = m_layout == Layout::Pieces;
  auto dateHeader = ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .paddingH = Tokens::spaceP4 * scale,
       .height = Tokens::componentSheetDetailHeader * scale},
      ui::column(
          {.align = FlexAlign::Start, .flexGrow = 1.0F},
          ui::label({
              .out = &m_weekdayLabel,
              .fontSize = Tokens::typeFootnote.size * scale,
              .fontWeight = FontWeight::Medium,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
          }),
          ui::label({
              .out = &m_todayLabel,
              .fontSize = Tokens::typeTitle2.size * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
          })
      ),
      ui::button({
          .out = &m_todayButton,
          .text = i18n::tr("control-center.calendar.today"),
          .fontSize = Tokens::typeFootnote.size * scale,
          .variant = ButtonVariant::Default,
          .minHeight = Tokens::sizeControlS * scale,
          .paddingH = Tokens::spaceP8 * scale,
          .radius = Style::scaledRadius(Tokens::radiusR8, scale),
          .onClick =
              [this] {
                focusToday();
                PanelManager::instance().refresh();
              },
      })
  );
  m_weekdayLabel->setLineHeight(Tokens::typeFootnote.line * scale);
  m_todayLabel->setLineHeight(Tokens::typeTitle2.line * scale);
  if (pieces) {
    m_weekdayLabel = nullptr;
    m_todayLabel = nullptr;
    m_todayButton = nullptr;
  } else {
    tab->addChild(std::move(dateHeader));
  }

  const auto browseMonth = [this](const InputArea::PointerData& data) {
    if (data.axis == PointerAxis::Vertical && data.scrollSteps() != 0.0F) {
      changeMonthBy(data.scrollSteps() > 0.0F ? 1 : -1);
    }
  };
  auto calendarArea = ui::inputArea({
      .out = &m_calendarArea,
      .propagateEvents = true,
      .participatesInLayout = false,
      .onAxis = browseMonth,
  });

  auto calendarCard = ui::column({
      .out = &m_card,
      .align = FlexAlign::Stretch,
      .gap = (pieces ? Tokens::spaceP8 : Tokens::spaceP4) * scale,
      .padding = Tokens::componentTilePadding * scale,
      .fill = colorSpecFromRole(ColorRole::GlassCard),
      .radius = Style::scaledRadius(Tokens::componentTileRadius, scale),
  });
  if (pieces) {
    styleGlassPiece(*calendarCard, Style::scaledRadius(Tokens::componentSheetRadius, scale), scale, panelCardOpacity());
  } else {
    calendarCard->setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F * scale);
  }
  calendarCard->addChild(std::move(calendarArea));

  auto header = ui::row({
      .out = &m_header,
      .align = FlexAlign::Center,
      .gap = (pieces ? Tokens::spaceP8 : Tokens::spaceP4) * scale,
      .paddingH = Tokens::spaceP4 * scale,
      .height = kCalendarHeaderHeight * scale,
  });
  // Pieces (proto .o-mhead padding 0 0 8 8): the title sits 8 in, the next button at the card padding.
  if (pieces) {
    header->setPadding(0.0F, 0.0F, 0.0F, Tokens::spaceP8 * scale);
  }
  header->addChild(ui::column(
      {.out = &m_monthWrap, .align = FlexAlign::Start, .flexGrow = 1.0F},
      ui::label({
          .out = &m_monthLabel,
          .fontSize = (pieces ? Tokens::typeTitle3.size : Tokens::typeHeadline.size) * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          // The month heading switches between the Gregorian and the Nepali (Bikram Sambat) calendar.
          .configure =
              [this](Label& label) {
                label.setHitTestVisible(true);
                label.setCursorShape(CursorShape::Pointer);
                label.setOnClick([this](const InputArea::PointerData&) { toggleCalendarSystem(); });
              },
      })
  ));
  // Pieces: round 32 well buttons (proto .o-rb).
  const float nav = (pieces ? Tokens::sizeControlM : kCalendarNavButtonSize) * scale;
  const auto navButton = [scale, nav, pieces](Button** out, const char* glyph, const char* name,
                                              std::function<void()> onClick) {
    return ui::button({
        .out = out,
        .glyph = glyph,
        .glyphSize = Tokens::sizeSymbol * scale,
        .variant = pieces ? ButtonVariant::Default : ButtonVariant::Ghost,
        .minWidth = nav,
        .minHeight = nav,
        .padding = 0.0F,
        .radius = nav * 0.5F,
        .onClick = std::move(onClick),
        .configure = [name](Button& button) { button.accessibleState().name = i18n::tr(name); },
    });
  };
  header->addChild(navButton(&m_previousButton, Style::rtl() ? "chevron-right" : "chevron-left",
                             "control-center.calendar.previous-month", [this] { changeMonthBy(-1); }));
  header->addChild(navButton(&m_nextButton, Style::rtl() ? "chevron-left" : "chevron-right",
                             "control-center.calendar.next-month", [this] { changeMonthBy(1); }));
  calendarCard->addChild(std::move(header));

  // Wheel events bubble from day buttons to ancestors, not to the card's background sibling.
  // Keep the sliding grids outside Flex layout: doLayout lays out the current month explicitly.
  auto gridSlot = ui::column({.height = gridHeight(scale)});
  auto gridViewport = ui::inputArea({
      .out = &m_gridViewport,
      .acceptedButtons = 0,
      .propagateEvents = true,
      .clipChildren = true,
      .onAxis = browseMonth,
  });
  gridViewport->addChild(makeGrid(scale));
  gridSlot->setCover(std::move(gridViewport));
  calendarCard->addChild(std::move(gridSlot));
  tab->addChild(std::move(calendarCard));

  // Events of the selected day: caption header (its date) over a grouped card; in pieces the caption is inside the card
  // (proto .o-events .o-sec 12/600 label 2).
  auto eventsHeader = ui::row(
      {.out = &m_eventsHeader, .paddingH = (pieces ? 0.0F : Tokens::spaceP16) * scale, .visible = m_showEventsCard},
      ui::label({
          .out = &m_eventsTitle,
          .fontSize = (pieces ? Tokens::typeFootnote.size : Tokens::typeCaption.size) * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(pieces ? ColorRole::Label2 : ColorRole::Label3),
          .maxLines = 1,
      })
  );
  if (!pieces) {
    tab->addChild(std::move(eventsHeader));
  }
  auto eventsCard = ui::column(
      {.out = &m_eventsCard,
       .padding = Tokens::spaceP12 * scale,
       .fill = colorSpecFromRole(ColorRole::GlassCard),
       .radius = Style::scaledRadius(Tokens::componentTileRadius, scale),
       .visible = m_showEventsCard},
      ui::scrollView({
          .out = &m_eventsScroll,
          .contentScale = scale,
          .viewportPaddingH = Tokens::spaceP4 * scale,
          .fillWidth = true,
          .height = kEventsHeight * scale,
      })
  );
  m_eventsHeight = kEventsHeight * scale;
  if (pieces) {
    eventsCard->setPadding(Tokens::spaceP8 * scale, Tokens::spaceP12 * scale, Tokens::spaceP12 * scale, Tokens::spaceP12 * scale);
    eventsCard->setGap(Tokens::spaceP4 * scale);
    eventsCard->setAlign(FlexAlign::Stretch);
    // proto .o-sec padding 4 0 8: with the card gap 4, the title sits 12 in and 8 above the first row.
    eventsHeader->setPadding(Tokens::spaceP4 * scale, 0.0F, Tokens::spaceP4 * scale, 0.0F);
    eventsCard->insertChildAt(0, std::move(eventsHeader));
    styleGlassPiece(*eventsCard, Style::scaledRadius(Tokens::radiusR24, scale), scale, panelCardOpacity());
  } else {
    eventsCard->setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F * scale);
  }
  tab->addChild(std::move(eventsCard));
  if (pieces) {
    if (m_timerCard != nullptr) {
      auto timerCard = m_timerCard->create(scale);
      styleGlassPiece(*timerCard, Style::scaledRadius(Tokens::radiusR24, scale), scale, panelCardOpacity());
      tab->addChild(std::move(timerCard));
    }
    return tab;
  }

  // Weather tile (span 2): opens the weather page; hidden while weather is off.
  auto weatherTile = ui::row(
      {.out = &m_weatherTile,
       .align = FlexAlign::Center,
       .gap = Tokens::componentTileGap * scale,
       .paddingH = Tokens::componentTilePadding * scale,
       .fill = colorSpecFromRole(ColorRole::GlassCard),
       .radius = Style::scaledRadius(Tokens::componentTileRadius, scale),
       .height = Tokens::componentTileHeight * scale,
       .visible = false},
      ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .fill = colorSpecFromRole(ColorRole::Fill2),
           .radius = Tokens::componentRoundIconSize * scale * 0.5F,
           .width = Tokens::componentRoundIconSize * scale,
           .height = Tokens::componentRoundIconSize * scale},
          ui::glyph({
              .out = &m_weatherGlyph,
              .glyph = "weather-sun",
              .glyphSize = Tokens::componentRoundIconGlyph * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
          })
      ),
      ui::column(
          {.align = FlexAlign::Start, .flexGrow = 1.0F},
          ui::label({
              .out = &m_weatherTitle,
              .fontSize = Tokens::typeHeadline.size * scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
          }),
          ui::label({
              .out = &m_weatherDetail,
              .fontSize = Tokens::typeFootnote.size * scale,
              .fontWeight = FontWeight::Medium,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
          })
      ),
      ui::glyph({
          .glyph = Style::rtl() ? "chevron-left" : "chevron-right",
          .glyphSize = Tokens::sizeSymbolInline * scale,
          .color = colorSpecFromRole(ColorRole::Label3),
      })
  );
  weatherTile->setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F * scale);
  m_weatherTitle->setLineHeight(Tokens::typeHeadline.line * scale);
  m_weatherDetail->setLineHeight(Tokens::typeFootnote.line * scale);
  auto weatherArea = ui::inputArea({});
  weatherArea->setParticipatesInLayout(false);
  // Tile feedback (rulebook 9.3): hover fill_2, press fill_3.
  InputArea* area = weatherArea.get();
  Flex* tile = weatherTile.get();
  const auto fillTile = [area, tile](float hover) {
    if (area->pressed()) {
      tile->setFill(colorSpecFromRole(ColorRole::Fill3));
    } else if (hover <= 0.0F) {
      tile->setFill(colorSpecFromRole(ColorRole::GlassCard));
    } else {
      tile->setFill(lerpColor(
          resolveColorSpec(colorSpecFromRole(ColorRole::GlassCard), tile),
          resolveColorSpec(colorSpecFromRole(ColorRole::Fill2), tile), hover
      ));
    }
    PanelManager::instance().requestRedraw();
  };
  const auto hoverFade = std::make_shared<HoverFade>(*tile, fillTile);
  weatherArea->setOnEnter([hoverFade](const InputArea::PointerData&) { hoverFade->set(true); });
  weatherArea->setOnLeave([hoverFade] { hoverFade->set(false); });
  weatherArea->setOnPress([hoverFade, fillTile](const InputArea::PointerData&) { fillTile(hoverFade->value()); });
  weatherArea->setOnClick([](const InputArea::PointerData&) {
    PanelManager::instance().openPanel("control-center", PanelOpenRequest{.context = "weather"});
  });
  m_weatherArea = weatherArea.get();
  weatherTile->addChild(std::move(weatherArea));
  tab->addChild(std::move(weatherTile));
  updateWeather();

  return tab;
}

void CalendarPage::updateWeather() {
  if (m_weatherTile == nullptr) {
    return;
  }
  const bool show = m_weather != nullptr && m_weather->enabled() && m_weather->hasData();
  m_weatherTile->setVisible(show);
  if (!show) {
    return;
  }
  const WeatherSnapshot& snap = m_weather->snapshot();
  // Rebuild the text only when a new forecast arrived: doLayout calls this every frame the sheet lays out.
  if (snap.fetchedAt == m_weatherFetchedAt && !m_weatherTitle->text().empty()) {
    return;
  }
  m_weatherFetchedAt = snap.fetchedAt;
  const auto temp = [this](double c) { return static_cast<int>(std::lround(m_weather->displayTemperature(c))); };
  m_weatherGlyph->setGlyph(std::string(WeatherService::glyphForCode(snap.current.weatherCode, snap.current.isDay)));
  m_weatherTitle->setText(
      std::format("{}° {}", temp(snap.current.temperatureC), WeatherService::shortDescriptionForCode(snap.current.weatherCode))
  );
  std::string detail;
  if (!snap.forecastDays.empty()) {
    detail = i18n::tr(
        "control-center.calendar.weather-high-low", "high", std::to_string(temp(snap.forecastDays.front().temperatureMaxC)),
        "low", std::to_string(temp(snap.forecastDays.front().temperatureMinC))
    );
  }
  if (!snap.locationName.empty()) {
    detail += detail.empty() ? snap.locationName : " · " + snap.locationName;
  }
  m_weatherDetail->setText(detail);
}

std::unique_ptr<Flex> CalendarPage::createHeaderActions() {
  const float scale = contentScale();
  if (m_config != nullptr) {
    m_showEventsCard = controlCenterSettings(m_config->config()).calendarTab.showEventsCard;
  }
  return ui::row(
      {
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * scale,
      },
      ui::button({
          .out = &m_toggleEventsCardButton,
          .glyph = m_showEventsCard ? "calendar-event" : "calendar-off",
          .selected = m_showEventsCard,
          .tooltip = i18n::tr("control-center.calendar.toggle-events-card"),
          .onClick = [this] { toggleEventsCard(); },
          .configure = [scale](Button& button) { panel_button_style::configureHeaderIconButton(button, scale); },
      })
  );
}

void CalendarPage::doLayout(Renderer& renderer, float contentWidth, float bodyHeight) {
  if (m_rootLayout == nullptr || m_card == nullptr || m_calendarArea == nullptr) {
    return;
  }

  updateWeather();
  fitEvents(renderer, contentWidth, bodyHeight);
  m_rootLayout->setSize(contentWidth, bodyHeight);
  m_rootLayout->layout(renderer);
  m_calendarArea->setPosition(0.0F, 0.0F);
  m_calendarArea->setSize(m_card->width(), m_card->height());
  if (m_weatherArea != nullptr && m_weatherTile != nullptr) {
    m_weatherArea->setPosition(0.0F, 0.0F);
    m_weatherArea->setSize(m_weatherTile->width(), m_weatherTile->height());
  }
  if (m_todayButton != nullptr) {
    // No dead control: Today shows only when the view left today.
    const calendar_view::State now = calendar_view::stateForOffset(0);
    const bool onToday = m_monthOffset == 0 && m_selectedYear == now.current.year && m_selectedMonth == now.current.month
        && m_selectedDay == now.current.day;
    m_todayButton->setVisible(!onToday);
  }

  const float innerWidth = std::max(0.0F, m_card->width() - (m_card->paddingLeft() + m_card->paddingRight()));
  const float innerHeight = m_card->height();
  const calendar_view::State state = calendar_view::stateForOffset(m_monthOffset);

  // Default the selection to today until the user picks a day.
  if (m_selectedDay < 0) {
    m_selectedYear = state.current.year;
    m_selectedMonth = state.current.month;
    m_selectedDay = state.current.day;
  }

  const bool sizeChanged = std::abs(innerWidth - m_lastInnerWidth) >= kCalendarLayoutEpsilon
      || std::abs(innerHeight - m_lastInnerHeight) >= kCalendarLayoutEpsilon;
  const bool displayChanged = state.displayYear != m_lastDisplayYear || state.displayMonth != m_lastDisplayMonth;
  const bool todayChanged = state.current.year != m_lastCurrentYear
      || state.current.month != m_lastCurrentMonth
      || state.current.day != m_lastToday;

  if (!sizeChanged && !displayChanged && !todayChanged && !m_eventsDirty && !m_turnPending) {
    if (m_monthStrip.running()) {
      m_rootLayout->layout(renderer);
      calendar_view::layoutEventLinkOverlays(m_eventListState);
    }
    return;
  }
  m_eventsDirty = false;
  const bool turned = std::exchange(m_turnPending, false) && m_gridMonth != m_monthOffset;
  if (turned) {
    turnMonth();
  }
  m_gridMonth = m_monthOffset;

  m_lastInnerWidth = innerWidth;
  m_lastInnerHeight = innerHeight;
  m_lastDisplayYear = state.displayYear;
  m_lastDisplayMonth = state.displayMonth;
  m_lastCurrentYear = state.current.year;
  m_lastCurrentMonth = state.current.month;
  m_lastToday = state.current.day;

  rebuild();
  // The events card hugs its rows up to three, then scrolls.
  if (m_eventsScroll != nullptr && m_eventsScroll->content() != nullptr) {
    LayoutConstraints constraints;
    constraints.setExactWidth(std::max(0.0F, m_eventsScroll->width() - 2.0F * Tokens::spaceP4 * contentScale()));
    // Plus the inset under the last row, so a trailing button never touches the card edge.
    const float rows = m_eventsScroll->content()->measure(renderer, constraints).height + Tokens::spaceP4 * contentScale();
    const float height = std::clamp(rows, Tokens::sizeRowCompact * contentScale(), kEventsHeight * contentScale());
    if (std::abs(height - m_eventsHeight) >= kCalendarLayoutEpsilon) {
      m_eventsHeight = height;
      m_eventsScroll->setSize(m_eventsScroll->width(), height);
      PanelManager::instance().refresh();
    }
    // The new page can be taller, and a restored scroll offset needs the height the list ends up with.
    fitEvents(renderer, contentWidth, bodyHeight);
    m_rootLayout->setSize(contentWidth, bodyHeight);
  }
  if (m_grid != nullptr) {
    if (!m_monthStrip.running()) {
      m_grid->setPosition(0.0F, 0.0F);
      m_grid->setOpacity(1.0F);
    }
    m_grid->layout(renderer);
  }
  if (turned) {
    slideMonths();
  }
  // Restore only after the first event list exists and its viewport has been sized.
  if (m_eventsScroll != nullptr && m_restoreEventScrollOffset.has_value()) {
    m_eventsScroll->requestScrollToOffset(*std::exchange(m_restoreEventScrollOffset, std::nullopt));
  }
  m_rootLayout->layout(renderer);
  calendar_view::layoutEventLinkOverlays(m_eventListState);
}

void CalendarPage::doUpdate(Renderer& renderer) {
  (void)renderer;
  updateDateHeader();
}

void CalendarPage::updateDateHeader() {
  if (m_todayLabel == nullptr || m_weekdayLabel == nullptr) {
    return;
  }
  m_weekdayLabel->setText(formatLocalTime("%A"));
  m_todayLabel->setText(formatLocalTime("%-d %B"));
}

float CalendarPage::gridHeight(float scale) const {
  return (kCalendarWeekdayRowHeight + gridGap() + 6.0F * kCalendarDayCellHeight + 5.0F * gridGap()) * scale;
}

// Pieces (proto .o-days): rows 2 apart, today a 32 circle.
float CalendarPage::gridGap() const { return m_layout == Layout::Pieces ? Tokens::spaceP2 : kCalendarGridGap; }

float CalendarPage::dayButtonSize() const { return m_layout == Layout::Pieces ? Tokens::sizeControlM : kCalendarDayButtonSize; }

float CalendarPage::measureHeight(Renderer& renderer, float width) {
  if (m_rootLayout == nullptr) {
    return 0.0F;
  }
  updateWeather();
  m_rootLayout->setSize(width, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(width);
  const float height = m_rootLayout->measure(renderer, constraints).height;
  // A list that gave way still asks for its full height, so it grows back where there is room.
  const bool listed = m_eventsScroll != nullptr && m_eventsCard != nullptr && m_eventsCard->visible();
  return listed ? height + m_eventsHeight - m_eventsScroll->height() : height;
}

void CalendarPage::fitEvents(Renderer& renderer, float contentWidth, float bodyHeight) {
  if (m_layout != Layout::Pieces || m_eventsScroll == nullptr) {
    return;
  }
  const float missing = std::max(0.0F, measureHeight(renderer, contentWidth) - bodyHeight);
  const float height = std::max(std::min(m_eventsHeight, Tokens::sizeRowCompact * contentScale()), m_eventsHeight - missing);
  if (std::abs(height - m_eventsScroll->height()) >= kCalendarLayoutEpsilon) {
    m_eventsScroll->setSize(m_eventsScroll->width(), height);
  }
}

void CalendarPage::setActive(bool active) {
  if (m_timerCard != nullptr) {
    m_timerCard->setActive(active);
  }
  if (!active) {
    m_activeScene.reset();
    m_eventFadeTimer.stop();
    return;
  }
  m_activeScene = std::make_shared<int>(0);
  focusToday();
  if (!m_eventFadeTimer.active()) {
    m_eventFadeTimer.startRepeating(std::chrono::minutes{1}, [this] {
      m_eventsDirty = true;
      PanelManager::instance().refresh();
    });
  }
}

bool CalendarPage::handleKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  (void)modifiers;
  if (!pressed || preedit || m_rootLayout == nullptr) {
    return false;
  }
  // The full panel's sidebar navigates with arrows too: take keys only while focus is in this sheet (or nowhere).
  if (const InputArea* focused = PanelManager::instance().inputDispatcher().focusedArea(); focused != nullptr) {
    const Node* node = focused;
    while (node != nullptr && node != m_rootLayout) {
      node = node->parent();
    }
    if (node == nullptr) {
      return false;
    }
  }
  switch (sym) {
  case XKB_KEY_Left:
    moveSelection(Style::rtl() ? 1 : -1);
    return true;
  case XKB_KEY_Right:
    moveSelection(Style::rtl() ? -1 : 1);
    return true;
  case XKB_KEY_Up:
    moveSelection(-7);
    return true;
  case XKB_KEY_Down:
    moveSelection(7);
    return true;
  case XKB_KEY_Page_Up:
    changeMonthBy(-1);
    return true;
  case XKB_KEY_Page_Down:
    changeMonthBy(1);
    return true;
  case XKB_KEY_n:
  case XKB_KEY_N:
    toggleCalendarSystem();
    return true;
  case XKB_KEY_t:
  case XKB_KEY_T:
  case XKB_KEY_Home:
    focusToday();
    PanelManager::instance().refresh();
    return true;
  default:
    return false;
  }
}

void CalendarPage::moveSelection(int days) {
  using namespace std::chrono;
  if (m_selectedDay < 0) {
    return;
  }
  const year_month_day from{year{m_selectedYear} / month{static_cast<unsigned>(m_selectedMonth + 1)}
                            / day{static_cast<unsigned>(m_selectedDay)}};
  const year_month_day to{sys_days{from} + std::chrono::days{days}};
  m_selectedYear = static_cast<int>(to.year());
  m_selectedMonth = static_cast<int>(static_cast<unsigned>(to.month())) - 1;
  m_selectedDay = static_cast<int>(static_cast<unsigned>(to.day()));
  m_eventsDirty = true;
  // The shown month follows the selection: offset from today's month, not from the previous selection.
  const int target = calendar_view::monthOffsetOf(
                         {.year = m_selectedYear, .month = m_selectedMonth, .day = m_selectedDay}, m_system
  )
                         .value_or(m_monthOffset);
  if (target != m_monthOffset) {
    changeMonthBy(target - m_monthOffset);
  } else {
    PanelManager::instance().refresh();
  }
}

void CalendarPage::focusToday() {
  cancelMonthSlide();
  const calendar_view::State state = calendar_view::stateForOffset(0);
  m_monthOffset = 0;
  m_selectedYear = state.current.year;
  m_selectedMonth = state.current.month;
  m_selectedDay = state.current.day;
  m_lastDisplayYear = std::numeric_limits<int>::min();
  m_lastDisplayMonth = -1;
  m_eventsDirty = true;
}

CalendarPage::Navigation CalendarPage::navigation() const {
  return {{m_selectedYear, m_selectedMonth, m_selectedDay}, m_monthOffset,
          m_eventsScroll != nullptr ? m_eventsScroll->scrollOffset() : 0.0F};
}

void CalendarPage::restoreNavigation(const Navigation& navigation) {
  m_selectedYear = navigation.selected.year;
  m_selectedMonth = navigation.selected.month;
  m_selectedDay = navigation.selected.day;
  m_monthOffset = navigation.monthOffset;
  m_eventsDirty = true;
  m_restoreEventScrollOffset = navigation.eventScrollOffset;
}

void CalendarPage::selectDate(calendar_view::Date date) {
  focusToday();
  m_selectedYear = date.year;
  m_selectedMonth = date.month;
  m_selectedDay = date.day;
  m_monthOffset = calendar_view::monthOffsetOf(date, m_system).value_or(0);
}

void CalendarPage::onClose() {
  m_activeScene.reset();
  m_restoreEventScrollOffset.reset();
  m_eventFadeTimer.stop();
  cancelMonthSlide();
  m_rootLayout = nullptr;
  m_calendarArea = nullptr;
  m_card = nullptr;
  m_header = nullptr;
  m_previousSlot = nullptr;
  m_nextSlot = nullptr;
  m_monthWrap = nullptr;
  m_todayLabel = nullptr;
  m_monthLabel = nullptr;
  m_previousButton = nullptr;
  m_nextButton = nullptr;
  m_toggleEventsCardButton = nullptr;
  m_gridViewport = nullptr;
  m_grid = nullptr;
  m_eventsCard = nullptr;
  m_eventsTitle = nullptr;
  m_eventsScroll = nullptr;
  m_eventsHeader = nullptr;
  m_weekdayLabel = nullptr;
  m_weatherTile = nullptr;
  m_weatherGlyph = nullptr;
  m_weatherTitle = nullptr;
  m_weatherDetail = nullptr;
  m_weatherArea = nullptr;
  m_eventListState.linkOverlays.clear();
  m_selectedYear = std::numeric_limits<int>::min();
  m_selectedMonth = -1;
  m_selectedDay = -1;
  focusToday();
  m_eventsDirty = false;
  m_lastInnerWidth = -1.0F;
  m_lastInnerHeight = -1.0F;
  m_lastCurrentYear = std::numeric_limits<int>::min();
  m_lastCurrentMonth = -1;
  m_lastToday = -1;
}

void CalendarPage::changeMonthBy(int delta) {
  if (delta == 0 || !calendar_view::monthAvailable(m_monthOffset + delta, m_system)) {
    return;
  }

  m_monthOffset += delta;
  m_lastDisplayYear = std::numeric_limits<int>::min();
  m_lastDisplayMonth = -1;
  m_turnPending = m_gridViewport != nullptr && m_gridViewport->animationManager() != nullptr && m_grid != nullptr;
  PanelManager::instance().refresh();
}

void CalendarPage::turnMonth() {
  m_months.insert_or_assign(m_gridMonth, m_grid);
  m_monthStrip.go(m_gridMonth, m_monthOffset, m_monthOffset > m_gridMonth ? 1 : -1);
  if (const auto it = m_months.find(m_monthOffset); it != m_months.end()) {
    m_grid = it->second;
    return;
  }
  m_gridViewport->addChild(makeGrid(contentScale()));
  m_months.emplace(m_monthOffset, m_grid);
}

std::unique_ptr<Flex> CalendarPage::makeGrid(float scale) {
  return ui::column({
      .out = &m_grid,
      .align = FlexAlign::Stretch,
      .gap = gridGap() * scale,
      .configure = [](Flex& layer) { layer.setParticipatesInLayout(false); },
  });
}

void CalendarPage::cancelMonthSlide() {
  m_turnPending = false;
  if (m_gridViewport == nullptr) {
    return;
  }
  m_monthStrip.stop(m_gridViewport->animationManager());
  while (!m_months.empty()) {
    dropGrid(m_months.begin()->first);
  }
  if (m_grid != nullptr) {
    m_grid->setPosition(0.0F, 0.0F);
  }
}

void CalendarPage::dropGrid(int month) {
  const auto node = m_months.extract(month);
  if (!node.empty() && node.mapped() != m_grid) {
    (void)m_gridViewport->removeChild(node.mapped());
  }
}

// P12: the months move 1:1, a viewport width plus 32 apart.
void CalendarPage::placeMonths() {
  const float travel = m_gridViewport->width() + Tokens::spaceP32 * contentScale();
  m_monthStrip.prune([this](int month) { dropGrid(month); });
  for (const auto& entry : m_monthStrip.entries()) {
    m_months.at(entry.page)->setPosition(m_monthStrip.offset(entry) * travel, 0.0F);
  }
}

void CalendarPage::slideMonths() {
  placeMonths();
  PanelManager::instance().requestFrameTick();
  m_monthStrip.run(
      *m_gridViewport->animationManager(), m_gridViewport->width(),
      [this] {
        placeMonths();
        PanelManager::instance().requestRedraw();
      },
      [this] {
        // A month asked for since the last layout still turns.
        const bool pending = m_turnPending;
        cancelMonthSlide();
        m_turnPending = pending;
        PanelManager::instance().requestRedraw();
      },
      m_gridViewport
  );
}

void CalendarPage::rebuild() {
  uiAssertNotRendering("CalendarPage::rebuild");
  if (m_grid == nullptr || m_monthLabel == nullptr || m_card == nullptr) {
    return;
  }

  const float scale = contentScale();
  const float innerWidth = std::max(0.0F, m_card->width() - (m_card->paddingLeft() + m_card->paddingRight()));
  const float weekdayHeight = kCalendarWeekdayRowHeight * scale;
  const float dayCellHeight = kCalendarDayCellHeight * scale;
  // The week-number column takes its share of the row before the day columns split the rest. It is
  // inset from the divider by one grid gap, which reads as balanced against the card padding on its
  // other side without spending a full card padding's worth of width on a two-digit number.
  const float weekLaneInset = m_showWeekNumbers ? gridGap() * scale : 0.0F;
  const float weekDividerWidth = m_showWeekNumbers ? std::round(1.0F * scale) : 0.0F;
  const float weekLaneOverhead = m_showWeekNumbers ? weekLaneInset + weekDividerWidth + gridGap() * scale : 0.0F;
  // Solve for a day column that leaves the week column its fraction, then floor the week column at the
  // width of its text and give the day grid whatever is actually left.
  const float provisionalDayColumn = std::max(
      0.0F,
      (innerWidth - gridGap() * scale * 6.0F - weekLaneOverhead)
          / (m_showWeekNumbers ? 7.0F + kCalendarWeekColumnRatio : 7.0F)
  );
  const float weekColumnWidth = m_showWeekNumbers
      ? std::max(
            std::round(provisionalDayColumn * kCalendarWeekColumnRatio),
            std::round(Style::fontSizeCaption * scale * kCalendarWeekColumnMinFontScale)
        )
      : 0.0F;
  const float dayGridWidth = std::max(0.0F, innerWidth - weekColumnWidth - weekLaneOverhead);
  const float dayColumnWidth = std::max(0.0F, (dayGridWidth - gridGap() * scale * 6.0F) / 7.0F);
  const float dotDiameter = Tokens::spaceP4 * scale;
  const float dotGap = Tokens::spaceP2 * scale;
  const float dayButton = std::min(dayButtonSize() * scale, dayColumnWidth);

  if (m_todayLabel != nullptr) {
    updateDateHeader();
  }

  calendar_view::rebuildMonth({
      .grid = *m_grid,
      .monthLabel = *m_monthLabel,
      .snapshot = m_calendar != nullptr ? &m_calendar->snapshot() : nullptr,
      .selected = {.year = m_selectedYear, .month = m_selectedMonth, .day = m_selectedDay},
      .monthOffset = m_monthOffset,
      .system = m_system,
      .showWeekNumbers = m_showWeekNumbers,
      .scale = scale,
      .layout =
          {
              .width = innerWidth,
              .weekdayHeight = weekdayHeight,
              .dayCellHeight = dayCellHeight,
              .dayButtonSize = dayButton,
              .gap = gridGap() * scale,
              .dotDiameter = dotDiameter,
              .dotGap = dotGap,
              .weekColumnWidth = weekColumnWidth,
              .weekLaneInset = weekLaneInset,
              .weekDividerWidth = weekDividerWidth,
              .weekDaysGap = m_showWeekNumbers ? gridGap() * scale : 0.0F,
          },
      .monthLabelTooltip = i18n::tr(
          m_system == calendar_view::CalendarSystem::Nepali ? "control-center.calendar.show-gregorian"
                                                            : "control-center.calendar.show-nepali"
      ),
      .onDateSelected =
          [this](calendar_view::Date date, int monthShift) {
            m_selectedYear = date.year;
            m_selectedMonth = date.month;
            m_selectedDay = date.day;
            m_eventsDirty = true;
            if (monthShift != 0) {
              changeMonthBy(monthShift);
            } else {
              PanelManager::instance().refresh();
            }
          },
      .onDateRightClicked =
          [this](calendar_view::Date) {
            // A late reply for an old scene may launch the app, but must not dismiss the replacement.
            auto launch = [scene = std::weak_ptr(m_activeScene)](const std::string& token) {
              if (desktop_entry_launch::launchDefaultForMimeType("text/calendar", token) && !scene.expired()) {
                if (auto* manager = PanelManager::current(); manager != nullptr) {
                  manager->closePanel();
                }
              }
            };
            auto* platform = m_platform;
            if (platform == nullptr) {
              launch({});
              return;
            }
            platform->requestActivationTokenAsync(platform->lastPointerSurface(), {}, std::move(launch));
          },
  });

  if (m_gridViewport != nullptr) {
    m_gridViewport->setSize(innerWidth, gridHeight(scale));
  }
  rebuildEventList(scale);
}

void CalendarPage::rebuildEventList(float scale) {
  if (m_eventsScroll == nullptr || m_config == nullptr) {
    return;
  }
  calendar_view::rebuildEventList({
      .scroll = *m_eventsScroll,
      .title = m_eventsTitle,
      .snapshot = m_calendar != nullptr ? &m_calendar->snapshot() : nullptr,
      .selected = {.year = m_selectedYear, .month = m_selectedMonth, .day = m_selectedDay},
      .scale = scale,
      .dateFormat = "%A %e %B",
      .timeFormat = localeSettings(m_config->config()).timeFormat,
      .state = &m_eventListState,
      .platform = m_platform,
      .requestRedraw = [] { PanelManager::instance().requestRedraw(); },
  });
  // The sheet header already shows today's date: the caption says "Today" instead of repeating it.
  if (m_eventsTitle != nullptr) {
    const calendar_view::State now = calendar_view::stateForOffset(0);
    if (m_selectedYear == now.current.year && m_selectedMonth == now.current.month && m_selectedDay == now.current.day) {
      m_eventsTitle->setText(i18n::tr("control-center.calendar.today"));
    } else if (m_system == calendar_view::CalendarSystem::Nepali) {
      // The grid shows Bikram Sambat days, so the caption names the selected day the same way.
      if (const std::string nepali = calendar_view::nepaliDateText(
              {.year = m_selectedYear, .month = m_selectedMonth, .day = m_selectedDay}
          );
          !nepali.empty()) {
        m_eventsTitle->setText(nepali);
      }
    }
  }
  addEventsEmptyState(scale);
}

void CalendarPage::addEventsEmptyState(float scale) {
  Flex* content = m_eventsScroll != nullptr ? m_eventsScroll->content() : nullptr;
  if (content == nullptr || m_config == nullptr) {
    return;
  }
  const auto headline = [scale](std::string text, ColorRole role, const Tokens::Type& type, FontWeight weight,
                                int lines = 1) {
    auto label = ui::label({.text = std::move(text), .fontSize = type.size * scale, .fontWeight = weight,
                            .color = colorSpecFromRole(role), .maxLines = lines, .ellipsize = TextEllipsize::End});
    label->setLineHeight(type.line * scale);
    return label;
  };
  // No account: the card offers the set-up instead of an empty list.
  if (calendarSettings(m_config->config()).accounts.empty()) {
    while (!content->children().empty()) {
      content->removeChild(content->children().back().get());
    }
    content->setGap(Tokens::spaceP4 * scale);
    content->addChild(headline(i18n::tr("control-center.calendar.no-calendars"), ColorRole::Label1, Tokens::typeHeadline,
                               FontWeight::SemiBold));
    // Two lines, so the hint still reads at a large Text Size.
    content->addChild(headline(i18n::tr("control-center.calendar.no-calendars-body"), ColorRole::Label2,
                               Tokens::typeFootnote, FontWeight::Medium, 2));
    content->addChild(ui::row(
        {.paddingV = Tokens::spaceP4 * scale},
        ui::button({
            .text = i18n::tr("control-center.calendar.add-account"),
            .fontSize = Tokens::typeFootnote.size * scale,
            .variant = ButtonVariant::Default,
            .minHeight = Tokens::sizeControlS * scale,
            .paddingH = Tokens::spaceP8 * scale,
            .radius = Style::scaledRadius(Tokens::radiusR8, scale),
            .onClick = [] { PanelManager::instance().openSettingsWindow("date-time", true); },
        })
    ));
    return;
  }
  // A day without events also names the next upcoming one, so the card always answers "what is next".
  if (m_calendar == nullptr || !m_calendar->hasData()) {
    return;
  }
  using namespace std::chrono;
  // Same day keys as the list (calendar_view::eventDayRange): local days, DST-safe, all-day aware.
  const int selectedKey = calendar_view::dateKey({.year = m_selectedYear, .month = m_selectedMonth, .day = m_selectedDay});
  const CalendarEvent* next = nullptr;
  bool dayHasEvents = false;
  for (const CalendarEvent& event : m_calendar->snapshot().events) {
    const auto [first, last] = calendar_view::eventDayRange(event);
    if (first <= selectedKey && selectedKey <= last) {
      dayHasEvents = true;
      break;
    }
    if (first > selectedKey && (next == nullptr || event.start < next->start)) {
      next = &event;
    }
  }
  if (dayHasEvents || next == nullptr) {
    return;
  }
  const auto start = duration_cast<seconds>(next->start.time_since_epoch()).count();
  std::string when = formatLocalUnixTime(start, "%A %e %B");
  if (!next->allDay && m_config != nullptr) {
    when += " " + formatLocalUnixTime(start, localeSettings(m_config->config()).timeFormat);
  }
  content->addChild(headline(i18n::tr("control-center.calendar.next-event", "title", next->title, "when", when),
                             ColorRole::Label2, Tokens::typeFootnote, FontWeight::Medium));
}

void CalendarPage::toggleEventsCard() {
  m_showEventsCard = !m_showEventsCard;
  if (m_config != nullptr) {
    m_config->setOverride({"control_center", "calendar", "show_events_card"}, m_showEventsCard);
  }
  if (m_toggleEventsCardButton != nullptr) {
    m_toggleEventsCardButton->setGlyph(m_showEventsCard ? "calendar-event" : "calendar-off");
    m_toggleEventsCardButton->setSelected(m_showEventsCard);
  }
  if (m_eventsCard != nullptr) {
    m_eventsCard->setVisible(m_showEventsCard);
  }
  if (m_eventsHeader != nullptr) {
    m_eventsHeader->setVisible(m_showEventsCard);
  }
}

void CalendarPage::toggleCalendarSystem() {
  m_system = m_system == calendar_view::CalendarSystem::Nepali ? calendar_view::CalendarSystem::Gregorian
                                                               : calendar_view::CalendarSystem::Nepali;
  if (m_config != nullptr) {
    m_config->setOverride(
        {"control_center", "calendar", "nepali_calendar"}, m_system == calendar_view::CalendarSystem::Nepali
    );
  }
  // Keep the selected day and show the month that holds it in the new calendar.
  cancelMonthSlide();
  const std::optional<int> offset = m_selectedDay < 0
      ? std::nullopt
      : calendar_view::monthOffsetOf({.year = m_selectedYear, .month = m_selectedMonth, .day = m_selectedDay}, m_system);
  if (offset.has_value()) {
    m_monthOffset = *offset;
    m_lastDisplayYear = std::numeric_limits<int>::min();
    m_lastDisplayMonth = -1;
    m_eventsDirty = true;
  } else {
    focusToday();
  }
  PanelManager::instance().refresh();
}
