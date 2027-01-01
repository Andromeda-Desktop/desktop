#include "shell/desktop/cards/day_card.h"

#include "calendar/calendar_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "dbus/andromeda/lock_calendar_client.h"
#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "shell/desktop/cards/card_samples.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/contrast.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    // The lightness a calendar's colour needs to stand out on glass.
    constexpr double kColorLightness = 0.78;
    // The figures on today's white circle.
    constexpr Color kOnToday{22.0F / 255.0F, 26.0F / 255.0F, 36.0F / 255.0F, 1.0F};

    Color calendarColor(const std::string& spec) {
      Color color;
      if (!tryParseHexColor(spec, color)) {
        color = colorForRole(colorRoleFromToken(spec).value_or(ColorRole::Accent));
      }
      Oklch oklch = toOklch(color);
      if (oklch.lightness >= kColorLightness) {
        return color;
      }
      oklch.lightness = kColorLightness;
      return fromOklch(oklch);
    }

    void openCalendar(const std::string& date) {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openPanel("calendar", PanelOpenRequest{.context = date});
      }
    }

    void openSettings(const char* context) {
      if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
        panels->openSettingsWindow(context, true);
      }
    }

    Box* addBox(Node& parent) {
      auto* box = static_cast<Box*>(parent.addChild(ui::box({})));
      box->setHitTestVisible(false);
      return box;
    }

  } // namespace

  DayCard::DayCard(
      WidgetSize size, CalendarService* calendar, LockCalendarClient* lockCalendar, const ConfigService* config
  )
      : WidgetCard(size), m_calendar(calendar), m_lockCalendar(lockCalendar), m_config(config) {}

  DayCard::~DayCard() {
    if (m_lockCallback.has_value()) {
      m_lockCalendar->removeChangeCallback(*m_lockCallback);
    }
    if (m_calendar != nullptr && m_callback.has_value()) {
      m_calendar->removeChangeCallback(*m_callback);
    }
  }

  void DayCard::build(Node& content) {
    if (!sampled() && m_calendar != nullptr) {
      m_callback = m_calendar->addChangeCallback([this] { requestUpdate(); });
    } else if (!sampled() && m_lockCalendar != nullptr) {
      m_lockCallback = m_lockCalendar->addChangeCallback([this] { requestUpdate(); });
    }
    setGlassInks({{.ink = white(kInkDimmed)}, {.ink = kAmber}});
    setCardAction(i18n::tr("desktop-widgets.cards.day.open"), [] { openCalendar({}); });
    m_events = content.addChild(ui::node({}));
    Node& events = *m_events;
    m_stale = addText(events);
    switch (size()) {
    case WidgetSize::Large:
      m_month = addText(events);
      for (Label*& weekday : m_weekdays) {
        weekday = addText(events);
      }
      for (std::size_t i = 0; i < m_cells.size(); ++i) {
        CellNodes& cell = m_cells[i];
        cell.today = addBox(events);
        cell.button = makeButton(events, [this, i] {
          if (i < m_card.cells.size()) {
            openCalendar(m_card.cells[i].date);
          }
        });
        cell.number = addText(events);
        for (Box*& dot : cell.dots) {
          dot = addBox(events);
        }
      }
      m_rule = addBox(events);
      for (RowNodes& row : m_rows) {
        row = {addBox(events), addText(events), addText(events)};
      }
      break;
    case WidgetSize::Medium:
      m_caption = addText(events);
      m_title = addText(events);
      m_line = addText(events);
      m_side = addText(events);
      m_now = addBox(events);
      for (Label*& hour : m_hours) {
        hour = addText(events);
      }
      break;
    case WidgetSize::Small:
    case WidgetSize::Mini:
      m_weekday = addText(events);
      m_dayNumber = addText(events);
      m_colorBar = addBox(events);
      m_title = addText(events);
      m_line = addText(events);
      break;
    }
  }

  DayInput DayCard::facts() const {
    DayInput input;
    input.now = std::chrono::system_clock::now();
    input.firstDayOfWeek = localeFirstDayOfWeek();
    if (sampled()) {
      input.now = sample::now();
      input.enabled = true;
      input.accounts = {DayAccount{.failed = false, .lastSynced = input.now, .reason = {}}};
      input.loaded = true;
      input.events = sample::events();
      return input;
    }
    if (m_config == nullptr || (m_calendar == nullptr && m_lockCalendar == nullptr)) {
      return input;
    }
    const std::string& format = localeSettings(m_config->config()).timeFormat;
    input.hour24 = format.empty() || formatIs24Hour(format);
    if (m_calendar == nullptr) {
      const CalendarConfig& settings = calendarSettings(m_config->config());
      const CalendarSnapshot& known = m_lockCalendar->snapshot(input.now);
      input.enabled = settings.enabled;
      input.loaded = known.valid;
      input.events = known.events;
      // The shell syncs, and says nothing here of an account that fails.
      if (!settings.accounts.empty()) {
        input.accounts.push_back(
            {.failed = false, .lastSynced = known.valid ? std::optional(input.now) : std::nullopt, .reason = {}}
        );
      }
      return input;
    }
    input.enabled = m_calendar->enabled();
    for (const CalendarConfig::Account& account : calendarSettings(m_config->config()).accounts) {
      const CalendarService::AccountStatus status = m_calendar->accountStatus(account);
      DayAccount known{.failed = false, .lastSynced = status.lastSynced, .reason = {}};
      if (status.failure.has_value() && *status.failure != calendar::SyncFailure::Cancelled) {
        known.failed = true;
        known.reason = i18n::tr(calendar::syncFailureMessageKey(*status.failure, account.type == "google"));
      }
      input.accounts.push_back(std::move(known));
    }
    if (m_calendar->hasData()) {
      input.loaded = true;
      input.events = m_calendar->snapshot().events;
    }
    return input;
  }

  bool DayCard::sync() {
    DayCardData card = dayCard(facts(), size());
    if (m_synced && card == m_card) {
      return false;
    }
    m_synced = true;
    m_card = std::move(card);
    return true;
  }

  std::optional<std::chrono::milliseconds> DayCard::nextChange() const { return dayNextChange(facts(), size()); }

  void DayCard::present(Renderer& renderer) {
    const bool noAccount = m_card.state == DayState::NoAccount;
    showNotice(renderer, m_card.notice, [noAccount] {
      openSettings(noAccount ? "date-time:add-account" : "date-time");
    });
    const bool ready = m_card.state == DayState::Ready;
    m_events->setVisible(ready);
    if (size() == WidgetSize::Medium) {
      updateGround();
    }
    if (!ready) {
      return;
    }
    switch (size()) {
    case WidgetSize::Large:
      presentLarge(renderer);
      break;
    case WidgetSize::Medium:
      presentMedium(renderer);
      break;
    case WidgetSize::Small:
    case WidgetSize::Mini:
      presentSmall(renderer);
      break;
    }
  }

  void DayCard::updateGround() {
    if (m_card.state != DayState::Ready) {
      if (m_hasGround) {
        m_hasGround = false;
        setGround({});
      }
      return;
    }
    DayTimeline ground = m_card.timeline;
    ground.now.reset();
    ground.hours = {};
    if (m_hasGround && ground == m_painted) {
      return;
    }
    m_painted = std::move(ground);
    m_hasGround = true;
    std::vector<TimelineBar> bars;
    for (const DayBar& bar : m_painted.bars) {
      bars.push_back({bar.from, bar.to, calendarColor(bar.color)});
    }
    setGround([bars = std::move(bars), hours = m_painted.lastHour - m_painted.firstHour](float pixelsPerUnit) {
      return paintDayTimeline(bars, hours, pixelsPerUnit);
    });
  }

  void DayCard::presentSmall(Renderer& renderer) {
    const bool free = m_card.smallColor.empty();
    textRight(*m_stale, renderer, CardText::Footnote, m_card.stale, 144.0F, 16.0F, 72.0F, kInkDimmed);
    text(
        *m_weekday, renderer, CardText::Footnote, m_card.weekday, 16.0F, 16.0F, m_card.stale.empty() ? 128.0F : 52.0F,
        kInkDimmed
    );
    text(*m_dayNumber, renderer, CardText::Hero, m_card.dayNumber, 14.0F, 32.0F, 130.0F);
    m_colorBar->setVisible(!free);
    if (!free) {
      m_colorBar->setPosition(std::round(px(16.0F)), std::round(px(96.0F)));
      m_colorBar->setSize(px(Tokens::spaceP4), px(44.0F));
      m_colorBar->setRadius(px(Tokens::spaceP2));
      m_colorBar->setFill(calendarColor(m_card.smallColor));
    }
    const float left = free ? 16.0F : 28.0F;
    text(*m_title, renderer, CardText::Body, m_card.smallTitle, left, 100.0F, 144.0F - left);
    text(*m_line, renderer, CardText::Footnote, m_card.smallWhen, left, 120.0F, 144.0F - left, kInkDimmed);
    // What comes after a free day is a sentence: it may take a second line.
    m_line->setMaxLines(free ? 2 : 1);
    m_line->measure(renderer);
    if (m_card.soon) {
      m_line->setColor(kAmber);
    }
  }

  void DayCard::presentMedium(Renderer& renderer) {
    textRight(*m_stale, renderer, CardText::Footnote, m_card.stale, 316.0F, 16.0F, 120.0F, kInkDimmed);
    text(*m_caption, renderer, CardText::Footnote, m_card.caption, 20.0F, 16.0F, 170.0F, kInkDimmed);
    textRight(*m_side, renderer, CardText::Footnote, m_card.countdown, 316.0F, 38.0F, 96.0F, kInkDimmed);
    const float side = m_card.countdown.empty() ? 0.0F : std::ceil(m_side->width() / px(1.0F)) + 8.0F;
    text(*m_title, renderer, CardText::Lead, m_card.title, 20.0F, 34.0F, 296.0F - side);
    text(*m_line, renderer, CardText::Footnote, m_card.after, 20.0F, 60.0F, 296.0F, kInkDimmed);
    for (std::size_t i = 0; i < m_hours.size(); ++i) {
      textCentred(
          *m_hours[i], renderer, CardText::Caption, m_card.timeline.hours[i],
          kTimelineX + static_cast<float>(i) * kTimelineWidth / static_cast<float>(kDayHourLabels - 1), 128.0F, 48.0F,
          kInkArtist
      );
    }
    m_now->setVisible(m_card.timeline.now.has_value());
    if (m_card.timeline.now.has_value()) {
      m_now->setPosition(
          std::round(px(kTimelineX + *m_card.timeline.now * kTimelineWidth - 1.0F)), std::round(px(kTimelineY))
      );
      m_now->setSize(px(Tokens::spaceP2), px(kTimelineHeight));
      m_now->setRadius(px(1.0F));
      m_now->setFill(kAmber);
    }
  }

  void DayCard::presentLarge(Renderer& renderer) {
    text(*m_month, renderer, CardText::TrackLarge, m_card.month, 20.0F, 16.0F, 180.0F);
    // The year gives way to the time the events are from.
    textRight(
        *m_stale, renderer, CardText::Footnote, m_card.stale.empty() ? m_card.year : m_card.stale, 316.0F, 20.0F,
        110.0F, kInkDimmed
    );
    for (std::size_t i = 0; i < m_weekdays.size(); ++i) {
      textCentred(
          *m_weekdays[i], renderer, CardText::Caption, m_card.weekdays[i], 36.0F + static_cast<float>(i) * 44.0F,
          48.0F, 40.0F, kInkDimmed
      );
    }
    // The mockup's ink for past days, raised where this place needs more.
    const float pastInk = glassInk(0.62F);
    for (std::size_t i = 0; i < m_cells.size(); ++i) {
      CellNodes& nodes = m_cells[i];
      const bool used = i < m_card.cells.size();
      nodes.button->setVisible(used);
      nodes.number->setVisible(used);
      nodes.today->setVisible(used && m_card.cells[i].today);
      for (std::size_t dot = 0; dot < nodes.dots.size(); ++dot) {
        nodes.dots[dot]->setVisible(used && dot < m_card.cells[i].colors.size());
      }
      if (!used) {
        continue;
      }
      const DayCell& cell = m_card.cells[i];
      const float x = 16.0F + static_cast<float>(cell.column) * 44.0F;
      const float y = 68.0F + static_cast<float>(cell.row) * 32.0F;
      nodes.button->place(px(1.0F), x, y - 2.0F, 40.0F, 32.0F, 8.0F);
      nodes.button->setName(cell.name);
      nodes.today->setPosition(std::round(px(x + 8.0F)), std::round(px(y)));
      nodes.today->setSize(px(Tokens::spaceP24), px(Tokens::spaceP24));
      nodes.today->setRadius(px(Tokens::spaceP24 * 0.5F));
      nodes.today->setFill(white(1.0F));
      textCentred(
          *nodes.number, renderer, cell.today ? CardText::Track : CardText::Body, std::to_string(cell.day), x + 20.0F,
          y + 3.0F, 40.0F, cell.past ? pastInk : kInk
      );
      if (cell.today) {
        nodes.number->setColor(kOnToday);
      }
      const float first = x + 20.0F - static_cast<float>(cell.colors.size()) * 3.0F + 1.0F;
      for (std::size_t dot = 0; dot < cell.colors.size(); ++dot) {
        nodes.dots[dot]->setPosition(std::round(px(first + static_cast<float>(dot) * 6.0F)), std::round(px(y + 25.0F)));
        nodes.dots[dot]->setSize(px(Tokens::spaceP4), px(Tokens::spaceP4));
        nodes.dots[dot]->setRadius(px(Tokens::spaceP2));
        nodes.dots[dot]->setFill(calendarColor(cell.colors[dot]));
      }
    }

    // A month of six weeks reaches further down, so its events stand closer together.
    const bool tall = m_card.weeks >= 6;
    const float rule = tall ? 262.0F : 232.0F;
    const float top = tall ? 270.0F : 244.0F;
    const float pitch = tall ? 24.0F : 28.0F;
    m_rule->setPosition(std::round(px(Tokens::spaceP20)), std::round(px(rule)));
    m_rule->setSize(px(cardUnits(size()).width - Tokens::spaceP20 * 2.0F), std::max(1.0F, std::round(px(1.0F))));
    m_rule->setFill(white(0.2F));
    for (std::size_t i = 0; i < m_rows.size(); ++i) {
      RowNodes& row = m_rows[i];
      const bool used = i < m_card.rows.size();
      row.bar->setVisible(used);
      row.title->setVisible(used);
      row.when->setVisible(used);
      if (!used) {
        continue;
      }
      const DayRow& event = m_card.rows[i];
      const float y = top + static_cast<float>(i) * pitch;
      row.bar->setPosition(std::round(px(20.0F)), std::round(px(y)));
      row.bar->setSize(px(Tokens::spaceP4), px(Tokens::spaceP20));
      row.bar->setRadius(px(Tokens::spaceP2));
      row.bar->setFill(calendarColor(event.color));
      textRight(*row.when, renderer, CardText::Body, event.when, 316.0F, y + 2.0F, 120.0F, kInkSecondary);
      if (event.soon) {
        row.when->setColor(kAmber);
      }
      const float when = std::ceil(row.when->width() / px(1.0F));
      text(*row.title, renderer, CardText::Body, event.title, 32.0F, y + 2.0F, 316.0F - when - 8.0F - 32.0F);
    }
  }

} // namespace desktop_cards
