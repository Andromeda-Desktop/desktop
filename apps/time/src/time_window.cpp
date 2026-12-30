#include "time_window.h"

#include "alarm_form.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "system/launch_context.h"
#include "time/time_format.h"
#include "time_event.h"
#include "time_parts.h"
#include "time_sidebar.h"
#include "time_words.h"
#include "tokens/dialog.h"
#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <fstream>
#include <gio/gio.h>
#include <iterator>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

using namespace time_rules;
using namespace time_words;
using std::chrono::days;
using std::chrono::local_days;

namespace {

  constexpr Logger kLog("time");

  local_days today() { return dayOf({}, std::time(nullptr)); }

  std::chrono::year_month monthOf(local_days day) {
    const std::chrono::year_month_day date{day};
    return date.year() / date.month();
  }

  // "Fri, 13:00 to 14:00", "29 Dec, all day", with how it repeats.
  std::string whenText(const QuickEvent& event) {
    const local_days day = std::chrono::floor<days>(event.start);
    const Span span{.from = instant({}, event.start), .to = instant({}, event.end)};
    std::string text =
        i18n::tr("time.day-at", "day", shortDay(day, today()), "time", event.allDay ? tr("all-day") : range({}, span));
    if (!event.rule.empty()) {
      const char* repeats = event.rule.starts_with("FREQ=DAILY") ? "repeats.day"
          : event.rule.contains("MO,TU,WE,TH,FR")                ? "repeats.weekday"
          : event.rule.starts_with("FREQ=WEEKLY")                ? "repeats.week"
          : event.rule.starts_with("FREQ=MONTHLY")               ? "repeats.month"
                                                                 : "repeats.year";
      text += ", " + tr(repeats);
    }
    return text;
  }

  // The parts that the app's sheets share: the title over them and the buttons
  // under them.
  std::unique_ptr<Flex> sheetHead(const std::string& title, float s) {
    auto head = ui::row(
        {.align = FlexAlign::Center,
         .paddingH = Tokens::componentDialogPadding * s,
         .height = Tokens::componentDialogHeader * s}
    );
    head->addChild(time_parts::text(title, {.size = Tokens::typeTitle3.size, .weight = FontWeight::SemiBold}, s));
    return head;
  }

  std::unique_ptr<Flex> sheetFoot(float s) {
    return ui::row(
        {.align = FlexAlign::Center,
         .justify = FlexJustify::End,
         .gap = Tokens::spaceP8 * s,
         .padding = Tokens::componentDialogPadding * s}
    );
  }

  std::unique_ptr<Flex> sheetField(const std::string& label, float s) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
    auto cell = ui::row({.align = FlexAlign::Center, .width = 112.0F * s});
    cell->addChild(time_parts::text(label, {.color = colorSpecFromRole(ColorRole::Label2)}, s));
    row->addChild(std::move(cell));
    return row;
  }

} // namespace

TimeWindow::TimeWindow() : DeskApp({.id = kAppId, .name = "Time"}) {
  i18n::Service::instance().addDomain("time", ANDROMEDA_TRANSLATIONS_DIR);
  m_today = m_day = today();
  m_month = monthOf(m_day);
}

TimeWindow::~TimeWindow() {
  destroyWindows();
  loop().removeSource(&m_watcher);
}

