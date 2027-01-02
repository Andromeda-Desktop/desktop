#include "shell/settings/idle_times.h"
#include "tests/test_main.h"

#include <algorithm>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

  using settings::idle_times::Away;
  using settings::idle_times::away;
  using settings::idle_times::customRuleCount;
  using settings::idle_times::dims;
  using settings::idle_times::Kind;
  using settings::idle_times::LockRules;
  using settings::idle_times::read;
  using settings::idle_times::setDim;
  using settings::idle_times::Source;
  using settings::idle_times::write;
  using Rules = std::vector<IdleBehavior>;

  bool ok = true;

  void expect(bool condition, std::string_view message) {
    if (!condition) {
      std::println(stderr, "idle_times_test: {}", message);
      ok = false;
    }
  }

  IdleBehavior rule(std::string name, std::string action, double seconds, std::string power = "any") {
    return IdleBehavior{
        .name = std::move(name),
        .timeoutSeconds = seconds,
        .action = std::move(action),
        .command = "",
        .resumeCommand = "",
        .power = std::move(power),
    };
  }

  const IdleBehavior* find(const Rules& rules, std::string_view name) {
    const auto it = std::ranges::find(rules, name, &IdleBehavior::name);
    return it == rules.end() ? nullptr : &*it;
  }

} // namespace

