#include "i18n/i18n_service.h"
#include "time_event.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>

using namespace std::chrono;
using namespace time_event;

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }
  std::int64_t at(local_seconds time) { return time_rules::instant({}, time); }
} // namespace

int main() {
  setenv("TZ", "Asia/Kathmandu", 1);
  tzset();
  i18n::Service::instance().init("en");
  i18n::Service::instance().addDomain("time", ANDROMEDA_TRANSLATIONS_DIR);
  const local_days day{2026y / December / 24};

  const auto draft = newDraft({.from = at(day + 13h), .to = at(day + 14h)}, false);
  check(draft->from == "13:00" && draft->to == "14:00", "the fields");
  check(!settle(*draft), "no name yet");
  draft->form.title = "Lunch";
  check(settle(*draft), "a name");
  // Through every state of the field while "15:30" is typed.
  for (const char* text : {"1", "15", "15:", "15:3", "15:30"}) {
    draft->to = text;
    (void)settle(*draft);
  }
  check(draft->form.start == day + 13h && draft->form.end == day + 15h + 30min, "a later end");
  draft->to = "1:00";
  check(settle(*draft) && draft->form.end == day + 25h, "past midnight");
  draft->to = "13:30";
  check(settle(*draft) && draft->form.end == day + 13h + 30min, "and back");
  draft->from = "soon";
  check(!settle(*draft), "no time");

  // An event of three days keeps them.
  const auto trip = newDraft({.from = at(day + 9h), .to = at(day + 48h + 17h)}, false);
  trip->form.title = "Trip";
  trip->from = "10:00";
  check(settle(*trip) && trip->form.start == day + 10h && trip->form.end == day + 48h + 17h, "three days");
  setAllDay(*trip, true);
  check(trip->form.start == day && trip->form.end == day + 72h, "all day covers its last day too");
  // One without a length stays so when only its name changes, and one of a whole day too.
  for (const auto length : {0h, 24h}) {
    const auto same = newDraft({.from = at(day + 9h), .to = at(day + 9h + length)}, false);
    same->form.title = "Bus";
    check(settle(*same) && same->form.end == day + 9h + length, "the length it had");
  }
  const auto night = newDraft({.from = at(day + 22h), .to = at(day + 25h)}, false);
  night->form.title = "Night";
  night->to = "2:00";
  check(settle(*night) && night->form.end == day + 26h, "a night");
  night->to = "23:00";
  check(settle(*night) && night->form.end == day + 23h, "an evening");

  check(repeatText("", day) == "Doesn't repeat", "once");
  check(repeatText("FREQ=WEEKLY", day) == "Every Thursday", "weekly");
  check(repeatText("FREQ=MONTHLY", day) == "Every month on day 24", "monthly");
  if (failures == 0) {
    std::puts("ok");
  }
  return failures == 0 ? 0 : 1;
}
