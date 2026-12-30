#include "time_event.h"

#include "i18n/i18n.h"
#include "quick_event.h"
#include "render/scene/accessible.h"
#include "time_parts.h"
#include "time_words.h"
#include "tokens/dialog.h"
#include "ui/builders.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

using namespace time_rules;
using namespace time_words;
using std::chrono::days;
using std::chrono::floor;
using std::chrono::local_days;
using std::chrono::local_seconds;
using std::chrono::minutes;

namespace {

  constexpr float kIcon = 24.0F;

  std::string clockOf(local_seconds time) { return std::format("{:%R}", time); }

  Span spanOf(const EventForm& form) { return {.from = instant({}, form.start), .to = instant({}, form.end)}; }

  std::unique_ptr<Flex> formRow(const std::string& symbol, float s) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::sizeControlL * s});
    auto cell = ui::row({.align = FlexAlign::Center, .width = kIcon * s});
    if (!symbol.empty()) {
      cell->addChild(
          ui::glyph(
              {.glyph = symbol, .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label2)}
          )
      );
    }
    row->addChild(std::move(cell));
    return row;
  }

  std::unique_ptr<Label> second(const std::string& text, float s) {
    return time_parts::text(text, {.color = colorSpecFromRole(ColorRole::Label2)}, s);
  }

  // The reminders that the form offers, in minutes; nullopt: the usual one.
  const std::vector<std::optional<std::vector<int>>>& reminders() {
    static const std::vector<std::optional<std::vector<int>>> kReminders{
        std::nullopt,         std::vector<int>{},   std::vector<int>{0},  std::vector<int>{5},
        std::vector<int>{10}, std::vector<int>{30}, std::vector<int>{60}, std::vector<int>{24 * 60}
    };
    return kReminders;
  }

  std::string reminderText(const std::optional<std::vector<int>>& leads) {
    if (!leads.has_value()) {
      return tr("form.reminder-usual");
    }
    if (leads->empty()) {
      return tr("form.reminder-none");
    }
    std::string text;
    for (const int lead : *leads) {
      text += text.empty() ? "" : ", ";
      text += lead == 0     ? tr("form.reminder-start")
          : lead == 24 * 60 ? tr("form.reminder-day")
                            : i18n::tr("time.form.reminder-before", "length", length(lead * kMinute));
    }
    return text;
  }

  constexpr std::array kRepeats{Repeat::Never, Repeat::Day, Repeat::Weekday, Repeat::Week, Repeat::Month, Repeat::Year};

} // namespace

namespace time_event {

  std::shared_ptr<Draft> newDraft(Span span, bool allDay) {
    auto draft = std::make_shared<Draft>();
    draft->form.allDay = allDay;
    setSpan(*draft, span);
    draft->before = draft->form;
    return draft;
  }

  std::shared_ptr<Draft> draftOf(const TimeEvent& event, EventForm form) {
    auto draft = std::make_shared<Draft>();
    draft->event = event;
    draft->before = form;
    draft->form = std::move(form);
    draft->scope = draft->series() ? Scope::This : Scope::All;
    setSpan(*draft, spanOf(draft->form));
    return draft;
  }

  std::shared_ptr<Draft> viewOf(const TimeEvent& event) {
    auto draft = draftOf(
        event,
        {.title = event.title,
         .location = event.location,
         .allDay = event.allDay,
         .start = localTime({}, event.span.from),
         .end = localTime({}, event.span.to)}
    );
    draft->editable = false;
    return draft;
  }

  void setSpan(Draft& draft, Span span) {
    draft.form.start = localTime({}, span.from);
    draft.form.end = localTime({}, span.to);
    draft.from = clockOf(draft.form.start);
    draft.to = clockOf(draft.form.end);
    const local_days first = floor<days>(draft.form.start);
    const local_days last = floor<days>(draft.form.end);
    const bool night = draft.form.end - last <= draft.form.start - first;
    draft.extraDays = std::max(0, static_cast<int>((last - first).count()) - (night ? 1 : 0));
    const std::chrono::year_month_day date{floor<days>(draft.form.start)};
    draft.month = date.year() / date.month();
  }