TEST_MAIN(idle_times) {
  Rules defaults = defaultIdleBehaviors();
  IdleBehavior command = rule("backup", "command", 60.0);
  command.command = "backup.sh";
  defaults.push_back(command);

  expect(read(defaults, Kind::ScreenOff, Source::Battery) == 180.0, "default screen off on battery");
  expect(read(defaults, Kind::ScreenOff, Source::Ac) == 600.0, "default screen off plugged in");
  expect(
      std::ranges::all_of(
          defaults, [](const auto& item) { return item.action != "screen_off" || item.lockedTimeoutSeconds == 30.0; }
      ),
      "a locked session turns the screen off after 30 s"
  );
  expect(read(defaults, Kind::Sleep, Source::Battery) == 900.0, "default sleep on battery");
  expect(read(defaults, Kind::Sleep, Source::Ac) == 0.0, "default sleep plugged in is never");
  expect(read(defaults, Kind::Lock, Source::Ac) == 0.0, "the disabled default lock reads never");
  expect(dims(defaults, true) && !dims(defaults, false), "the default dims on battery only");

  for (const Kind kind : {Kind::ScreenOff, Kind::Sleep, Kind::Lock, Kind::Dim}) {
    for (const Source source : {Source::Battery, Source::Ac, Source::Both}) {
      for (const double seconds : {0.0, 60.0, 300.0, 7200.0}) {
        const Rules next = write(defaults, kind, source, seconds);
        if (source != Source::Ac) {
          expect(read(next, kind, Source::Battery) == seconds, "battery reads back what was written");
        }
        if (source != Source::Battery) {
          expect(read(next, kind, Source::Ac) == seconds, "plugged in reads back what was written");
        }
        if (source != Source::Both) {
          const Source other = source == Source::Battery ? Source::Ac : Source::Battery;
          expect(read(next, kind, other) == read(defaults, kind, other), "the other source keeps its time");
        }
        for (const Kind untouched : {Kind::ScreenOff, Kind::Sleep, Kind::Lock, Kind::Dim}) {
          if (untouched != kind) {
            expect(
                read(next, untouched, Source::Battery) == read(defaults, untouched, Source::Battery)
                    && read(next, untouched, Source::Ac) == read(defaults, untouched, Source::Ac),
                "the other times stay"
            );
          }
        }
        expect(find(next, "backup") != nullptr && *find(next, "backup") == command, "command rules stay as they are");
        expect(next.size() >= defaults.size(), "no rule is dropped");
      }
    }
  }

  Rules any{rule("screen", "screen_off", 300.0)};
  any.front().lockedTimeoutSeconds = 30.0;
  const Rules split = write(any, Kind::ScreenOff, Source::Ac, 600.0);
  expect(split.size() == 2, "changing one source splits an any-power rule");
  expect(read(split, Kind::ScreenOff, Source::Battery) == 300.0, "the split keeps the other source");
  expect(
      split.size() == 2 && split[0].name != split[1].name && split[1].lockedTimeoutSeconds == 30.0,
      "the split rules have their own names and keep their fields"
  );
  expect(write(any, Kind::ScreenOff, Source::Ac, 300.0) == any, "writing the time in effect changes nothing");
  expect(write(any, Kind::ScreenOff, Source::Both, 600.0).size() == 1, "a time for both sources does not split");

  const Rules never = write(any, Kind::ScreenOff, Source::Both, 0.0);
  expect(
      never.size() == 1 && !never[0].enabled && never[0].timeoutSeconds == 300.0
          && never[0].lockedTimeoutSeconds == 30.0,
      "never switches the rule off and keeps it"
  );

  const Rules hibernate{rule("deep", "hibernate", 1800.0)};
  const Rules longer = write(hibernate, Kind::Sleep, Source::Both, 3600.0);
  expect(read(hibernate, Kind::Sleep, Source::Ac) == 1800.0, "hibernate counts as sleep");
  expect(longer.size() == 1 && longer[0].action == "hibernate", "hibernate keeps its action");

  const Rules twice{rule("late", "screen_off", 600.0, "ac"), rule("soon", "screen_off", 120.0, "ac")};
  expect(read(twice, Kind::ScreenOff, Source::Ac) == 120.0, "the earliest rule is in effect");
  const Rules later = write(twice, Kind::ScreenOff, Source::Ac, 900.0);
  expect(read(later, Kind::ScreenOff, Source::Ac) == 900.0, "no earlier duplicate stays on");

  const Rules added = write(Rules{}, Kind::Sleep, Source::Battery, 900.0);
  expect(
      added.size() == 1 && added[0].action == "lock_and_suspend" && added[0].power == "battery",
      "a new sleep rule locks and suspends"
  );

  const Rules undimmed = setDim(defaults, false, true);
  expect(!dims(undimmed, true), "dimming turns off");
  const Rules redimmed = setDim(undimmed, true, true);
  expect(redimmed == defaults, "turning dimming on again restores the stored rule");
  const Rules desktop = setDim(defaults, true, false);
  expect(dims(desktop, false) && read(desktop, Kind::Dim, Source::Battery) == 120.0, "a desktop gets its own dim rule");

  const LockRules locks{.afterScreenOff = true, .beforeSleep = true};
  const Away battery = away(defaults, Source::Battery, locks);
  expect(
      battery.dim == 120.0 && battery.screenOff == 180.0 && battery.lock == 185.0 && battery.sleep == 900.0,
      "the default locks right after the screen goes dark"
  );
  const Away plugged = away(defaults, Source::Ac, locks);
  expect(
      plugged.dim == 0.0 && plugged.screenOff == 600.0 && plugged.lock == 605.0 && plugged.sleep == 0.0,
      "plugged in the default goes dark, locks and stays awake"
  );
  expect(away(defaults, Source::Battery, {}).lock == 900.0, "without the lock rules the default sleep still locks");
  expect(away(defaults, Source::Ac, {}).lock == 0.0, "nothing locks a session that never sleeps");
  const Rules lockFirst = write(defaults, Kind::Lock, Source::Both, 300.0);
  expect(away(lockFirst, Source::Ac, locks).screenOff == 330.0, "a locked session goes dark early");
  expect(
      away(lockFirst, Source::Ac, {.afterScreenOff = true, .saverSeconds = 240.0}).screenOff == 540.0,
      "the screensaver plays before a locked screen goes dark"
  );
  const Away asleep = away(write(defaults, Kind::Sleep, Source::Battery, 60.0), Source::Battery, locks);
  expect(
      asleep.sleep == 60.0 && asleep.lock == 60.0 && asleep.screenOff == 0.0 && asleep.dim == 0.0,
      "nothing follows the sleep"
  );

  expect(customRuleCount(defaults) == 1, "one command rule runs");
  expect(customRuleCount(defaultIdleBehaviors()) == 0, "the defaults have no command rule");

  return ok ? 0 : 1;
}
