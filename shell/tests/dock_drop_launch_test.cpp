#include "dock/dock_drop.h"
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <vector>

namespace {

  namespace fs = std::filesystem;
  using Record = std::vector<std::string>;

  struct Recorder {
    fs::path directory;
    fs::path program;

    Recorder() {
      char scratch[] = "/tmp/andromeda-dock-drop-XXXXXX";
      TEST_CHECK(mkdtemp(scratch) != nullptr);
      directory = scratch;
      program = directory / "capture";
      {
        std::ofstream out(program);
        out << R"SH(#!/bin/sh
kind=$1
shift
log=$(mktemp "$0.$kind.XXXXXX") || exit 1
printf '%s\000' "${XDG_ACTIVATION_TOKEN-}" "${DESKTOP_STARTUP_ID-}" "$@" > "$log" || exit 1
mv "$log" "$log.done"
)SH";
        TEST_CHECK(out.good());
      }
      TEST_CHECK(chmod(program.c_str(), 0700) == 0);
      TEST_CHECK(unsetenv("XDG_ACTIVATION_TOKEN") == 0);
      TEST_CHECK(unsetenv("DESKTOP_STARTUP_ID") == 0);
      const std::string offlineBus = "unix:path=" + (directory / "no-session-bus").string();
      TEST_CHECK(setenv("DBUS_SESSION_BUS_ADDRESS", offlineBus.c_str(), 1) == 0);
    }

    ~Recorder() { fs::remove_all(directory); }

    [[nodiscard]] std::string command(std::string_view tail) const {
      return program.string() + " " + std::string(tail);
    }

    [[nodiscard]] std::vector<Record> records(std::string_view kind) const {
      std::vector<Record> result;
      const std::string prefix = program.filename().string() + "." + std::string(kind) + ".";
      for (const auto& item : fs::directory_iterator(directory)) {
        if (!item.path().filename().string().starts_with(prefix) || item.path().extension() != ".done") {
          continue;
        }
        std::ifstream in(item.path(), std::ios::binary);
        Record record;
        for (std::string arg; std::getline(in, arg, '\0');) {
          record.push_back(std::move(arg));
        }
        result.push_back(std::move(record));
      }
      std::ranges::sort(result);
      return result;
    }

    void check(std::string_view kind, std::vector<Record> expected) const {
      using namespace std::chrono_literals;
      const auto deadline = std::chrono::steady_clock::now() + 5s;
      while (records(kind).size() < expected.size() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(10ms);
      }
      std::ranges::sort(expected);
      TEST_CHECK(records(kind) == expected);
    }
  };

} // namespace

