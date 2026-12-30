#include "service_menus.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <iterator>
#include <optional>
#include <print>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;

TEST_MAIN(service_menus) {
  char tmpl[] = "/tmp/files-servicemenus-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_DATA_HOME", (root / "home").c_str(), 1);
  ::setenv("XDG_DATA_DIRS", (root / "system").c_str(), 1);
  const fs::path menus = root / "home" / "kio" / "servicemenus";
  fs::create_directories(menus);
  std::ofstream(menus / "m.desktop") << "[Desktop Entry]\nType=Service\nMimeType=all/all;\nActions=a\n\n"
                                        "[Desktop Action a]\nName=Run\nExec=true %F\n";
  std::ofstream(root / "item.txt") << "x";
  int failures = 0;
  if (!service_menus::forItems({root / "item.txt"}).empty()) {
    std::println(stderr, "service_menus_test: a user menu without the exec bit loads");
    ++failures;
  }
  fs::permissions(menus / "m.desktop", fs::perms::owner_exec, fs::perm_options::add);
  if (service_menus::forItems({root / "item.txt"}).size() != 1) {
    std::println(stderr, "service_menus_test: an executable user menu does not load");
    ++failures;
  }
  // Scripts: executable files by name, those in a folder in its submenu; run with the items and in the folder.
  const fs::path scripts = service_menus::scriptsFolder();
  fs::create_directories(scripts / "Pictures");
  const auto script = [](const fs::path& file, const char* text) {
    std::ofstream(file) << text;
    fs::permissions(file, fs::perms::owner_all);
  };
  script(scripts / "b.sh", "#!/bin/sh\nprintf '%s|' \"$PWD\" \"$@\" \"$NAUTILUS_SCRIPT_SELECTED_FILE_PATHS\" > \"$PWD/out\"; exit 3\n");
  script(scripts / "a.py", "#!/bin/sh\n");
  script(scripts / ".hidden", "#!/bin/sh\n");
  script(scripts / "Pictures" / "resize", "#!/bin/sh\n");
  std::ofstream(scripts / "readme.txt") << "not runnable";
  const auto found = service_menus::scripts();
  if (found.size() != 3 || found[0].name != "a" || found[1].name != "b" || found[2].name != "resize" || found[2].submenu != "Pictures") {
    std::println(stderr, "service_menus_test: scripts are not a, b, Pictures/resize");
    ++failures;
  } else {
    std::ofstream(root / "two words") << "x";
    std::optional<int> code;
    if (!service_menus::runScript(found[1], {root / "item.txt", root / "two words"}, root, [&](int c) { code = c; })) {
      std::println(stderr, "service_menus_test: a script did not start");
      ++failures;
    }
    for (int i = 0; i < 200 && !code.has_value(); ++i) {
      while (g_main_context_iteration(nullptr, FALSE) != FALSE) {
      }
      g_usleep(10'000);
    }
    std::ifstream in(root / "out");
    const std::string out{std::istreambuf_iterator<char>(in), {}};
    const std::string a = (root / "item.txt").string();
    const std::string b = (root / "two words").string();
    if (code != 3 || out != fs::canonical(root).string() + "|" + a + "|" + b + "|" + a + "\n" + b + "\n|") {
      std::println(stderr, "service_menus_test: a script got \"{}\" and ended with {}", out, code.value_or(-2));
      ++failures;
    }
  }
  fs::remove_all(root);
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
