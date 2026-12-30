// Settings > Problems lists only crashes of processes the desktop started, newest first.

#include "shell/settings/settings_content_problems.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>

namespace {

  std::string dump(const char* exe, const char* pid, const char* timeUs, const char* unit) {
    return std::string(R"({"COREDUMP_EXE":")") + exe + R"(","COREDUMP_PID":")" + pid + R"(","COREDUMP_TIMESTAMP":")"
        + timeUs + R"(","COREDUMP_USER_UNIT":")" + unit + "\"}\n";
  }

} // namespace

TEST_MAIN(crash_records) {
  const std::string journal = dump("/usr/bin/andromeda", "10", "1000", "andromeda.service")
      + dump("/home/u/src/desktop/compositor/build-debug/andromeda", "11", "4000", "foot-server.service")
      + dump("/usr/bin/andromeda", "12", "5000", "run-p22-i64.scope")
      + dump("/usr/lib/firefox/firefox", "13", "3000", "app-andromeda-1848-5.scope")
      + dump("/usr/bin/andromeda-shell", "14", "2000", "andromeda-shell.service");

  const auto records = settings::parseCrashRecords(journal);
  TEST_CHECK(records.size() == 3);
  TEST_CHECK(records[0].pid == 13);
  TEST_CHECK(records[1].pid == 14);
  TEST_CHECK(records[2].pid == 10);
  TEST_CHECK(records[0].exe == "/usr/lib/firefox/firefox");
  TEST_CHECK(records[0].timeUs == 3000);

  auto all = records;
  settings::addReportRecords(all, R"([
    {"component":"andromeda-shell","pid":14,"epoch":0,"signal":"SIGSEGV","file":"/c/a.txt"},
    {"component":"andromeda","pid":20,"epoch":3,"signal":"freeze","file":"/c/b.txt"},
    {"component":"andromeda","pid":20,"epoch":2,"signal":"power-off","file":"/c/c.txt"},
    {"component":"andromeda-files","pid":21,"epoch":1,"signal":"SIGABRT","file":""}])");
  // The shell's crash is known from its core dump; a dump without a report is the journal's to judge.
  TEST_CHECK(all.size() == 5);
  TEST_CHECK(all[0].pid == 20 && all[0].kind == settings::ProblemKind::Froze);
  TEST_CHECK(all[1].pid == 20 && all[1].kind == settings::ProblemKind::PowerOff);
  auto system = records;
  settings::addReportRecords(system, R"([
    {"component":"devcoredump","pid":0,"epoch":9,"signal":"devcoredump","file":"/c/d.txt"},
    {"component":"kernel","pid":0,"epoch":8,"signal":"kernel-crash","file":"/c/e.txt"}])");
  TEST_CHECK(system[0].kind == settings::ProblemKind::Froze && system[1].kind == settings::ProblemKind::PowerOff);
  settings::addReportRecords(all, "not json");
  TEST_CHECK(all.size() == 5);

  TEST_CHECK(settings::parseCrashRecords("").empty());
  TEST_CHECK(settings::parseCrashRecords("not json\n").empty());
  return 0;
}
