#include "alarm_form.h"

#include "i18n/i18n.h"
#include "quick_event.h"
#include "render/scene/accessible.h"
#include "time_parts.h"
#include "time_rules.h"
#include "time_words.h"
#include "tokens/dialog.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <ctime>
#include <format>
#include <iterator>
#include <utility>
#include <vector>

using time_words::tr;

namespace {

  // A row of the form: what it is, then its control at the end.
  std::unique_ptr<Flex> formRow(const std::string& name, float s) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::sizeControlL * s});
    auto label = time_parts::text(name, {}, s);
    label->setFlexGrow(1.0F);
    row->addChild(std::move(label));
    return row;
  }

  // Seven discs, black for the days it rings.
  std::unique_ptr<Flex> dayPicker(
      const std::shared_ptr<alarm_form::Draft>& draft, const alarm_form::Actions& actions, int firstWeekday, float s
  ) {
    auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween});
    const float side = Tokens::sizeControlL * s;
    for (int i = 0; i < 7; ++i) {
      const int day = (firstWeekday + i) % 7;
      const auto bit = static_cast<std::uint8_t>(1U << day);
      const bool on = (draft->form.days & bit) != 0;
      auto disc = ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .fill = on ? time_parts::ink() : colorSpecFromRole(ColorRole::Fill2),
           .radius = side / 2.0F,
           .width = side,
           .height = side}
      );
      disc->addChild(
          time_parts::text(
              tr(std::format("day-letter.{}", day)),
              {.weight = FontWeight::SemiBold,
               .color = on ? time_parts::onInk() : colorSpecFromRole(ColorRole::Label2)},
              s
          )
      );
      const std::string name = tr(std::format("day.{}", day));
      disc->setCover(
          time_parts::target(
              {.width = Tokens::sizeControlL,
               .height = Tokens::sizeControlL,
               .radius = Tokens::sizeControlL / 2.0F,
               .name = on ? i18n::tr("time.alarm.day-on", "day", name) : name,
               .tooltip = name,
               .onClick =
                   [draft, actions, bit] {
                     draft->form.days = static_cast<std::uint8_t>(draft->form.days ^ bit);
                     actions.redraw();
                   },
               .onHover = {}},
              s
          )
      );
      row->addChild(std::move(disc));
    }
    return row;
  }

} // namespace

namespace alarm_form {

  std::shared_ptr<Draft> draftOf(const TimeAlarm* alarm) {
    auto draft = std::make_shared<Draft>();
    if (alarm != nullptr) {
      draft->id = alarm->id;
      draft->form = *alarm;
      draft->before = *alarm;
      draft->form.on = true; // whoever changes an alarm wants it to ring
    }
    draft->time = std::format("{:02}:{:02}", draft->form.minute / 60, draft->form.minute % 60);
    return draft;
  }

  bool settle(Draft& draft) {
    const auto minute = readClock(draft.time);
    if (minute.has_value()) {
      draft.form.minute = *minute;
    }
    return minute.has_value();
  }

