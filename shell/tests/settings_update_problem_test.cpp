#include "system/update_problem.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string_view>

namespace {

  using settings::UpdateProblem;

  bool is(UpdateProblem expected, std::string_view message, std::string_view name = "org.freedesktop.DBus.Error.Failed") {
    return settings::updateProblem(name, message) == expected;
  }

  // Calls that never reached a working service, and sign-ins that did not happen, are told apart by name.
  void testDbusNames() {
    TEST_CHECK(is(UpdateProblem::ServiceUnavailable, "The name is not activatable",
                  "org.freedesktop.DBus.Error.ServiceUnknown"));
    TEST_CHECK(is(UpdateProblem::ServiceUnavailable, "", "org.freedesktop.DBus.Error.NoReply"));
    TEST_CHECK(is(UpdateProblem::ServiceUnavailable, "exited with status 1",
                  "org.freedesktop.DBus.Error.Spawn.ChildExited"));
    TEST_CHECK(is(UpdateProblem::SignInCancelled, "The authorization prompt was dismissed.",
                  "org.freedesktop.PolicyKit1.Error.Cancelled"));
    TEST_CHECK(is(UpdateProblem::SignInCancelled, "not authorized: org.andromeda.update.upgrade",
                  "org.freedesktop.DBus.Error.AccessDenied"));
    TEST_CHECK(is(UpdateProblem::ServiceUnavailable, "the update service stopped", ""));
    // The store's own reasons, with whatever the tool said.
    TEST_CHECK(is(UpdateProblem::NoInternet, "", "network") && is(UpdateProblem::DiskFull, "the disk is full", "space"));
    TEST_CHECK(is(UpdateProblem::Other, "", "permissions") && is(UpdateProblem::Other, "", "other"));
  }

  // What pacman, libalpm, checkupdates and the helper print.
  void testMessages() {
    TEST_CHECK(is(UpdateProblem::NoInternet,
                  "sync databases: failed to retrieve some files: Could not resolve host: mirror.example.org"));
    TEST_CHECK(is(UpdateProblem::NoInternet, "https://archlinux.org/feeds/news/: io: failed to lookup address", ""));
    TEST_CHECK(is(UpdateProblem::ServerUnreachable, "checkupdates: ==> ERROR: Cannot fetch updates", ""));
    TEST_CHECK(is(UpdateProblem::ServerUnreachable, "commit: failed to retrieve some files"));
    TEST_CHECK(is(UpdateProblem::ServerUnreachable, "system: timed out", ""));
    TEST_CHECK(is(UpdateProblem::DiskFull, "prepare: not enough free disk space"));
    TEST_CHECK(is(UpdateProblem::DiskFull, "error: Partition / too full: 4096 blocks needed, 12 blocks free"));
    TEST_CHECK(is(UpdateProblem::Busy, "start transaction: unable to lock database"));
    TEST_CHECK(is(UpdateProblem::Busy, "an update already runs"));
    TEST_CHECK(is(UpdateProblem::BadSignature, "commit: invalid or corrupted package (PGP signature)"));
    TEST_CHECK(is(UpdateProblem::BadSignature, "error: mesa: signature from \"A\" is unknown trust"));
    TEST_CHECK(is(UpdateProblem::Other, "unmet dependencies: a needs b"));
    TEST_CHECK(is(UpdateProblem::Other, "", ""));
  }

} // namespace

TEST_MAIN(settings_update_problem) {
  testDbusNames();
  testMessages();
  return 0;
}
