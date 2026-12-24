#include "time_window.h"

#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "system/launch_context.h"
#include "time/time_format.h"
#include "time_parts.h"
#include "time_sidebar.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <fstream>
#include <gio/gio.h>
#include <iterator>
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
          .plan = [this](Span hour) { planEvent(hour); },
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
      }
  );

  commands().add(
      {.id = "file.new-event",
       .label = tr("command.new-event"),
       .group = "File",
       .shortcut = KeyChord{.sym = XKB_KEY_n, .modifiers = KeyMod::Ctrl},
       .run = [this] { focusField(); }}
  );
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
      {.id = "go.world",
       .label = tr("world.title"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_2, .modifiers = KeyMod::Ctrl},
       .run = [this] { go(Page::World); }}
  );
  commands().add(
      {.id = "go.day-before",
       .label = tr("day-before"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_Left, .modifiers = KeyMod::Alt},
       .run = [this] { showDay(m_day - days{1}); }}
  );
  commands().add(
      {.id = "go.day-after",
       .label = tr("day-after"),
       .group = "Go",
       .shortcut = KeyChord{.sym = XKB_KEY_Right, .modifiers = KeyMod::Alt},
       .run = [this] { showDay(m_day + days{1}); }}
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
    const auto selected = std::exchange(m_selected, std::nullopt);
    if (m_page == Page::World) {
      return m_pages->world(width, height, m_window->uiScale());
    }
    auto page = m_pages->today(m_day, m_says, &m_field, width, height, m_window->uiScale());
    if (m_field != nullptr && selected.has_value()) {
      m_field->selectRange(selected->first, selected->second);
    }
    return page;
  });
  window.setKeyHandler([this](const KeyboardEvent& event) {
    return m_sidebar != nullptr && m_window->input().focusedArea() == m_sidebar->focusArea() && m_sidebar->onKey(event);
  });
  window.setLayoutCallback([this] {
    if (m_field != nullptr && std::exchange(m_wantsFieldFocus, false)) {
      m_window->input().setFocus(m_field->inputArea());
    }
  });
  m_clock = std::make_unique<ShownTimer>();
  followClock();
  return window;
}

void TimeWindow::windowClosed(AppWindow& window) {
  if (&window == m_window) {
    m_clock.reset();
    m_window = nullptr;
    m_field = nullptr;
    m_sidebar = nullptr;
  }
}

void TimeWindow::action(
    const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken
) {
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

void TimeWindow::rebuild() {
  if (m_window != nullptr) {
    if (m_field != nullptr && !m_field->value().empty()) {
      m_selected = {{m_field->selectionAnchor(), m_field->caret()}}; // the page is built again under the
                                                                     // words being typed
    }
    m_window->requestRebuild();
  }
}

void TimeWindow::go(Page page) {
  if (m_page != page) {
    m_page = page;
    rebuild();
  }
}

void TimeWindow::showDay(local_days day) {
  m_page = Page::Today;
  m_day = day;
  m_month = monthOf(day);
  m_data->look(day);
  rebuild();
}

std::unique_ptr<Node> TimeWindow::buildSidebar(float width, float height) {
  const std::int64_t now = std::time(nullptr);
  const auto ahead = std::ranges::count_if(m_data->events(dayIn({}, today())), [&](const TimeEvent& event) {
    return !event.allDay && event.span.to > now;
  });
  TimeSidebar::Props props{
      .pages =
          {{.id = "today",
            .symbol = "timeline",
            .name = tr("today"),
            .count = ahead > 0 ? i18n::tr("time.ahead", "count", ahead) : std::string()},
           {.id = "world",
            .symbol = "world",
            .name = tr("world.title"),
            .count = m_data->cities().empty() ? std::string() : std::to_string(m_data->cities().size())}},
      .selected = m_page == Page::Today ? "today" : "world",
      .month = m_month,
      .today = today(),
      .day = m_day,
      .firstWeekday = localeFirstDayOfWeek(),
      .onPage = [this](const std::string& id) { id == "today" ? showDay(today()) : go(Page::World); },
      .onCalendar = [this](const std::string& name) { m_data->setHidden(name, !m_data->hidden(name)); },
      .onCalendarMenu = [this](const std::string& name, float x, float y) { openCalendarMenu(name, x, y); },
      .onDay = [this](local_days day) { showDay(day); },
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
      failed(failure);
      return;
    }
    m_says = {.says = i18n::tr("time.added", "title", event.title, "when", whenText(event)), .undo = true};
    rebuild();
  });
}