void TimeWindow::startup() {
  if (bus() == nullptr) {
    throw std::runtime_error("the Time app needs the session bus");
  }
  loop().addSource(&m_watcher);
  m_paletteChanged = paletteChanged().connect([] { time_parts::takeBlue(); });
  time_parts::takeBlue();
  m_data = std::make_unique<TimeData>(*bus(), m_watcher, state(), [this] { rebuild(); });
  m_alarms = std::make_unique<AlarmData>(*bus(), [this] { rebuild(); });
  m_timers = std::make_unique<TimerData>(*bus(), [this] {
    followTimers();
    rebuild();
  });
  m_stopwatch = Stopwatch::read(state().get<nlohmann::json>("/stopwatch", {}));
  m_stopwatchPage = state().get<bool>("/timers/stopwatch", false);
  m_pages = std::make_unique<TimePages>(
      *m_data,
      TimePages::Actions{
          .show = [this](local_days day) { showDay(day); },
          .typed = [this](const std::string& text) { typed(text); },
          .fieldKey =
              [this](std::uint32_t sym, std::uint32_t modifiers) {
                // Right after an event was added the empty field keeps the focus: Ctrl+Z means the event, not the text.
                if (m_says.typed.empty() && m_says.undo && modifiers == KeyMod::Ctrl && sym == XKB_KEY_z) {
                  undo();
                  return true;
                }
                if (sym != XKB_KEY_Escape || m_says.typed.empty()) {
                  return false;
                }
                m_says = {};
                rebuild();
                return true;
              },
          .add = [this] { addTyped(); },
          .undo = [this] { undo(); },
          .open = [this](const std::string& url) { openLink(url); },
          .plan = [this](Span hour) { newEvent(hour, true); },
          .addCity = [this] { chooseCity(); },
          .editCity =
              [this](std::size_t city) {
                const auto all = m_data->everyone();
                if (city < all.size()) {
                  editCity(city, all[city]);
                }
              },
          .changed =
              [this] {
                if (m_window != nullptr) {
                  m_window->invalidate();
                }
              },
          .week = [this](local_days day) { showDay(day, Page::Week); },
          .month = [this](local_days day) { showDay(day, Page::Month); },
          .dates =
              [this](bool nepali) {
                state().set("/month/nepali", nepali);
                rebuild();
              },
          .edit = [this](const TimeEvent& event) { openEvent(event, std::nullopt); },
          .create = [this](Span span) { newEvent(span, false); },
          .move = [this](const TimeEvent& event, Span span) { moveEvent(event, span); },
          .remove =
              [this](const TimeEvent& event) {
                if (event.occurrence.has_value()) {
                  openEvent(event, std::nullopt); // which ones is asked there
                } else {
                  removeEvent(event, Scope::All);
                }
              },
          .settled =
              [this] {
                if (m_late) {
                  rebuild();
                }
              },
          .newAlarm = [this] { showAlarm(alarm_form::draftOf(nullptr)); },
          .editAlarm =
              [this](std::uint32_t id) {
                if (const TimeAlarm* alarm = m_alarms->find(id)) {
                  showAlarm(alarm_form::draftOf(alarm));
                }
              },
          .alarmOn =
              [this](std::uint32_t id, bool on) {
                if (const TimeAlarm* alarm = m_alarms->find(id)) {
                  AlarmForm form = *alarm;
                  form.on = on;
                  saveAlarm(id, form, *alarm, {});
                }
              },
          .stopAlarm = [this](std::uint32_t id) { m_alarms->stop(id, alarmEnded({}, {})); },
          .startTimer = [this](int minutes) { m_timers->start(std::chrono::minutes{minutes}); },
          .holdTimer =
              [this](std::uint32_t id, bool pause) { pause ? m_timers->pause(id) : m_timers->resume(id); },
          .addMinute = [this](std::uint32_t id) { m_timers->addMinute(id); },
          .stopTimer = [this](std::uint32_t id) { m_timers->stop(id); },
          .stopwatch =
              {.show = [this](bool shown) { showStopwatch(shown); },
               .toggle = [this] { toggleStopwatch(); },
               .lap = [this] { changeStopwatch([this](const Stopwatch::Moment& now) { m_stopwatch.endLap(now); }); },
               .reset = [this] { changeStopwatch([this](const Stopwatch::Moment&) { m_stopwatch.reset(); }); }},
      }
  );

  commands().add(
      {.id = "file.new-event",
       .label = tr("command.new-event"),
       .group = "File",
       .shortcut = KeyChord{.sym = XKB_KEY_n, .modifiers = KeyMod::Ctrl},
       .run = [this] {
         if (m_page == Page::Alarms) {
           showAlarm(alarm_form::draftOf(nullptr));
           return;
         }
         if (m_page != Page::Week && m_page != Page::Month) {
           focusField();
           return;
         }
         // The next whole hour, on the day that shows.
         const local_days now = today();
         const Span whole = dayIn({}, now);
         const std::int64_t next = (std::time(nullptr) - whole.from) / kHour + 1;
         const std::int64_t from =
             instant({}, m_day + std::chrono::hours{m_day == now ? std::min<std::int64_t>(next, 23) : 9});
         newEvent({.from = from, .to = from + kHour}, false);
       }}
  );
  commands().add({.id = "view.toggle-sidebar", .label = i18n::tr("desk.window.sidebar"), .group = "View",
                  .shortcut = KeyChord{.sym = XKB_KEY_F9, .modifiers = 0},
                  .enabled = [this] { return m_window != nullptr; }, .run = [this] { m_window->toggleSidebar(); }});
  commands().add({.id = "file.new-alarm", .label = tr("command.new-alarm"), .group = "File", .run = [this] {
                    go(Page::Alarms);
                    showAlarm(alarm_form::draftOf(nullptr));
                  }});
  commands().add({.id = "file.add-city", .label = tr("add-city"), .group = "File", .run = [this] {
                    go(Page::World);
                    chooseCity();
                  }});
  commands().add(
      {.id = "edit.undo",
       .label = tr("command.undo"),
       .group = "Edit",
       .shortcut = KeyChord{.sym = XKB_KEY_z, .modifiers = KeyMod::Ctrl},
       .run = [this] { undo(); }}
  );
  commands().add(
      {.id = "go.today",
       .label = tr("today"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_1, .modifiers = KeyMod::Ctrl},
       .run = [this] { showDay(today()); }}
  );
  commands().add(
      {.id = "go.week",
       .label = tr("week.title"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_2, .modifiers = KeyMod::Ctrl},
       .run = [this] { go(Page::Week); }}
  );
  commands().add(
      {.id = "go.month",
       .label = tr("month-page.title"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_3, .modifiers = KeyMod::Ctrl},
       .run = [this] { go(Page::Month); }}
  );
  commands().add(
      {.id = "go.alarms",
       .label = tr("alarm.title"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_4, .modifiers = KeyMod::Ctrl},
       .run = [this] { go(Page::Alarms); }}
  );
  commands().add(
      {.id = "go.timers",
       .label = tr("timer.title"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_5, .modifiers = KeyMod::Ctrl},
       .run = [this] { go(Page::Timers); }}
  );
  commands().add({.id = "go.stopwatch", .label = tr("stopwatch.title"), .group = "Go", .run = [this] {
                    go(Page::Timers);
                    showStopwatch(true);
                  }});
  commands().add(
      {.id = "go.world",
       .label = tr("world.title"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_6, .modifiers = KeyMod::Ctrl},
       .run = [this] { go(Page::World); }}
  );
  commands().add(
      {.id = "go.day-before",
       .label = tr("day-before"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_Left, .modifiers = KeyMod::Alt},
       .run = [this] { step(-1); }}
  );
  commands().add(
      {.id = "go.day-after",
       .label = tr("day-after"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_Right, .modifiers = KeyMod::Alt},
       .run = [this] { step(1); }}
  );
}