TEST_MAIN(dock_drop_launch) {
  const Recorder fixture;
  const std::string dropped = "# comment\r\nfile:///first%20part\r\nhttps://example.invalid/path\r\nfile:///second\r\n";
  DesktopEntry entry;
  entry.id = "org.example.DockDropRecorder";
  // A file drop still uses Exec for a D-Bus-capable entry, including when there is no session bus.
  entry.dbusActivatable = true;
  desktop_entry_launch::LaunchOptions options;
  options.dbusAppId = entry.id;
  options.dbusActivatable = true;
  const auto drop = [&](std::string_view command, const std::string& uris, const std::string& token) {
    entry.exec = fixture.command(command);
    auto withToken = options;
    withToken.activationToken = token;
    return shell::dock::launchDropExecs(entry, shell::dock::execLines(entry.exec, uris), withToken);
  };

  TEST_CHECK(drop("per-file %f", dropped, "first-token") == 2);
  fixture.check("per-file", {{"first-token", "first-token", "/first part"}, {"", "", "/second"}});

  TEST_CHECK(drop("file-list %F", dropped, "batch-token") == 1);
  fixture.check("file-list", {{"batch-token", "batch-token", "/first part", "/second"}});

  TEST_CHECK(drop("per-uri %u", dropped, "") == 3);
  fixture.check(
      "per-uri", {{"", "", "file:///first%20part"}, {"", "", "https://example.invalid/path"}, {"", "", "file:///second"}}
  );

  TEST_CHECK(drop("uri-list %U", dropped, "next-token") == 1);
  fixture.check(
      "uri-list", {{"next-token", "next-token", "file:///first%20part", "https://example.invalid/path", "file:///second"}}
  );

  TEST_CHECK(drop("one %u", "https://example.invalid/only\n", "single-token") == 1);
  fixture.check("one", {{"single-token", "single-token", "https://example.invalid/only"}});

  TEST_CHECK(drop("no-local %f", "https://example.invalid/only\n", "unused-token") == 0);

  // An entry that hands the file to a shell: its name arrives as a name and is never read as a command.
  const std::string hostile = "file:///tmp/a%24%28touch%20" + (fixture.directory / "ran").string() + "%29.txt\n";
  const std::string name = "/tmp/a$(touch " + (fixture.directory / "ran").string() + ").txt";
  const auto shellDrop = [&](const std::string& exec) {
    entry.exec = exec;
    return shell::dock::launchDropExecs(entry, shell::dock::execLines(entry.exec, hostile), options);
  };
  options.activationToken.clear();
  TEST_CHECK(shellDrop("sh -c \"" + fixture.command("in-shell %f") + "\"") == 1);
  fixture.check("in-shell", {{"", "", name}});
  TEST_CHECK(shellDrop(fixture.command("argument \"--open=%f\"")) == 1);
  fixture.check("argument", {{"", "", "--open=" + name}});
  TEST_CHECK(shellDrop("sh -c \"" + fixture.command("quoted-in-shell '%f'") + "\"") == 1);
  fixture.check("quoted-in-shell", {{"", "", name}});
  TEST_CHECK(shellDrop("sh -c '" + fixture.command("single %f") + "'") == 1);
  fixture.check("single", {{"", "", name}});
  // In a shell's double quotes such a name is a command whatever is done to it: the entry does not start.
  TEST_CHECK(shellDrop("sh -c \"" + fixture.command("twice \\\\\"%f\\\\\"") + "\"") == 0);
  TEST_CHECK(shellDrop("sh -c '" + fixture.command("mixed \"of %f now\"") + "'") == 0);
  TEST_CHECK(shellDrop("sh -c \"echo $(" + fixture.command("nested %f") + ")\"") == 0);
  // An ordinary name with a space goes through each of them.
  const auto plainDrop = [&](const std::string& exec) {
    entry.exec = exec;
    const auto lines = shell::dock::execLines(entry.exec, "file:///tmp/My%20File.txt\n");
    return shell::dock::launchDropExecs(entry, lines, options);
  };
  TEST_CHECK(plainDrop("sh -c \"" + fixture.command("twice-plain \\\\\"%f\\\\\"") + "\"") == 1);
  fixture.check("twice-plain", {{"", "", "/tmp/My File.txt"}});
  TEST_CHECK(plainDrop("sh -c '" + fixture.command("mixed-plain \"%f\"") + "'") == 1);
  fixture.check("mixed-plain", {{"", "", "/tmp/My File.txt"}});
  TEST_CHECK(!std::filesystem::exists(fixture.directory / "ran"));

  options.activationToken = "after-rejected";
  const std::vector<std::string> notPrepared{
      " ", fixture.command("preparation first"), fixture.command("preparation second")
  };
  TEST_CHECK(shell::dock::launchDropExecs(entry, notPrepared, options) == 2);
  fixture.check("preparation", {{"after-rejected", "after-rejected", "first"}, {"", "", "second"}});

  // The first launch is accepted by the worker but exec then fails. It cannot promise the token was unused.
  options.activationToken = "dont-transfer";
  const std::vector<std::string> execFails{
      (fixture.directory / "does-not-exist").string(), fixture.command("exec-failure second")
  };
  TEST_CHECK(shell::dock::launchDropExecs(entry, execFails, options) == 2);
  fixture.check("exec-failure", {{"", "", "second"}});
  return 0;
}
