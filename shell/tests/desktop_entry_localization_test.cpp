#include "app_catalog/desktop_entry.h"
#include "i18n/i18n_service.h"
#include "launcher/app_provider.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tests/test_deferred.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  const DesktopEntry& findEntry(std::string_view id) {
    const auto& entries = desktopEntries();
    const auto match = std::ranges::find(entries, id, &DesktopEntry::id);
    TEST_CHECK(match != entries.end());
    return *match;
  }

  // A language change after the first load rescans on the SharedWorker; the old list stays until it lands.
  void switchLanguage(std::string_view language) {
    const std::uint64_t version = desktopEntriesVersion();
    setDesktopEntryLanguage(language);
    TEST_CHECK(runDeferredUntil([version] { return desktopEntriesVersion() > version; }));
  }

  const LauncherResult& findResult(const std::vector<LauncherResult>& results, std::string_view title) {
    const auto match = std::ranges::find(results, title, &LauncherResult::title);
    TEST_CHECK(match != results.end());
    return *match;
  }

} // namespace

TEST_MAIN(desktop_entry_localization) {
  namespace fs = std::filesystem;

  TEST_CHECK(argc == 2);
  setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1);
  unsetenv("LC_ALL");
  unsetenv("LC_MESSAGES");
  setenv("LANG", "zh_CN.UTF-8", 1);

  const fs::path root = fs::temp_directory_path() / ("andromeda-desktop-entry-locale-" + std::to_string(getpid()));
  const fs::path applications = root / "data/applications";
  fs::create_directories(applications);
  {
    std::ofstream entry(applications / "andromeda-locale-probe.desktop");
    entry
        << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Name=Disk Locale Probe\n"
        << "Name[en@shaw]=𐑛𐑦𐑕𐑒 Locale Probe\n"
        << "Name[ru]=Диски Locale Probe\n"
        << "Name[pt_BR]=Discos Locale Probe\n"
        << "Name[zh]=磁盘 Locale Probe\n"
        << "Name[zh_CN]=软件\n"
        << "GenericName=Storage Utility\n"
        << "GenericName[ru]=Дисковая утилита\n"
        << "Keywords=disk;storage;\n"
        << "Keywords[ru]=диск;хранилище;\n"
        << "Exec=andromeda-locale-probe\n"
        << "Actions=new-window;nameless;missing;\n"
        << "\n[Desktop Action new-window]\n"
        << "Name=New Window\n"
        << "Name[ru]=Новое окно\n"
        << "Exec=andromeda-locale-probe --new-window\n"
        << "\n[Desktop Action nameless]\n"
        << "Exec=andromeda-locale-probe --nameless\n";
  }

  setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  setenv("XDG_DATA_DIRS", (root / "empty").c_str(), 1);

  i18n::Service::instance().init();
  TEST_CHECK(i18n::Service::instance().language() == "zh-Hans");
  TEST_CHECK(i18n::Service::instance().requestedLanguage() == "zh-CN");
  setDesktopEntryLanguage(i18n::Service::instance().requestedLanguage());
  TEST_CHECK(findEntry("andromeda-locale-probe").name == "软件");

  switchLanguage("en");
  TEST_CHECK(findEntry("andromeda-locale-probe").name == "Disk Locale Probe");
  // Declared actions with a name and a command, in order; the nameless and missing ones drop out.
  const auto& actions = findEntry("andromeda-locale-probe").actions;
  TEST_CHECK(actions.size() == 1);
  TEST_CHECK(actions[0].id == "new-window" && actions[0].name == "New Window");
  TEST_CHECK(actions[0].exec == "andromeda-locale-probe --new-window");

  AppProvider provider(nullptr, nullptr, {});
  provider.initialize();
  const auto translatedSearch = provider.query("Диск");
  TEST_CHECK(findResult(translatedSearch, "Disk Locale Probe").id == (applications / "andromeda-locale-probe.desktop"));

  const std::uint64_t englishVersion = desktopEntriesVersion();
  switchLanguage("ru");
  const DesktopEntry& russian = findEntry("andromeda-locale-probe");
  TEST_CHECK(desktopEntriesVersion() > englishVersion);
  TEST_CHECK(russian.name == "Диски Locale Probe");
  TEST_CHECK(russian.genericName == "Дисковая утилита");
  TEST_CHECK(russian.keywords == "диск;хранилище;");
  TEST_CHECK(russian.actions.size() == 1 && russian.actions[0].name == "Новое окно");

  switchLanguage("pt-BR");
  TEST_CHECK(findEntry("andromeda-locale-probe").name == "Discos Locale Probe");

  fs::remove_all(root);
  return 0;
}