AppWindow& TimeWindow::createWindow() {
  AppWindow& window = addWindow({
      .appId = kAppId,
      .title = info().name,
      .width = 1240,
      .height = 820,
      .minWidth = 640,
      .minHeight = 480,
      .sidebarWidth = Tokens::componentSidebarWidth,
      .material = AppWindow::Material::Glass,
      .contentCard = true,
      .sidebarToggle = true,
      .contentFollowsSize = true,
  });
  m_window = &window;
  window.setSidebarBuilder([this](Renderer&, float width, float height) { return buildSidebar(width, height); });
  // The page says what it is: no title over it.
  window.setTitleSlotBuilder([] { return ui::row({}); });
  window.setContentBuilder([this](Renderer&, float width, float height) {
    m_field = nullptr;
    m_pages->leave();
    const auto selected = std::exchange(m_selected, std::nullopt);
    const float scale = m_window->uiScale();
    if (m_page == Page::World) {
      return m_pages->world(width, height, scale);
    }
    if (m_page == Page::Alarms) {
      return m_pages->alarms(*m_alarms, m_says, firstWeekday(), width, height, scale);
    }
    if (stopwatchShows()) {
      return m_pages->stopwatch(m_stopwatch, width, height, scale);
    }
    if (m_page == Page::Timers) {
      return m_pages->timers(*m_timers, width, height, scale);
    }
    if (m_page == Page::Week) {
      return m_pages->week(m_day, m_says, firstWeekday(), width, height, scale);
    }
    if (m_page == Page::Month) {
      return m_pages->month(
          m_day, m_says, firstWeekday(), state().get<bool>("/month/nepali", false), width, height, scale
      );
    }
    auto page = m_pages->today(m_day, m_says, &m_field, width, height, scale);
    if (m_field != nullptr && selected.has_value()) {
      m_field->selectRange(selected->first, selected->second);
    }
    return page;
  });
  window.setKeyHandler([this](const KeyboardEvent& event) {
    return (m_sidebar != nullptr
            && m_window->input().focusedArea() == m_sidebar->focusArea()
            && m_sidebar->onKey(event))
        || stopwatchKey(event);
  });
  window.setLayoutCallback([this] {
    if (const std::string place = m_pages->weekPlace(); !place.empty()) {
      kLog.debug("week {}", place);
    }
    if (const std::string place = m_pages->alarmPlace(); !place.empty()) {
      kLog.debug("alarm switch {}", place);
    }
    if (const std::string places = m_pages->timerPlaces(); !places.empty()) {
      kLog.debug("timer buttons at{}", places);
    }
    if (m_field != nullptr && std::exchange(m_wantsFieldFocus, false)) {
      m_window->input().setFocus(m_field->inputArea());
    }
  });
  m_clock = std::make_unique<ShownTimer>();
  followClock();
  m_second = std::make_unique<ShownTimer>();
  followTimers();
  return window;
}

void TimeWindow::windowClosed(AppWindow& window) {
  if (&window == m_window) {
    m_clock.reset();
    m_second.reset();
    m_window = nullptr;
    m_field = nullptr;
    m_sidebar = nullptr;
  }
}

void TimeWindow::action(
    const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken
) {
  if (name == "alarms") {
    showDay(m_day, Page::Alarms);
    activate(activationToken);
    return;
  }
  if (name == "timers") {
    showStopwatch(false); // the bar and the calendar mean a timer
    showDay(m_day, Page::Timers);
    activate(activationToken);
    return;
  }
  if (name == "new-event") {
    m_page = Page::Today;
    typed(parameter.empty() ? std::string() : parameter.front());
    m_wantsFieldFocus = true;
    rebuild();
    activate(activationToken);
    return;
  }
  DeskApp::action(name, parameter, activationToken);
}

void TimeWindow::followClock() {
  if (m_window == nullptr || m_clock == nullptr) {
    return;
  }
  if (const local_days now = today(); now != m_today) {
    // Midnight: a window that showed today still does.
    if (m_day == m_today) {
      showDay(now);
    }
    m_today = now;
  }
  const auto left = std::chrono::milliseconds{1000 * (60 - std::time(nullptr) % 60) + 20};
  m_clock->startRepeating(m_window->shownTimers(), left, [this] {
    DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
      followClock();
      if (m_field == nullptr || !m_field->composing()) {
        rebuild();
      }
    });
  });
}