  void setAllDay(Draft& draft, bool all) {
    const local_days day = floor<days>(draft.form.start);
    draft.form.allDay = all;
    if (all) {
      // The day of its last minute counts whole.
      const local_days last = floor<days>(draft.form.end - std::chrono::seconds{1});
      draft.form.start = day;
      draft.form.end = std::max(last, day) + days{1};
      return;
    }
    // The hour it had, else nine.
    const int from = readClock(draft.from).value_or(0);
    const int hour = from == 0 ? 9 * 60 : from;
    setSpan(draft, {.from = instant({}, day + minutes{hour}), .to = instant({}, day + minutes{hour + 60})});
  }

  bool settle(Draft& draft) {
    EventForm& form = draft.form;
    if (!form.allDay) {
      const auto from = readClock(draft.from);
      const auto to = readClock(draft.to);
      if (!from.has_value() || !to.has_value()) {
        return false;
      }
      const local_days day = floor<days>(form.start);
      form.start = day + minutes{*from};
      // "22:00 to 1:00" ends on the next day, and so does "22:00 to 22:00" unless the event has no length.
      const bool moment = draft.before.start == draft.before.end;
      const bool nextDay = *to < *from || (*to == *from && !moment);
      form.end = day + days{draft.extraDays + (nextDay ? 1 : 0)} + minutes{*to};
    }
    return !StringUtils::trim(form.title).empty();
  }

  std::string repeatText(const std::string& rule, local_days day) {
    switch (repeatOf(rule, day)) {
    case Repeat::Never:
      return tr("form.repeat-never");
    case Repeat::Day:
      return tr("form.repeat-day");
    case Repeat::Weekday:
      return tr("form.repeat-weekday");
    case Repeat::Week:
      return i18n::tr(
          "time.form.repeat-week", "day", tr(std::format("day.{}", std::chrono::weekday{day}.c_encoding()))
      );
    case Repeat::Month:
      return i18n::tr("time.form.repeat-month", "day", static_cast<unsigned>(std::chrono::year_month_day{day}.day()));
    case Repeat::Year:
      return tr("form.repeat-year");
    case Repeat::Other:
      break;
    }
    return tr("form.repeat-other");
  }

  std::string clashText(const TimeData& data, const Draft& draft) {
    if (draft.form.allDay) {
      return {};
    }
    const Span span = spanOf(draft.form);
    for (const TimeEvent& event : data.events(span)) {
      const bool own = draft.event.has_value() && event.id == draft.event->id;
      if (!event.allDay && !own && event.span.from < span.to && event.span.to > span.from) {
        return i18n::tr("time.form.clash", "event", event.title);
      }
    }
    return tr("form.free");
  }

