// The user's scripts as commands: what a header says, which files count, and real scripts run with their text, their
// output copied or shown, and a failure told.
#include "core/process/process.h"
#include "i18n/i18n_service.h"
#include "launcher/script_provider.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;

TEST_MAIN(script_provider) {
  i18n::Service::instance().init("en");
  using Output = launcher::ScriptHeader::Output;
  auto header = launcher::scriptHeader("x.sh", "#!/bin/sh\n# @title  Add Note \n# @icon notes\n#@value What to note\n"
                                               "# @output copy\n# @confirm\n# @unknown x\necho '@title no'\n");
  TEST_CHECK(header.title == "Add Note" && header.glyph == "notes" && header.value == "What to note");
  TEST_CHECK(header.output == Output::Copy && header.confirm);
  header = launcher::scriptHeader("tidy-my_desk.py", "#!/usr/bin/env python3\n// @output notify\n-- @description Gone\n");
  TEST_CHECK(header.title == "Tidy my desk" && header.output == Output::Notify && header.description == "Gone");
  TEST_CHECK(launcher::scriptHeader("x", "").title == "X" && !launcher::scriptHeader("x", "").confirm);

  const fs::path dir = fs::temp_directory_path() / std::format("scripts-{}", getpid());
  fs::create_directories(dir / "folder");
  const auto write = [&dir](const char* name, const char* text, unsigned mode) {
    std::ofstream(dir / name) << text;
    fs::permissions(dir / name, static_cast<fs::perms>(mode));
  };
  write("note.sh", "#!/bin/sh\n# @title Add Note\n# @value What to note\n# @output copy\nprintf '%s|%s' \"$#\" \"$1\"\n", 0755);
  write("hello.sh", "#!/bin/sh\n# @output notify\necho Hello there\n", 0755);
  write("broken.sh", "#!/bin/sh\n# @confirm\necho no disk >&2\nexit 3\n", 0755);
  write("notes.txt", "not a script", 0644);
  write(".hidden", "#!/bin/sh\n", 0755);
  write("shared.sh", "#!/bin/sh\n", 0777); // anybody could write it

  std::vector<std::string> told;
  std::string copied;
  std::vector<fs::path> opened;
  ScriptProvider scripts(dir, {
      .run =
          [](std::vector<std::string> argv, std::function<void(ScriptProvider::Finished)> done) {
            const auto result = process::runSync(argv);
            done({.exitCode = result.exitCode, .out = result.out, .err = result.err});
            return true;
          },
      .notify = [&told](const std::string& title, const std::string& body, bool failed) {
        told.push_back(title + "|" + body + (failed ? "|failed" : ""));
      },
      .copy = [&copied](const std::string& text) { copied = text; },
      .open = [&opened](const fs::path& path) { opened.push_back(path); },
  });
  std::string asked;
  scripts.setQueryRequestedCallback([&asked](const std::string& text) { asked = text; });
  scripts.onLauncherOpened();
  TEST_CHECK(scripts.query("").size() == 3);

  // A script that takes text asks for it, then gets it as one argument, whatever is in it.
  auto rows = scripts.query("add");
  TEST_CHECK(rows.size() == 1 && rows[0].title == "Add Note" && rows[0].subtitle == "What to note");
  TEST_CHECK(!scripts.activate(rows[0]) && asked == "Add Note " && !scripts.resultById(rows[0].id).has_value());
  rows = scripts.query("add note buy milk; echo \"$USER\"");
  TEST_CHECK(rows.size() == 1 && rows[0].title == "Add Note: “buy milk; echo \"$USER\"”" && rows[0].score > 10'000.0);
  TEST_CHECK(scripts.activate(rows[0]) && copied == "1|buy milk; echo \"$USER\"");
  TEST_CHECK(told.size() == 1 && told[0].starts_with("Add Note: copied|"));
  TEST_CHECK(scripts.resultById(rows[0].id).has_value() && scripts.resultById(rows[0].id)->title == rows[0].title);

  rows = scripts.query("hello");
  TEST_CHECK(rows.size() == 1 && rows[0].id == "hello.sh" && scripts.resultById("hello.sh").has_value());
  TEST_CHECK(scripts.activate(rows[0]) && told.back() == "Hello|Hello there");

  rows = scripts.query("broken");
  TEST_CHECK(scripts.asksAgain(rows[0]) && !scripts.asksAgain(*scripts.resultById("hello.sh")));
  TEST_CHECK(scripts.activate(rows[0]) && told.back() == "“Broken” failed|no disk|failed");

  // A changed script reads anew at the next open, a script that is gone does not run.
  const LauncherResult hello = *scripts.resultById("hello.sh");
  write("hello.sh", "#!/bin/sh\n# @title Good Morning\n", 0755);
  fs::last_write_time(dir / "hello.sh", fs::file_time_type::clock::now() + std::chrono::seconds(2));
  scripts.onLauncherOpened();
  TEST_CHECK(scripts.query("good morning").size() == 1 && scripts.query("hello").empty());
  fs::rename(dir / "hello.sh", dir / "folder" / "hello.sh");
  TEST_CHECK(!scripts.activate(hello));
  scripts.onLauncherOpened();
  TEST_CHECK(scripts.query("good morning").empty() && !scripts.resultById("hello.sh").has_value());

  // Editing one and finding the folder.
  TEST_CHECK(scripts.runAction(scripts.query("add note x").front(), "edit") == LauncherActionOutcome::Close);
  TEST_CHECK(opened.back() == dir / "note.sh");
  rows = scripts.query("scripts folder");
  TEST_CHECK(rows.size() == 1 && scripts.activate(rows[0]) && opened.back() == dir);
  fs::remove_all(dir);
  return 0;
}