void TimeWindow::followTimers() {
  if (m_window == nullptr || m_second == nullptr || m_timers == nullptr) {
    return;
  }
  if (!m_timers->running() && !m_stopwatch.running()) {
    m_second->stop();
    return;
  }
  const std::chrono::milliseconds ticks{stopwatchShows() && m_stopwatch.running() ? 100 : 1000};
  if (m_second->active() && m_ticks == ticks) {
    return;
  }
  m_ticks = ticks;
  m_second->startRepeating(m_window->shownTimers(), ticks, [this] {
    m_pages->countTimers(*m_timers);
    m_pages->countStopwatch(m_stopwatch);
    if (m_sidebar != nullptr) {
      m_sidebar->setCount("timers", timerCount());
    }
    m_window->invalidate();
  });
}

void TimeWindow::showStopwatch(bool shown) {
  if (m_stopwatchPage != shown) {
    m_stopwatchPage = shown;
    state().set("/timers/stopwatch", shown);
    followTimers();
    rebuild();
  }
}

void TimeWindow::changeStopwatch(const std::function<void(const Stopwatch::Moment& now)>& change) {
  change(Stopwatch::now());
  state().set("/stopwatch", m_stopwatch.save());
  state().save();
  kLog.debug(
      "stopwatch {} at {}, {} laps", m_stopwatch.running() ? "runs" : "stands",
      Stopwatch::text(m_stopwatch.at(Stopwatch::now())), m_stopwatch.laps().size()
  );
  followTimers();
  rebuild();
}

void TimeWindow::toggleStopwatch() {
  changeStopwatch([this](const Stopwatch::Moment& now) {
    m_stopwatch.running() ? m_stopwatch.pause(now) : m_stopwatch.start(now);
  });
}

bool TimeWindow::stopwatchKey(const KeyboardEvent& event) {
  // On a button that has the focus Space presses that one.
  if (!stopwatchShows() || !event.pressed || event.modifiers != 0 || m_window->input().focusedArea() != nullptr) {
    return false;
  }
  const bool lap = event.sym == XKB_KEY_l || event.sym == XKB_KEY_L;
  if (event.sym != XKB_KEY_space && !lap) {
    return false;
  }
  if (event.repeat) {
    return true; // a key that is held is one press
  }
  if (!lap) {
    toggleStopwatch();
  } else if (m_stopwatch.running()) {
    changeStopwatch([this](const Stopwatch::Moment& now) { m_stopwatch.endLap(now); });
  }
  return true;
}

std::string TimeWindow::timerCount() const {
  if (m_timers->timers().empty()) {
    return m_stopwatch.fresh() ? std::string() : Stopwatch::seconds(m_stopwatch.at(Stopwatch::now()));
  }
  const TimeTimer& first = m_timers->timers().front();
  return first.state == TimeTimer::State::Done ? tr("timer.done") : TimeTimer::text(first.leftAt(TimerData::boot()));
}

void TimeWindow::rebuild() {
  if (m_window != nullptr) {
    // A sheet that is being filled in and a drag go on; closing and ending them comes back here.
    if (m_window->hasSheet() || m_pages->busy()) {
      m_late = true;
      return;
    }
    m_late = false;
    if (m_field != nullptr && !m_field->value().empty()) {
      m_selected = {{m_field->selectionAnchor(), m_field->caret()}}; // the page is built again under the
                                                                     // words being typed
    }
    m_window->requestRebuild();
  }
}

void TimeWindow::go(Page page) {
  if (m_page != page) {
    showDay(m_day, page);
  }
}

void TimeWindow::showDay(local_days day, Page page) {
  if (page != m_page || day != m_day) {
    m_says = {.typed = m_says.typed};
    m_alarmUndo = {};
  }
  if (page == Page::Week && m_page != Page::Week) {
    m_pages->forgetScroll();
  }
  m_page = page;
  m_day = day;
  m_month = monthOf(day);
  followTimers();
  // What the page shows: six weeks have every month in them, in both calendars.
  const auto [before, after] = page == Page::Month ? std::pair{days{40}, days{75}}
      : page == Page::Week                         ? std::pair{days{7}, days{8}}
                                                   : std::pair{days{0}, days{15}};
  m_data->look(day, day - before, day + after);
  rebuild();
}

void TimeWindow::step(int by) {
  if (m_page == Page::Month) {
    const bool nepali = state().get<bool>("/month/nepali", false);
    showDay(m_pages->monthStart(m_day, nepali, by), Page::Month);
  } else {
    showDay(m_day + days{m_page == Page::Week ? 7 * by : by}, m_page == Page::Week ? Page::Week : Page::Today);
  }
}

int TimeWindow::firstWeekday() const {
  // Nepali calendars begin the week on Sunday, and so does the shell's while it shows one.
  return m_data->nepali(m_day).has_value() ? 0 : localeFirstDayOfWeek();
}

