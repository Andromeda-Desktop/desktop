#include "alarm_data.h"
#include "time_rules.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>

namespace {

  using std::chrono::days;
  using std::chrono::local_days;
  using std::chrono::minutes;
  using std::chrono::year;

  int failures = 0;

  void check(bool good, const char* what) {
    if (!good) {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  }

} // namespace

int main() {
  // The answer of the shell.
  const auto alarms = AlarmData::read(
      R"([{"id":3,"name":"Wake up","time":"06:30","days":["sun","mon","sat"],"on":true,"snooze":9,"louder":true,)"
      R"("sound":"bell","state":"snoozed","next":1000,"until":1540},)"
      R"({"id":4,"name":"","time":"22:05","days":[],"on":false,"snooze":0,"louder":false,"sound":"alarm","state":"waiting"}])"
  );
  check(alarms.size() == 2, "two alarms");
  const TimeAlarm& wake = alarms.front();
  check(wake.id == 3 && wake.name == "Wake up" && wake.minute == 390 && wake.days == 0x43, "its time and days");
  check(wake.on && wake.snooze == 9 && wake.louder && wake.sound == "bell", "its settings");
  check(wake.state == TimeAlarm::State::Snoozed && wake.next == 1000 && wake.until == 1540, "its state");
  check(alarms.back().minute == 22 * 60 + 5 && alarms.back().days == 0 && alarms.back().next == 0, "one that is off");
  bool refused = false;
  try {
    (void)AlarmData::read(R"([{"id":1,"time":"soon","days":[]}])");
  } catch (const std::exception&) {
    refused = true;
  }
  check(refused, "a time that is none");

  // Thursday, 14:20.
  const local_days thursday{year{2026} / 12 / 24};
  const auto at = [](local_days day, int minute) { return time_rules::instant({}, day + minutes{minute}); };
  const std::int64_t now = at(thursday, 14 * 60 + 20);
  check(AlarmData::nextRing(18 * 60, 0, now) == at(thursday, 18 * 60), "once, later today");
  check(AlarmData::nextRing(390, 0, now) == at(thursday + days{1}, 390), "once, tomorrow");
  check(AlarmData::nextRing(390, 0x40, now) == at(thursday + days{2}, 390), "on Saturday");
  check(AlarmData::nextRing(390, 0x10, now) == at(thursday + days{7}, 390), "on Thursday, but it is past");
  check(AlarmData::nextRing(14 * 60 + 20, 0, now) == at(thursday + days{1}, 14 * 60 + 20), "this very minute");

  if (failures == 0) {
    std::puts("ok");
  }
  return failures == 0 ? 0 : 1;
}