  std::unique_ptr<Flex> sheet(const std::shared_ptr<Draft>& draft, const Actions& actions, int firstWeekday, float s) {
    const float control = Tokens::sizeControlM * s;
    const float font = Tokens::typeBody.size * s;
    const float padding = Tokens::componentDialogPadding * s;
    auto sheet = ui::column({.align = FlexAlign::Stretch, .width = Tokens::componentDialogWidth * s});
    auto body = ui::column({.align = FlexAlign::Stretch});
    body->setPadding(0.0F, padding, 0.0F, padding);

    struct Parts {
      Input* time = nullptr;
      Label* rings = nullptr;
      Button* save = nullptr;
    };
    auto parts = std::make_shared<Parts>();
    const auto refresh = [draft, parts] {
      const bool good = settle(*draft);
      parts->save->setEnabled(good);
      parts->time->setInvalid(!good);
      const std::int64_t now = std::time(nullptr);
      const std::int64_t at = AlarmData::nextRing(draft->form.minute, draft->form.days, now);
      parts->rings->setText(
          !good ? tr("alarm.no-time")
              : at - now <= 24 * time_rules::kHour
              ? i18n::tr("time.alarm.rings-in", "length", time_words::length(at - now))
              : i18n::tr("time.alarm.rings-on", "day", time_words::weekdayOf(at))
      );
    };
    const auto save = [draft, actions] {
      if (settle(*draft)) {
        actions.save();
      }
    };

    auto name = ui::input(
        {.value = draft->form.name,
         .placeholder = tr("alarm.name"),
         .fontSize = Tokens::typeTitle2.size * s,
         .controlHeight = Tokens::sizeControlL * s,
         .horizontalPadding = 0.0F,
         .frameVisible = false,
         .fontWeight = FontWeight::SemiBold,
         .onChange = [draft](const std::string& text) { draft->form.name = text; },
         .onSubmit = [save](const std::string&) { save(); }}
    );
    name->inputArea()->setTabFocusKey("alarm.name");
    // The field keeps its text off its edge: the name stands in line with the rows under it.
    auto head = ui::column({.align = FlexAlign::Stretch});
    head->setPadding(padding, padding, 0.0F, padding - Tokens::spaceP2 * s);
    head->addChild(std::move(name));
    sheet->addChild(std::move(head));

    constexpr float kTimeSize = 44.0F;
    auto when = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center});
    when->setPadding(Tokens::spaceP12 * s, 0.0F, Tokens::spaceP16 * s, 0.0F);
    auto time = ui::input(
        {.out = &parts->time,
         .value = draft->time,
         .fontSize = kTimeSize * s,
         .controlHeight = 72.0F * s,
         .fontWeight = FontWeight::SemiBold,
         .textAlign = TextAlign::Center,
         .width = 184.0F * s,
         .onChange =
             [draft, refresh](const std::string& text) {
               draft->time = text;
               refresh();
             },
         .onSubmit = [save](const std::string&) { save(); }}
    );
    time->accessibleState().name = tr("alarm.time");
    time->inputArea()->setTabFocusKey("alarm.time");
    actions.built(*time);
    when->addChild(std::move(time));
    body->addChild(std::move(when));

    body->addChild(dayPicker(draft, actions, firstWeekday, s));
    auto days =
        ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .minHeight = Tokens::sizeControlL * s});
    days->addChild(
        time_parts::text(
            draft->form.days == 0 ? tr("alarm.once-hint") : time_words::daysText(draft->form.days, firstWeekday),
            {.color = colorSpecFromRole(ColorRole::Label2)}, s
        )
    );
    body->addChild(std::move(days));
    const auto add = [&](std::unique_ptr<Flex> row) {
      body->addChild(time_parts::line(s));
      body->addChild(std::move(row));
    };

    auto sound = formRow(tr("alarm.sound"), s);
    std::vector<std::string> names;
    for (const char* id : AlarmData::kSounds) {
      names.push_back(tr(std::string("alarm.sound-") + id));
    }
    const auto* const chosen = std::ranges::find(AlarmData::kSounds, draft->form.sound);
    sound->addChild(
        ui::button(
            {.glyph = std::string("player-play"),
             .glyphSize = Tokens::sizeSymbol * s,
             .controlHeight = control,
             .tooltip = tr("alarm.play"),
             .padding = 0.0F,
             .radius = control / 2.0F,
             .width = control,
             .height = control,
             .onClick = [draft, actions] { actions.play(draft->form.sound); },
             .configure = [](Button& button) { button.setTabStop(true); }}
        )
    );
    sound->addChild(
        ui::select(
            {.options = std::move(names),
             .selectedIndex = chosen == std::end(AlarmData::kSounds)
                 ? 0
                 : static_cast<std::size_t>(chosen - std::begin(AlarmData::kSounds)),
             .fontSize = font,
             .controlHeight = control,
             .onSelectionChanged = [draft, actions](std::size_t choice, std::string_view) {
               draft->form.sound = AlarmData::kSounds[choice];
               actions.play(draft->form.sound);
             }}
        )
    );
    add(std::move(sound));

    auto louder = formRow(tr("alarm.louder"), s);
    louder->addChild(
        ui::toggle(
            {.checkedImmediate = draft->form.louder,
             .scale = s,
             .onChange = [draft](bool on) { draft->form.louder = on; },
             .configure =
                 [](Toggle& toggle) {
                   toggle.accessibleState().name = tr("alarm.louder");
                   toggle.setColors(time_parts::inkToggle());
                 }}
        )
    );
    add(std::move(louder));

    std::vector<int> minutes{0, 5, 9, 10, 15, 20, 30};
    if (!std::ranges::contains(minutes, draft->form.snooze)) {
      minutes.insert(std::ranges::upper_bound(minutes, draft->form.snooze), draft->form.snooze);
    }
    std::vector<std::string> lengths;
    lengths.reserve(minutes.size());
    for (const int snooze : minutes) {
      lengths.push_back(snooze == 0 ? tr("alarm.no-snooze") : time_words::length(snooze * time_rules::kMinute));
    }
    const auto own = static_cast<std::size_t>(std::ranges::find(minutes, draft->form.snooze) - minutes.begin());
    auto snooze = formRow(tr("alarm.snooze"), s);
    snooze->addChild(
        ui::select(
            {.options = std::move(lengths),
             .selectedIndex = own,
             .fontSize = font,
             .controlHeight = control,
             .onSelectionChanged = [draft, minutes](std::size_t choice, std::string_view) {
               draft->form.snooze = minutes[choice];
             }}
        )
    );
    add(std::move(snooze));
    sheet->addChild(std::move(body));

    auto foot = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .padding = padding});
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
    if (draft->id.has_value()) {
      button(tr("form.delete"), ButtonVariant::Destructive, actions.remove, nullptr);
    }
    auto rings = time_parts::text({}, {.color = colorSpecFromRole(ColorRole::Label2)}, s);
    rings->setFlexGrow(1.0F);
    parts->rings = rings.get();
    foot->addChild(std::move(rings));
    button(tr("cancel"), ButtonVariant::Default, actions.cancel, nullptr);
    button(tr(draft->id.has_value() ? "form.save" : "form.add"), ButtonVariant::Primary, save, &parts->save);
    sheet->addChild(std::move(foot));
    refresh();
    return sheet;
  }

} // namespace alarm_form