std::unique_ptr<Node> TimeWindow::buildSidebar(float width, float height) {
  const std::int64_t now = std::time(nullptr);
  const auto ahead = std::ranges::count_if(m_data->events(dayIn({}, today())), [&](const TimeEvent& event) {
    return !event.allDay && event.span.to > now;
  });
  const TimeAlarm* const alarm = m_alarms->first();
  TimeSidebar::Props props{
      .pages =
          {{.id = "today",
            .symbol = "timeline",
            .name = tr("today"),
            .count = ahead > 0 ? i18n::tr("time.ahead", "count", ahead) : std::string()},
           {.id = "week", .symbol = "calendar-week", .name = tr("week.title"), .count = {}},
           {.id = "month", .symbol = "calendar-month", .name = tr("month-page.title"), .count = {}},
           {.id = "alarms",
            .symbol = "alarm",
            .name = tr("alarm.title"),
            .count = alarm != nullptr ? clock(
                                            {},
                                            alarm->until != 0      ? alarm->until
                                                : alarm->next != 0 ? alarm->next
                                                                   : now
                                        )
                                      : std::string()},
           {.id = "timers", .symbol = "hourglass", .name = tr("timer.title"), .count = timerCount()},
           {.id = "world",
            .symbol = "world",
            .name = tr("world.title"),
            .count = m_data->cities().empty() ? std::string() : std::to_string(m_data->cities().size())}},
      .selected = m_page == Page::Today ? "today"
          : m_page == Page::Week        ? "week"
          : m_page == Page::Month       ? "month"
          : m_page == Page::Alarms      ? "alarms"
          : m_page == Page::Timers      ? "timers"
                                        : "world",
      .month = m_month,
      .today = today(),
      .day = m_day,
      .firstWeekday = firstWeekday(),
      .onPage =
          [this](const std::string& id) {
            if (id == "today") {
              showDay(today());
            } else {
              go(id == "week"         ? Page::Week
                     : id == "month"  ? Page::Month
                     : id == "alarms" ? Page::Alarms
                     : id == "timers" ? Page::Timers
                                      : Page::World);
            }
            m_window->sidebarChosen();
          },
      .onCalendar = [this](const std::string& name) { m_data->setHidden(name, !m_data->hidden(name)); },
      .onCalendarMenu = [this](const std::string& name, float x, float y) { openCalendarMenu(name, x, y); },
      .onDay = [this](
                   local_days day
               ) {
        showDay(day, m_page == Page::World || m_page == Page::Alarms || m_page == Page::Timers ? Page::Today : m_page);
        m_window->sidebarChosen();
      },
      .onMonth =
          [this](std::chrono::year_month month) {
            m_month = month;
            DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] { m_window->rebuildSidebar(); });
          },
  };
  for (const TimeCalendar& calendar : m_data->calendars()) {
    props.calendars.push_back(
        {.name = calendar.name,
         .symbol = m_data->sign(calendar.name),
         .note = calendar.here ? std::string() : tr("read-only"),
         .hidden = m_data->hidden(calendar.name)}
    );
  }
  auto sidebar = std::make_unique<TimeSidebar>(m_window->uiScale(), width, height, std::move(props));
  m_sidebar = sidebar.get();
  return sidebar;
}

void TimeWindow::typed(const std::string& text) {
  m_says = {.typed = text};
  if (!StringUtils::trim(text).empty()) {
    const QuickRead read = readQuickEvent(text, localTime({}, std::time(nullptr)));
    m_says.good = read.event.has_value() && !read.title.empty();
    m_says.says = m_says.good ? whenText(*read.event) : tr(read.event.has_value() ? "field.no-title" : "field.no-time");
  }
  m_pages->setField(m_says);
  if (m_window != nullptr) {
    m_window->invalidate();
  }
}

void TimeWindow::addTyped() {
  const QuickRead read = readQuickEvent(m_says.typed, localTime({}, std::time(nullptr)));
  if (!read.event.has_value() || read.title.empty()) {
    return;
  }
  m_data->add(*read.event, [this, event = *read.event](const std::string& failure) {
    if (!failure.empty()) {
      failed(failure, false);
      return;
    }
    m_says = {.says = i18n::tr("time.added", "title", event.title, "when", whenText(event)), .undo = true};
    rebuild();
  });
}

void TimeWindow::undo() {
  if (m_page == Page::Alarms) {
    if (const auto undo = std::exchange(m_alarmUndo, {})) {
      undo();
    }
    return;
  }
  m_data->undo([this](const std::string& failure) {
    if (failure.empty()) {
      m_says = {};
    } else {
      kLog.warn("undo: {}", failure);
      m_says = {.says = tr("undo-nothing")};
    }
    rebuild();
  });
}

void TimeWindow::failed(const std::string& why, bool changed, std::function<void()> again) {
  kLog.warn("{} an event: {}", changed ? "change" : "add", why);
  if (m_window == nullptr) {
    return;
  }
  alert(tr(changed ? "change-failed" : "add-failed"), tr(changed ? "change-failed-hint" : "add-failed-hint"),
        std::move(again));
}

void TimeWindow::alert(std::string title, std::string body, std::function<void()> again) {
  m_window->presentAlert(
      {.title = std::move(title),
       .body = std::move(body),
       .buttons =
           {{.text = tr("ok"),
             .variant = ButtonVariant::Primary,
             .onClick = later([this, again = std::move(again)] {
               closeSheet();
               if (again) {
                 again();
               }
             })}},
       .scale = m_window->uiScale()},
      [] {}
  );
}

void TimeWindow::focusField() {
  m_wantsFieldFocus = true;
  if (m_page != Page::Today) {
    go(Page::Today);
  } else if (m_window != nullptr) {
    m_window->invalidate();
    if (m_field != nullptr) {
      m_wantsFieldFocus = false;
      m_window->input().setFocus(m_field->inputArea());
    }
  }
}