  std::unique_ptr<Flex>
  sheet(const std::shared_ptr<Draft>& draft, const TimeData& data, const Actions& actions, int firstWeekday, float s) {
    const bool editable = draft->editable;
    const float control = Tokens::sizeControlM * s;
    const float font = Tokens::typeBody.size * s;
    auto sheet = ui::column({.align = FlexAlign::Stretch, .width = Tokens::componentDialogWidth * s});
    auto body = ui::column({.align = FlexAlign::Stretch, .paddingH = Tokens::componentDialogPadding * s});
    body->setPadding(
        Tokens::spaceP12 * s, Tokens::componentDialogPadding * s, 0.0F, Tokens::componentDialogPadding * s
    );

    // What a change of the time changes in the form without building it again.
    struct Parts {
      Label* clash = nullptr;
      std::vector<std::pair<Label*, City>> clocks;
      Button* save = nullptr;
      Input* from = nullptr;
      Input* to = nullptr;
    };
    auto parts = std::make_shared<Parts>();
    const auto refresh = [draft, parts, &data] {
      const bool good = settle(*draft);
      if (parts->save != nullptr) {
        parts->save->setEnabled(good);
      }
      if (parts->from != nullptr) {
        parts->from->setInvalid(!readClock(draft->from).has_value());
        parts->to->setInvalid(!readClock(draft->to).has_value());
      }
      if (parts->clash != nullptr) {
        parts->clash->setText(clashText(data, *draft));
      }
      for (const auto& [label, city] : parts->clocks) {
        label->setText(range(city.zone, spanOf(draft->form)));
      }
    };
    const auto save = [draft, actions] {
      if (settle(*draft)) {
        actions.save();
      }
    };

    if (editable) {
      auto name = ui::input(
          {.value = draft->form.title,
           .placeholder = tr("form.title"),
           .fontSize = Tokens::typeTitle2.size * s,
           .controlHeight = Tokens::sizeControlL * s,
           .horizontalPadding = 0.0F,
           .frameVisible = false,
           .fontWeight = FontWeight::SemiBold,
           .onChange =
               [draft, refresh](const std::string& text) {
                 draft->form.title = text;
                 refresh();
               },
           .onSubmit = [save](const std::string&) { save(); }}
      );
      name->inputArea()->setTabFocusKey("event.title");
      actions.built(*name);
      body->addChild(std::move(name));
    } else {
      auto name = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlL * s});
      name->addChild(
          time_parts::text(
              draft->form.title, {.size = Tokens::typeTitle2.size, .weight = FontWeight::SemiBold, .lines = 2}, s
          )
      );
      body->addChild(std::move(name));
    }
    const auto add = [&](std::unique_ptr<Flex> row) {
      body->addChild(time_parts::line(s));
      body->addChild(std::move(row));
    };

    // When
    const local_days day = floor<days>(draft->form.start);
    const auto length = std::max<std::int64_t>((floor<days>(draft->form.end) - day).count(), 1);
    auto when = formRow("clock", s);
    if (!editable) {
      std::string text = dayTitle(day);
      if (draft->form.allDay) {
        text = length > 1 ? i18n::tr("time.range", "from", text, "to", dayTitle(day + days{length - 1})) : text;
      } else {
        text = i18n::tr("time.day-at", "day", text, "time", range({}, spanOf(draft->form)));
      }
      when->addChild(time_parts::text(text, {.lines = 2}, s));
      add(std::move(when));
    } else {
      when->addChild(
          ui::button(
              {.text = dayAndDate(day),
               .controlHeight = control,
               .selected = draft->picking,
               .tooltip = tr("form.day"),
               .paddingH = Tokens::spaceP12 * s,
               .onClick =
                   [draft, actions] {
                     draft->picking = !draft->picking;
                     actions.redraw();
                   },
               .configure = [](Button& button) { button.setTabStop(true); }}
          )
      );
      if (draft->form.allDay) {
        when->addChild(
            ui::stepper(
                {.minValue = 1,
                 .maxValue = 60,
                 .value = static_cast<int>(std::min<std::int64_t>(length, 60)),
                 .scale = s,
                 .valueSuffix = tr("form.days"),
                 .onValueChanged = [draft, day](int count) { draft->form.end = day + days{count}; }}
            )
        );
      } else {
        const auto time = [&](std::string Draft::* value, Input** out, const char* label) {
          auto field = ui::input(
              {.out = out,
               .value = draft.get()->*value,
               .fontSize = font,
               .controlHeight = control,
               .textAlign = TextAlign::Center,
               .width = 72.0F * s,
               .onChange =
                   [draft, value, refresh](const std::string& text) {
                     draft.get()->*value = text;
                     refresh();
                   },
               .onSubmit = [save](const std::string&) { save(); }}
          );
          field->accessibleState().name = tr(label);
          field->inputArea()->setTabFocusKey(std::string("event.") + label);
          when->addChild(std::move(field));
        };
        time(&Draft::from, &parts->from, "form.from");
        when->addChild(second(tr("form.to"), s));
        time(&Draft::to, &parts->to, "form.until");
      }
      when->addChild(ui::spacer());
      when->addChild(second(tr("all-day"), s));
      when->addChild(
          ui::toggle(
              {.checkedImmediate = draft->form.allDay,
               .scale = s,
               .onChange =
                   [draft, actions](bool all) {
                     setAllDay(*draft, all);
                     actions.redraw();
                   },
               .configure = [](Toggle& toggle) { toggle.setColors(time_parts::inkToggle()); }}
          )
      );
      add(std::move(when));
      if (draft->picking) {
        auto pad = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center});
        pad->setPadding(0.0F, 0.0F, Tokens::spaceP12 * s, 0.0F);
        pad->addChild(
            time_parts::smallMonth(
                {.month = draft->month,
                 .today = dayOf({}, std::time(nullptr)),
                 .day = day,
                 .firstWeekday = firstWeekday,
                 .cell = 36.0F,
                 .onDay =
                     [draft, actions](local_days to) {
                       const auto by = to - floor<days>(draft->form.start);
                       draft->form.start += by;
                       draft->form.end += by;
                       draft->picking = false;
                       actions.redraw();
                     },
                 .onMonth =
                     [draft, actions](std::chrono::year_month month) {
                       draft->month = month;
                       actions.redraw();
                     }},
                s
            )
        );
        body->addChild(std::move(pad));
      }
    }

    // The same time where others are
    std::vector<City> places;
    if (draft->everyone) {
      places = data.cities();
    } else if (draft->event.has_value() && !draft->form.allDay) {
      if (const City* city = data.cityOf(*draft->event)) {
        places.push_back(*city);
      }
    }
    if (!places.empty() && !draft->form.allDay) {
      auto list = ui::column({.align = FlexAlign::Stretch});
      for (std::size_t i = 0; i < places.size(); ++i) {
        auto row = formRow(i == 0 ? "world" : "", s);
        if (places.size() > 1) {
          row->setMinHeight(Tokens::sizeControlS * s);
        }
        auto time = time_parts::text(range(places[i].zone, spanOf(draft->form)), {}, s);
        parts->clocks.emplace_back(time.get(), places[i]);
        row->addChild(std::move(time));
        row->addChild(second(
            places[i].who.empty() ? i18n::tr("time.form.in", "city", places[i].name)
                                  : i18n::tr("time.form.in-for", "city", places[i].name, "name", places[i].who),
            s
        ));
        list->addChild(std::move(row));
      }
      list->setPadding(places.size() > 1 ? Tokens::spaceP8 * s : 0.0F, 0.0F);
      add(std::move(list));
    }

    if (editable) {
      // How it repeats
      const Repeat own = repeatOf(draft->before.rule, floor<days>(draft->before.start));
      const Repeat now = draft->form.rule == draft->before.rule ? own : repeatOf(draft->form.rule, day);
      std::vector<std::string> names;
      std::vector<Repeat> values(kRepeats.begin(), kRepeats.end());
      if (own == Repeat::Other) {
        values.push_back(Repeat::Other);
      }
      names.reserve(values.size());
      for (const Repeat value : values) {
        names.push_back(value == Repeat::Other ? tr("form.repeat-other") : repeatText(ruleOf(value), day));
      }
      auto repeat = formRow("repeat", s);
      repeat->addChild(
          ui::select(
              {.options = std::move(names),
               .selectedIndex = static_cast<std::size_t>(std::ranges::find(values, now) - values.begin()),
               .fontSize = font,
               .controlHeight = control,
               .onSelectionChanged = [draft, values, own, actions](std::size_t choice, std::string_view) {
                 draft->form.rule = values[choice] == own ? draft->before.rule : ruleOf(values[choice]);
                 if (draft->form.rule != draft->before.rule && draft->scope == Scope::This) {
                   draft->scope = Scope::Later; // a rule is for more than one
                 }
                 actions.redraw();
               }}
          )
      );
      add(std::move(repeat));

      auto leads = reminders();
      auto at = std::ranges::find(leads, draft->form.reminders);
      if (at == leads.end()) {
        leads.push_back(draft->form.reminders);
        at = std::prev(leads.end());
      }
      const auto chosen = static_cast<std::size_t>(at - leads.begin());
      std::vector<std::string> texts;
      texts.reserve(leads.size());
      std::ranges::transform(leads, std::back_inserter(texts), reminderText);
      auto bell = formRow("bell", s);
      bell->addChild(
          ui::select(
              {.options = std::move(texts),
               .selectedIndex = chosen,
               .fontSize = font,
               .controlHeight = control,
               .onSelectionChanged = [draft, leads](std::size_t choice, std::string_view) {
                 draft->form.reminders = leads[choice];
               }}
          )
      );
      add(std::move(bell));
    }

    // Where, with the call's link
    const std::string url = draft->event.has_value() ? draft->event->url : std::string();
    if (editable || !draft->form.location.empty() || !url.empty()) {
      auto place = formRow(url.empty() || editable ? "map-pin" : "video", s);
      if (editable) {
        auto field = ui::input(
            {.value = draft->form.location,
             .placeholder = tr("form.place"),
             .fontSize = font,
             .controlHeight = control,
             .horizontalPadding = 0.0F,
             .frameVisible = false,
             .flexGrow = 1.0F,
             .onChange = [draft](const std::string& text) { draft->form.location = text; },
             .onSubmit = [save](const std::string&) { save(); }}
        );
        field->inputArea()->setTabFocusKey("event.place");
        place->addChild(std::move(field));
      } else {
        auto text = time_parts::text(draft->form.location.empty() ? tr("form.call") : draft->form.location, {}, s);
        text->setFlexGrow(1.0F);
        place->addChild(std::move(text));
      }
      if (!url.empty()) {
        place->addChild(
            ui::button(
                {.text = tr("join"),
                 .controlHeight = control,
                 .paddingH = Tokens::spaceP12 * s,
                 .onClick = [actions, url] { actions.open(url); },
                 .configure = [](Button& button) { button.setTabStop(true); }}
            )
        );
      }
      add(std::move(place));
    }

    // Which calendar
    std::vector<TimeCalendar> here;
    std::ranges::copy_if(data.calendars(), std::back_inserter(here), &TimeCalendar::here);
    const std::string own = draft->event.has_value() ? draft->event->calendar
        : here.empty()                               ? std::string()
                                                     : here.front().name;
    if (!own.empty()) {
      auto calendar = formRow(data.sign(own), s);
      if (!draft->event.has_value() && here.size() > 1) {
        std::vector<std::string> names;
        std::size_t chosen = 0;
        for (std::size_t i = 0; i < here.size(); ++i) {
          names.push_back(here[i].name);
          if (here[i].folder == draft->folder) {
            chosen = i;
          }
        }
        calendar->addChild(
            ui::select(
                {.options = std::move(names),
                 .selectedIndex = chosen,
                 .fontSize = font,
                 .controlHeight = control,
                 .onSelectionChanged = [draft, here](std::size_t choice, std::string_view) {
                   draft->folder = here[choice].folder;
                 }}
            )
        );
      } else {
        calendar->addChild(time_parts::text(own, {}, s));
        calendar->addChild(second(tr(editable ? "form.here" : "form.not-here"), s));
      }
      add(std::move(calendar));
    }

    // Which ones of a series
    if (editable && draft->series()) {
      body->addChild(time_parts::line(s));
      auto which = ui::column({.align = FlexAlign::Stretch, .paddingV = Tokens::spaceP8 * s});
      auto title = ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlM * s});
      title->addChild(time_parts::text(tr("form.which"), {.weight = FontWeight::SemiBold}, s));
      which->addChild(std::move(title));
      const bool newRule = draft->form.rule != draft->before.rule;
      for (const auto& [scope, name] :
           {std::pair{Scope::This, "form.only-this"}, {Scope::Later, "form.later"}, {Scope::All, "form.all"}}) {
        if (scope == Scope::This && newRule) {
          continue;
        }
        const auto choose = [draft, actions, scope = scope] {
          if (draft->scope != scope) {
            draft->scope = scope;
            actions.redraw();
          }
        };
        auto row = ui::row(
            {.align = FlexAlign::Center,
             .gap = Tokens::spaceP8 * s,
             .minHeight = Tokens::sizeControlM * s,
             .onClick = choose}
        );
        auto dot =
            ui::radioButton({.checked = draft->scope == scope, .scale = s, .onChange = [choose](bool) { choose(); }});
        dot->accessibleState().name = tr(name);
        row->addChild(std::move(dot));
        row->addChild(time_parts::text(tr(name), {}, s));
        which->addChild(std::move(row));
      }
      body->addChild(std::move(which));
    }
    sheet->addChild(std::move(body));

    auto foot = ui::row(
        {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .padding = Tokens::componentDialogPadding * s}
    );
    const auto button = [&](const std::string& text, ButtonVariant variant, std::function<void()> onClick,
                            Button** out) {
      foot->addChild(
          ui::button(
              {.out = out,
               .text = text,
               .controlHeight = control,
               .variant = variant,
               .paddingH = Tokens::spaceP16 * s,
               .radius = control / 2.0F,
               .onClick = std::move(onClick),
               .configure = [](Button& made) { made.setTabStop(true); }}
          )
      );
    };
    if (!editable) {
      foot->addChild(ui::spacer());
      button(tr("done"), ButtonVariant::Default, actions.cancel, nullptr);
      sheet->addChild(std::move(foot));
      return sheet;
    }
    if (draft->event.has_value()) {
      button(tr("form.delete"), ButtonVariant::Destructive, actions.remove, nullptr);
    }
    auto clash = second(clashText(data, *draft), s);
    clash->setFlexGrow(1.0F);
    parts->clash = clash.get();
    foot->addChild(std::move(clash));
    button(tr("cancel"), ButtonVariant::Default, actions.cancel, nullptr);
    button(tr(draft->event.has_value() ? "form.save" : "form.add"), ButtonVariant::Primary, save, &parts->save);
    sheet->addChild(std::move(foot));
    refresh();
    return sheet;
  }

} // namespace time_event
