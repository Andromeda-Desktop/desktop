// A path typed into the search field: what counts as one, and what its folder lists.
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "launcher/files_provider.h"
#include "launcher/typed_path.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <thread>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  std::vector<std::string> names(const std::vector<launcher::FolderEntry>& entries) {
    std::vector<std::string> out;
    for (const auto& entry : entries) {
      out.push_back(entry.path.filename().string() + (entry.repo ? "*" : entry.folder ? "/" : ""));
    }
    return out;
  }
  std::vector<std::string> list(std::string_view text, std::size_t limit = 50) {
    const auto typed = launcher::typedPath(text);
    TEST_CHECK(typed.has_value());
    return names(launcher::folderEntries(*typed, limit));
  }
  using Names = std::vector<std::string>;
} // namespace

TEST_MAIN(typed_path) {
  i18n::Service::instance().init("en");
  const fs::path home = fs::temp_directory_path() / std::format("typed-path-{}", getpid()) / "home";
  fs::create_directories(home / "Documents/Reports");
  fs::create_directories(home / "Downloads");
  fs::create_directories(home / "shell/.git");
  fs::create_directories(home / ".config");
  std::ofstream(home / "Documents/Résumé.pdf") << "x";
  std::ofstream(home / "Documents/old report.txt") << "x";
  std::ofstream(home / "Documents/report") << "x";
  std::ofstream(home / "Documents/.hidden") << "x";
  setenv("HOME", home.c_str(), 1);

  const auto typed = launcher::typedPath("~/Documents/rep");
  TEST_CHECK(typed.has_value() && typed->folder == home / "Documents" && typed->last == "rep");
  TEST_CHECK(launcher::typedPath("~")->folder == home && launcher::typedPath("~/")->folder == home);
  TEST_CHECK(launcher::typedPath("~/Documents/..")->folder == home);
  TEST_CHECK(launcher::typedPath("/usr/")->folder == "/usr" && launcher::typedPath("//")->folder == "/");
  // The launcher's commands and other text are no paths.
  for (const char* text : {"", "/", "/usr", "/clip", "/calc 1/2", "/calc1/2", "~user", "report", "a/b", "1/2"}) {
    TEST_CHECK(!launcher::typedPath(text).has_value());
  }

  // The name typed in full, then folders, then files; names that only have it come last. No case, no accents.
  TEST_CHECK(list("~/Documents/report") == (Names{"report", "Reports/", "old report.txt"}));
  TEST_CHECK(list("~/documents-none/").empty());
  TEST_CHECK(list("~/Documents/RESUME") == Names{"Résumé.pdf"});
  // A folder with its slash: itself first, without what is hidden.
  TEST_CHECK(list("~/Documents/") == (Names{"Documents/", "Reports/", "old report.txt", "report", "Résumé.pdf"}));
  TEST_CHECK(list("~/Documents/", 2) == (Names{"Documents/", "Reports/"}));
  TEST_CHECK(list("~/Documents/.h") == Names{".hidden"});
  TEST_CHECK(list("~/sh") == Names{"shell*"});

  // The provider reads the folder off the main loop, then answers for that text.
  FilesProvider files(nullptr, nullptr, [](auto done) { done({}); });
  int changes = 0;
  std::string asked;
  files.setResultsChangedCallback([&] { ++changes; });
  files.setQueryRequestedCallback([&](const std::string& query) { asked = query; });
  TEST_CHECK(files.answersPlace("~/Documents/rep") && !files.answersPlace("rep"));
  (void)files.query("~/Documents/rep");
  TEST_CHECK(files.isLoading());
  for (int i = 0; i < 500 && changes == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }
  TEST_CHECK(!files.isLoading() && files.answeredQuery() == "~/Documents/rep");
  const auto rows = files.query("~/Documents/rep");
  TEST_CHECK(rows.size() == 3 && rows[0].title == "Reports" && rows[0].presentation == "folder");
  TEST_CHECK(rows[0].score > rows[1].score && rows[1].score > rows[2].score);
  // Look Inside writes the folder into the field; a file has none.
  TEST_CHECK(files.runAction(rows[1], "look-inside") == LauncherActionOutcome::Ignored && asked.empty());
  TEST_CHECK(files.runAction(rows[0], "look-inside") == LauncherActionOutcome::Stay && asked == "~/Documents/Reports/");
  TEST_CHECK(files.previewText(rows[1]).empty()); // found by name

  fs::remove_all(home.parent_path());
  return 0;
}