void TimeWindow::openLink(const std::string& address) {
  if (m_window == nullptr || (!address.starts_with("https://") && !address.starts_with("http://"))) {
    return;
  }
  GError* error = nullptr;
  if (!app_launch::openUri(address, [this](const std::string& id) { return m_window->activationToken(id); }, &error)) {
    kLog.warn("open a link: {}", error != nullptr ? error->message : "?");
    g_clear_error(&error);
  }
}

void TimeWindow::openCalendarMenu(const std::string& calendar, float x, float y) {
  static constexpr std::array<const char*, 11> kSigns{"calendar", "user",  "briefcase", "home",    "flag", "school",
                                                      "cake",     "plane", "heart",     "barbell", "moon"};
  std::vector<ContextMenuControlEntry> entries;
  constexpr std::int32_t kShow = 100;
  entries.push_back({.id = kShow, .label = tr(m_data->hidden(calendar) ? "calendar.show" : "calendar.hide")});
  entries.push_back({.separator = true});
  entries.push_back({.label = tr("calendar.sign"), .header = true});
  const std::string own = m_data->sign(calendar);
  for (std::size_t i = 0; i < kSigns.size(); ++i) {
    entries.push_back(
        {.id = static_cast<std::int32_t>(i), .label = tr(std::string("sign.") + kSigns[i]), .glyph = kSigns[i]}
    );
    if (own == kSigns[i]) {
      entries.back().enabled = false;
    }
  }
  m_window->openContextMenu(std::move(entries), x, y, [this, calendar](std::int32_t id) {
    if (id == kShow) {
      m_data->setHidden(calendar, !m_data->hidden(calendar));
    } else if (id >= 0 && id < static_cast<std::int32_t>(kSigns.size())) {
      m_data->setSign(calendar, kSigns[static_cast<std::size_t>(id)]);
    }
  });
}

void TimeWindow::newEvent(Span span, bool everyone) {
  auto draft = time_event::newDraft(span, false);
  draft->everyone = everyone;
  showEvent(std::move(draft));
}

void TimeWindow::openEvent(const TimeEvent& event, std::optional<Span> span) {
  if (!event.editable) {
    showEvent(time_event::viewOf(event));
    return;
  }
  m_data->read(event, [this, event, span](std::optional<EventForm> form) {
    if (!form.has_value()) {
      m_says = {.typed = m_says.typed, .says = tr("gone")};
      rebuild();
      return;
    }
    auto draft = time_event::draftOf(event, std::move(*form));
    if (span.has_value()) {
      time_event::setSpan(*draft, *span);
    }
    showEvent(std::move(draft));
  });
}

void TimeWindow::showEvent(std::shared_ptr<time_event::Draft> draft) {
  if (m_window == nullptr) {
    return;
  }
  const time_event::Actions actions{
      .built =
          [this, first = std::make_shared<bool>(draft->form.title.empty())](Input& title) {
            if (std::exchange(*first, false)) {
              DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, title = &title] {
                if (m_window->hasSheet()) {
                  m_window->input().setFocus(title->inputArea());
                }
              });
            }
          },
      .redraw = later([this] { m_window->requestRebuild(); }),
      .cancel = later([this] { closeSheet(); }),
      .save = later([this, draft] { saveEvent(draft); }),
      .remove = later([this, draft] {
        closeSheet();
        removeEvent(*draft->event, draft->scope);
      }),
      .open = [this](const std::string& url) { openLink(url); },
  };
  m_window->presentSheet(
      [this, draft, actions](float s) { return time_event::sheet(draft, *m_data, actions, firstWeekday(), s); },
      [this] { closeSheet(); }
  );
}

void TimeWindow::saveEvent(const std::shared_ptr<time_event::Draft>& kept) {
  const time_event::Draft& draft = *kept;
  closeSheet();
  EventForm form = draft.form;
  form.title = StringUtils::trim(form.title);
  const std::string says = i18n::tr(
      draft.event.has_value() ? "time.changed" : "time.added", "title", form.title, "when",
      i18n::tr(
          "time.day-at", "day", shortDay(std::chrono::floor<days>(form.start), today()), "time",
          form.allDay ? tr("all-day") : range({}, {.from = instant({}, form.start), .to = instant({}, form.end)})
      )
  );
  auto done = ended(says, draft.event.has_value(), [this, kept] { showEvent(kept); });
  if (!draft.event.has_value()) {
    m_data->add(form, draft.folder, std::move(done));
  } else if (form == draft.before) {
    rebuild();
  } else {
    m_data->change(*draft.event, draft.before, form, draft.series() ? draft.scope : Scope::All, std::move(done));
  }
}

void TimeWindow::moveEvent(const TimeEvent& event, Span span) {
  if (event.occurrence.has_value()) {
    openEvent(event, span); // it asks which ones
    return;
  }
  m_data->read(event, [this, event, span](std::optional<EventForm> form) {
    if (!form.has_value()) {
      rebuild();
      return;
    }
    EventForm after = *form;
    after.start = localTime({}, span.from);
    after.end = localTime({}, span.to);
    m_data->change(event, *form, after, Scope::All, ended(i18n::tr("time.changed", "title", event.title), true));
  });
}

void TimeWindow::removeEvent(const TimeEvent& event, Scope scope) {
  m_data->remove(
      event, event.occurrence.has_value() ? scope : Scope::All,
      ended(i18n::tr("time.removed", "title", event.title), true)
  );
}

