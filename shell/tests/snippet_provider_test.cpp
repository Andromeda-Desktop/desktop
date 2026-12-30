// Snippets as launcher results, over a real folder: which rows a text gets, what each puts on the clipboard, saving and
// replacing one, and files that are none.
#include "i18n/i18n_service.h"
#include "launcher/snippet_provider.h"
#include "protocols/async_file_writer.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <unistd.h>

namespace fs = std::filesystem;

TEST_MAIN(snippet_provider) {
  i18n::Service::instance().init("en");

  // The placeholders, once each and only these.
  const launcher::SnippetValues values{.date = "25/12/2026", .time = "09:30", .clipboard = "{date} {x}"};
  TEST_CHECK(
      launcher::fillSnippet("On {date} at {time}: {clipboard}.", values) == "On 25/12/2026 at 09:30: {date} {x}."
  );
  TEST_CHECK(launcher::fillSnippet("{ {name} {{time}} {date", values) == "{ {name} {09:30} {date");
  TEST_CHECK(launcher::fillSnippet("{clipboard}", {}) == "{clipboard}" && launcher::fillSnippet("", values).empty());

  TEST_CHECK(
      launcher::snippetName("  Office address ") == "Office address" && launcher::snippetName("ठेगाना") == "ठेगाना"
  );
  for (const char* bad : {"", " ", ".hidden", "../up", "a/b", "a\nb"}) {
    TEST_CHECK(launcher::snippetName(bad).empty());
  }
  TEST_CHECK(launcher::snippetName(std::string(200, 'x')).empty());

  const fs::path root = fs::temp_directory_path() / std::format("snippets-{}", getpid());
  const fs::path dir = root / "snippets";
  // The writer's answers come back here, as the main loop would run them.
  std::vector<std::function<void()>> answers;
  std::mutex answersLock;
  andromeda::setFileWriteDonePoster([&](std::function<void()> fn) {
    const std::scoped_lock lock(answersLock);
    answers.push_back(std::move(fn));
  });
  const auto settle = [&] {
    std::promise<void> last;
    andromeda::runFileOpAsync([&last] {
      last.set_value();
      return true;
    });
    last.get_future().wait(); // the answers of everything before it are in
    std::vector<std::function<void()>> ready;
    {
      const std::scoped_lock lock(answersLock);
      ready.swap(answers);
    }
    for (const auto& answer : ready) {
      answer();
    }
  };

  std::string copied;
  bool secret = false;
  std::string board = "Priya";
  std::vector<fs::path> opened;
  std::vector<fs::path> trashed;
  std::string told;
  SnippetProvider snippets(
      dir,
      {
          .copy =
              [&](const std::string& text, bool isSecret) {
                copied = board = text;
                secret = isSecret;
                return true;
              },
          .clipboard = [&board] { return std::optional(board); },
          .clock =
              [] { return launcher::SnippetValues{.date = "25/12/2026", .time = "09:30", .clipboard = std::nullopt}; },
          .open = [&opened](const fs::path& path) { opened.push_back(path); },
          .trash = [&trashed](const fs::path& path) { trashed.push_back(path); },
          .saved = [&told](const std::string& name, bool ok) { told = ok ? name : "not " + name; },
      }
  );
  snippets.setCustomPrefix("/snip");
  std::string asked;
  snippets.setQueryRequestedCallback([&asked](const std::string& text) { asked = text; });

  // Without a folder there is only the row that makes one.
  snippets.onLauncherOpened();
  auto rows = snippets.queryPrefixed("");
  TEST_CHECK(rows.size() == 1 && rows[0].title == "New Snippet" && snippets.query("address").empty());
  TEST_CHECK(!snippets.pastes(rows[0].id) && !snippets.activate(rows[0]) && asked == "/snip " && !fs::exists(dir));

  // Saved text is private and pastes as it was, its last line break included only once.
  TEST_CHECK(snippets.save("Address", "12 Lake Road\nPokhara\n"));
  TEST_CHECK(snippets.activate(*snippets.resultById("Address")) && copied == "12 Lake Road\nPokhara"); // at once
  settle();
  snippets.onLauncherOpened();
  TEST_CHECK(told == "Address" && snippets.pastes("Address"));
  const auto mode = [](const fs::path& path) { return fs::status(path).permissions(); };
  TEST_CHECK(mode(dir / "Address.txt") == static_cast<fs::perms>(0600) && mode(dir) == static_cast<fs::perms>(0700));
  rows = snippets.query("address");
  TEST_CHECK(
      rows.size() == 1 && rows[0].id == "Address" && rows[0].subtitle == "12 Lake Road" && rows[0].score > 10'000.0
  );
  TEST_CHECK(snippets.activate(rows[0]) && copied == "12 Lake Road\nPokhara");
  TEST_CHECK(snippets.query("addr").size() == 1 && snippets.query("addr")[0].score < 2000.0);
  // The words inside count only in the list of snippets.
  TEST_CHECK(snippets.query("pokhara").empty() && snippets.queryPrefixed("pokhara").front().id == "Address");

  // The same name in another case is the same snippet.
  TEST_CHECK(snippets.taken("address ") == "Address" && snippets.taken("addresses").empty());
  TEST_CHECK(snippets.save("address", "New house"));
  settle();
  TEST_CHECK(!fs::exists(dir / "address.txt") && std::ranges::distance(fs::directory_iterator(dir)) == 1);
  TEST_CHECK(snippets.activate(*snippets.resultById("Address")) && copied == "New house");
  TEST_CHECK(!snippets.save("empty", " \n") && !snippets.save("a/b", "x"));

  // The preview and the paste have the values of that moment.
  TEST_CHECK(snippets.save("Reply", "Hi {clipboard}, {date} at {time} works."));
  settle();
  const LauncherResult reply = *snippets.resultById("Reply");
  TEST_CHECK(snippets.previewText(reply) == "Hi [copied text], 25/12/2026 at 09:30 works.");
  TEST_CHECK(reply.subtitle == "Hi [copied text], 25/12/2026 at 09:30 works.");
  TEST_CHECK(
      snippets.previewText(snippets.queryPrefixed("").back()).contains("{clipboard} for the text you copied last")
  );
  board = "Maya";
  TEST_CHECK(snippets.activate(reply) && copied == "Hi Maya, 25/12/2026 at 09:30 works.");
  TEST_CHECK(secret); // a copied password would be in it: no clipboard history keeps it
  // What a snippet put on the clipboard is not what the user copied: neither its own text nor another one's.
  TEST_CHECK(snippets.activate(reply) && copied == "Hi Maya, 25/12/2026 at 09:30 works.");
  TEST_CHECK(snippets.activate(*snippets.resultById("Address")) && copied == "New house" && !secret);
  snippets.onLauncherOpened();
  TEST_CHECK(snippets.activate(reply) && copied == "Hi Maya, 25/12/2026 at 09:30 works.");
  board = "Ravi";
  snippets.onLauncherOpened();
  TEST_CHECK(snippets.activate(reply) && copied == "Hi Ravi, 25/12/2026 at 09:30 works.");
  board = "Maya";
  TEST_CHECK(snippets.activate(reply) && copied == "Hi Maya, 25/12/2026 at 09:30 works.");

  // The text copied last becomes one under a new name.
  rows = snippets.queryPrefixed("Boss");
  TEST_CHECK(
      rows.size() == 2 && rows[0].title == "Save Copied Text as “Boss”" && rows[1].title == "New Snippet “Boss”"
  );
  TEST_CHECK(!snippets.pastes(rows[0].id) && snippets.activate(rows[0]));
  settle();
  TEST_CHECK(told == "Boss" && snippets.activate(*snippets.resultById("Boss")) && copied == "Maya");
  fs::remove(dir / "Boss.txt");
  snippets.onLauncherOpened();
  TEST_CHECK(!snippets.resultById("Boss"));
  board.clear();

  // A new one opens in the editor, and counts once something is in it.
  rows = snippets.queryPrefixed("Thank you");
  TEST_CHECK(
      rows.size() == 1 && rows[0].title == "New Snippet “Thank you”"
      && rows[0].subtitle == "Write it in the text editor"
  );
  TEST_CHECK(snippets.activate(rows[0]) && opened.empty()); // opens once the file is there
  settle();
  TEST_CHECK(opened.size() == 1 && opened.back() == dir / "Thank you.txt" && fs::exists(opened.back()));
  TEST_CHECK(mode(opened.back()) == static_cast<fs::perms>(0600));
  snippets.onLauncherOpened();
  TEST_CHECK(snippets.query("thank you").empty());
  std::ofstream(dir / "Thank you.txt") << "Thank you for your time.\r\n";
  fs::last_write_time(dir / "Thank you.txt", fs::file_time_type::clock::now() + std::chrono::seconds(2));
  snippets.onLauncherOpened();
  TEST_CHECK(snippets.activate(snippets.query("thank you").front()) && copied == "Thank you for your time.");
  TEST_CHECK(snippets.queryPrefixed("thank you").size() == 1); // no second one of that name

  // A key runs what the file says now, also when the launcher has not looked since.
  std::ofstream(dir / "Reply.txt") << "Changed\n";
  TEST_CHECK(snippets.activate(reply) && copied == "Changed");

  // What is no snippet.
  std::ofstream(dir / "notes.md") << "x";
  std::ofstream(dir / ".hidden.txt") << "x";
  fs::create_directories(dir / "folder.txt");
  std::ofstream(dir / "huge.txt") << std::string(300 * 1024, 'x');
  snippets.onLauncherOpened();
  rows = snippets.queryPrefixed("");
  TEST_CHECK(rows.size() == 4 && rows.back().title == "New Snippet"); // Address, Reply, Thank you
  TEST_CHECK(!snippets.activate({.id = "../../etc/passwd"}));

  // What can be done with one.
  TEST_CHECK(snippets.runAction(reply, "edit") == LauncherActionOutcome::Close && opened.back() == dir / "Reply.txt");
  TEST_CHECK(snippets.runAction(reply, "copy") == LauncherActionOutcome::Close && copied == "Changed");
  TEST_CHECK(
      snippets.runAction(reply, "trash") == LauncherActionOutcome::Refresh && trashed.back() == dir / "Reply.txt"
  );
  TEST_CHECK(snippets.query("reply").empty());
  rows = snippets.query("snippets");
  TEST_CHECK(rows.size() == 1 && rows[0].title == "Open Snippets Folder" && snippets.activate(rows[0]));
  settle();
  TEST_CHECK(opened.back() == dir);

  // A folder that cannot be made is told, not lost in silence.
  std::ofstream(root / "blocked") << "x";
  SnippetProvider blocked(root / "blocked", {.saved = [&told](const std::string& name, bool ok) {
                            told = ok ? name : "not " + name;
                          }});
  TEST_CHECK(blocked.save("Home", "x"));
  settle();
  TEST_CHECK(told == "not Home");
  andromeda::setFileWriteDonePoster({});
  fs::remove_all(root);
  return 0;
}