void TimeWindow::undo() {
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

void TimeWindow::failed(const std::string& why) {
  kLog.warn("add an event: {}", why);
  if (m_window == nullptr) {
    return;
  }
  m_window->presentAlert(
      {.title = tr("add-failed"),
       .body = tr("add-failed-hint"),
       .buttons =
           {{.text = tr("ok"), .variant = ButtonVariant::Primary, .onClick = [this] { m_window->dismissSheet(); }}},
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

void TimeWindow::planEvent(Span hour) {
  // Lives as long as the sheet, whose nodes write to it.
  struct Draft {
    std::string title;
    Button* add = nullptr;
  };
  auto draft = std::make_shared<Draft>();
  const auto add = [this, draft, hour] {
    if (StringUtils::trim(draft->title).empty()) {
      return;
    }
    const QuickEvent event{
        .title = StringUtils::trim(draft->title),
        .start = localTime({}, hour.from),
        .end = localTime({}, hour.to),
        .rule = {}
    };
    DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, event] {
      m_window->dismissSheet();
      m_data->add(event, [this](const std::string& failure) {
        if (!failure.empty()) {
          failed(failure);
        }
      });
    });
  };
  m_window->presentSheet(
      [this, draft, hour, add](float s) {
        auto sheet = ui::column({.align = FlexAlign::Stretch, .width = Tokens::componentDialogWidth * s});
        sheet->addChild(sheetHead(tr("plan.title"), s));
        auto body = ui::column(
            {.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .paddingH = Tokens::componentDialogPadding * s}
        );
        Input* title = nullptr;
        body->addChild(
            ui::input(
                {.out = &title,
                 .value = draft->title,
                 .placeholder = tr("plan.name"),
                 .fontSize = Style::fontSizeBody * s,
                 .controlHeight = Style::controlHeight * s,
                 .onChange =
                     [draft](const std::string& text) {
                       draft->title = text;
                       draft->add->setEnabled(!StringUtils::trim(text).empty());
                     },
                 .onSubmit = [add](const std::string&) { add(); }}
            )
        );
        // The hour on everyone's clock.
        auto times = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
        const std::vector<City> all = m_data->everyone();
        for (std::size_t i = 0; i < all.size(); ++i) {
          auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
          auto name = time_parts::text(
              i == 0 ? tr("you") : whoOf(all[i]), {.weight = i == 0 ? FontWeight::SemiBold : FontWeight::Normal}, s
          );
          name->setFlexGrow(1.0F);
          row->addChild(std::move(name));
          row->addChild(
              time_parts::text(
                  range(all[i].zone, hour),
                  {.color = colorSpecFromRole(i == 0 ? ColorRole::Label1 : ColorRole::Label2)}, s
              )
          );
          times->addChild(std::move(row));
        }
        body->addChild(std::move(times));
        sheet->addChild(std::move(body));
        auto foot = sheetFoot(s);
        foot->addChild(ui::button({.text = tr("cancel"), .onClick = [this] {
                                     DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
                                       m_window->dismissSheet();
                                     });
                                   }}));
        foot->addChild(
            ui::button(
                {.out = &draft->add,
                 .text = tr("plan.add"),
                 .enabled = !StringUtils::trim(draft->title).empty(),
                 .variant = ButtonVariant::Primary,
                 .onClick = add}
            )
        );
        sheet->addChild(std::move(foot));
        DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, title] {
          if (m_window->hasSheet()) {
            m_window->input().setFocus(title->inputArea());
          }
        });
        return sheet;
      },
      [this] { m_window->dismissSheet(); }
  );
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
                     [this] {
                       DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] { m_window->dismissSheet(); });
                     }}
            )
        );
        sheet->addChild(std::move(body));
        auto foot = sheetFoot(s);
        foot->addChild(ui::button({.text = tr("cancel"), .onClick = [this] {
                                     DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
                                       m_window->dismissSheet();
                                     });
                                   }}));
        sheet->addChild(std::move(foot));
        DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, picker] {
          if (m_window->hasSheet()) {
            m_window->input().setFocus(picker->filterInputArea());
          }
        });
        return sheet;
      },
      [this] { m_window->dismissSheet(); }
  );
}

void TimeWindow::editCity(std::size_t index, City city) {
  auto draft = std::make_shared<City>(std::move(city));
  const bool home = index == 0;
  const bool added = index > m_data->cities().size();
  const auto save = [this, draft, index, home, added] {
    DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this, draft, index, home, added] {
      m_window->dismissSheet();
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
                          m_window->dismissSheet();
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
                                 DeferredCall::callLaterIfAlive(m_window->aliveToken(), [this] {
                                   m_window->dismissSheet();
                                 });
                               }}));
    foot->addChild(
        ui::button({.text = tr(added ? "city.add" : "done"), .variant = ButtonVariant::Primary, .onClick = save})
    );
    sheet->addChild(std::move(foot));
    return sheet;
  };
  if (m_window->hasSheet()) {
    m_window->replaceSheet(build, [this] { m_window->dismissSheet(); });
  } else {
    m_window->presentSheet(build, [this] { m_window->dismissSheet(); });
  }
}