TimeData::Done TimeWindow::ended(const std::string& says, bool changed, std::function<void()> again) {
  return [this, says, changed, again = std::move(again)](const std::string& failure) {
    if (failure.empty()) {
      m_says = {.typed = m_says.typed, .says = says, .undo = true};
    } else {
      failed(failure, changed, again);
    }
    rebuild();
  };
}

void TimeWindow::showAlarm(std::shared_ptr<alarm_form::Draft> draft) {
  if (m_window == nullptr) {
    return;
  }
  const alarm_form::Actions actions{
      .built =
          [this, first = std::make_shared<bool>(true)](Input& time) {
            if (std::exchange(*first, false)) {
              DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, time = &time] {
                if (m_window->hasSheet()) {
                  m_window->input().setFocus(time->inputArea());
                  time->selectAll();
                }
              });
            }
          },
      .redraw = later([this] { m_window->requestRebuild(); }),
      .cancel = later([this] { closeSheet(); }),
      .save = later([this, draft] {
        closeSheet();
        AlarmForm form = draft->form;
        form.name = StringUtils::trim(form.name);
        const std::string says = i18n::tr(
            "time.alarm.added", "name", form.name.empty() ? tr("alarm.unnamed") : form.name, "time",
            std::format("{:02}:{:02}", form.minute / 60, form.minute % 60)
        );
        saveAlarm(draft->id, form, draft->id.has_value() ? std::optional(draft->before) : std::nullopt, says,
                  [this, draft] { showAlarm(draft); });
      }),
      .remove = later([this, draft] {
        closeSheet();
        removeAlarm(*draft->id);
      }),
      .play = [this](const std::string& sound) { m_alarms->play(sound); },
  };
  m_window->presentSheet(
      [this, draft, actions](float s) { return alarm_form::sheet(draft, actions, firstWeekday(), s); },
      [this] { closeSheet(); }
  );
}

void TimeWindow::saveAlarm(
    std::optional<std::uint32_t> id, const AlarmForm& alarm, std::optional<AlarmForm> before, const std::string& says,
    std::function<void()> again
) {
  if (!id.has_value()) {
    m_alarms->add(
        alarm, alarmEnded(
                   says, [this](std::uint32_t made) { m_alarms->remove(made, alarmEnded({}, {})); }, std::move(again)
               )
    );
    return;
  }
  std::function<void(std::uint32_t)> undo;
  if (!says.empty() && before.has_value()) {
    undo = [this, before = *before](std::uint32_t changed) { m_alarms->change(changed, before, alarmEnded({}, {})); };
  }
  m_alarms->change(*id, alarm, alarmEnded(says, std::move(undo), std::move(again)));
}

void TimeWindow::removeAlarm(std::uint32_t id) {
  const TimeAlarm* alarm = m_alarms->find(id);
  if (alarm == nullptr) {
    return;
  }
  const std::string says = i18n::tr("time.removed", "title", alarm->name.empty() ? tr("alarm.unnamed") : alarm->name);
  m_alarms->remove(id, alarmEnded(says, [this, form = AlarmForm(*alarm)](std::uint32_t) {
                     m_alarms->add(form, alarmEnded({}, {}));
                   }));
}

AlarmData::Done TimeWindow::alarmEnded(
    const std::string& says, std::function<void(std::uint32_t id)> undo, std::function<void()> again
) {
  return [this, says, undo = std::move(undo), again = std::move(again)](const std::string& failure, std::uint32_t id) {
    m_alarmUndo = {};
    m_says = {.typed = m_says.typed};
    if (failure.empty()) {
      m_says.says = says;
      m_says.undo = undo != nullptr;
      if (undo) {
        m_alarmUndo = [undo, id] { undo(id); };
      }
    } else {
      kLog.warn("change an alarm: {}", failure);
      if (m_window != nullptr) {
        alert(tr("alarm.failed-set"), tr("alarm.failed-set-hint"), again);
      }
    }
    rebuild();
  };
}

std::function<void()> TimeWindow::later(std::function<void()> run) {
  return [this, run = std::move(run)] {
    if (m_window != nullptr) {
      DeferredCall::callLaterIfAlive(m_window->aliveToken(), run);
    }
  };
}

void TimeWindow::closeSheet() {
  if (m_window != nullptr) {
    m_window->dismissSheet();
    rebuild(); // what changed under it, and the outline of a drag that made it
  }
}

void TimeWindow::chooseCity() {
  if (m_window == nullptr) {
    return;
  }
  if (m_places.empty()) {
    for (const char* file : {"/usr/share/zoneinfo/zone.tab", "/usr/share/zoneinfo/zone1970.tab"}) {
      if (std::ifstream in{file}; in) {
        std::ostringstream text;
        text << in.rdbuf();
        m_places = places(text.str());
        break;
      }
    }
    m_places.insert(m_places.end(), morePlaces().begin(), morePlaces().end());
    std::ranges::sort(m_places, {}, &Place::name);
  }
  m_window->presentSheet(
      [this](float s) {
        auto sheet = ui::column({.align = FlexAlign::Stretch, .width = Tokens::componentDialogWidth * s});
        sheet->addChild(sheetHead(tr("add-city"), s));
        const std::int64_t now = std::time(nullptr);
        std::vector<SearchPickerOption> options;
        options.reserve(m_places.size());
        for (const Place& place : m_places) {
          options.push_back(
              {.value = place.zone + "|" + place.name, .label = place.name, .description = clock(place.zone, now)}
          );
        }
        auto body = ui::column({.align = FlexAlign::Stretch, .paddingH = Tokens::componentDialogPadding * s});
        SearchPicker* picker = nullptr;
        body->addChild(
            ui::searchPicker(
                {.out = &picker,
                 .placeholder = tr("city.search"),
                 .emptyText = tr("city.none"),
                 .options = std::move(options),
                 .height = 320.0F * s,
                 .onActivated =
                     [this](const SearchPickerOption& option) {
                       const std::size_t bar = option.value.find('|');
                       City city{.zone = option.value.substr(0, bar), .name = option.value.substr(bar + 1), .who = {}};
                       DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, city] {
                         editCity(m_data->cities().size() + 1, city);
                       });
                     },
                 .onCancel =
                     [this] { DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] { closeSheet(); }); }}
            )
        );
        sheet->addChild(std::move(body));
        auto foot = sheetFoot(s);
        foot->addChild(ui::button({.text = tr("cancel"), .onClick = [this] {
                                     DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] { closeSheet(); });
                                   }}));
        sheet->addChild(std::move(foot));
        DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, picker] {
          if (m_window->hasSheet()) {
            m_window->input().setFocus(picker->filterInputArea());
          }
        });
        return sheet;
      },
      [this] { closeSheet(); }
  );
}

void TimeWindow::editCity(std::size_t index, City city) {
  auto draft = std::make_shared<City>(std::move(city));
  const bool home = index == 0;
  const bool added = index > m_data->cities().size();
  const auto save = [this, draft, index, home, added] {
    DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, draft, index, home, added] {
      closeSheet();
      draft->who = StringUtils::trim(draft->who);
      if (home) {
        m_data->setHome(*draft);
        return;
      }
      auto cities = m_data->cities();
      if (added) {
        cities.push_back(*draft);
      } else if (index <= cities.size()) {
        cities[index - 1] = *draft;
      }
      m_data->setCities(std::move(cities));
    });
  };
  const auto build = [this, draft, index, home, added, save](float s) {
    auto sheet = ui::column({.align = FlexAlign::Stretch, .width = Tokens::componentDialogWidth * s});
    sheet->addChild(sheetHead(draft->name, s));
    auto body = ui::column(
        {.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .paddingH = Tokens::componentDialogPadding * s}
    );
    if (!home) {
      auto who = sheetField(tr("city.who"), s);
      who->addChild(
          ui::input(
              {.value = draft->who,
               .placeholder = tr("city.who-hint"),
               .fontSize = Style::fontSizeBody * s,
               .controlHeight = Style::controlHeight * s,
               .flexGrow = 1.0F,
               .onChange = [draft](const std::string& text) { draft->who = text; },
               .onSubmit = [save](const std::string&) { save(); }}
          )
      );
      body->addChild(std::move(who));
    }
    // Whole hours, and the time that is set when it is another one.
    const auto hours = [&](const char* label, int City::* at) {
      std::vector<int> minutes;
      for (int hour = 0; hour < 24; ++hour) {
        minutes.push_back(hour * 60);
      }
      const int own = draft.get()->*at % (24 * 60);
      if (own % 60 != 0) {
        minutes.insert(std::ranges::upper_bound(minutes, own), own);
      }
      std::vector<std::string> names;
      for (const int minute : minutes) {
        names.push_back(std::format("{:02}:{:02}", minute / 60, minute % 60));
      }
      const auto chosen = static_cast<std::size_t>(std::ranges::find(minutes, own) - minutes.begin());
      auto row = sheetField(tr(label), s);
      row->addChild(
          ui::select(
              {.options = std::move(names),
               .selectedIndex = chosen,
               .fontSize = Style::fontSizeBody * s,
               .controlHeight = Style::controlHeight * s,
               .onSelectionChanged = [draft, at, minutes](std::size_t choice, std::string_view) {
                 draft.get()->*at = minutes[choice];
               }}
          )
      );
      body->addChild(std::move(row));
    };
    hours("city.wakes", &City::wakes);
    hours("city.sleeps", &City::sleeps);
    sheet->addChild(std::move(body));
    auto foot = sheetFoot(s);
    if (!home && !added) {
      foot->addChild(
          ui::button({.text = tr("city.remove"), .variant = ButtonVariant::Destructive, .onClick = [this, index] {
                        DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, index] {
                          closeSheet();
                          auto cities = m_data->cities();
                          if (index >= 1 && index <= cities.size()) {
                            cities.erase(cities.begin() + static_cast<std::ptrdiff_t>(index - 1));
                            m_data->setCities(std::move(cities));
                          }
                        });
                      }})
      );
      foot->addChild(ui::spacer());
    }
    foot->addChild(ui::button({.text = tr("cancel"), .onClick = [this] {
                                 DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] { closeSheet(); });
                               }}));
    foot->addChild(
        ui::button({.text = tr(added ? "city.add" : "done"), .variant = ButtonVariant::Primary, .onClick = save})
    );
    sheet->addChild(std::move(foot));
    return sheet;
  };
  if (m_window->hasSheet()) {
    m_window->replaceSheet(build, [this] { closeSheet(); });
  } else {
    m_window->presentSheet(build, [this] { closeSheet(); });
  }
}
