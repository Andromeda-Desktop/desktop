#include "settings_store.h"

#include <cstdlib>
#include <pwd.h>
#include <unistd.h>

namespace term {

  std::string defaultShell() {
    if (const char* shell = std::getenv("SHELL"); shell != nullptr && *shell != '\0') {
      return shell;
    }
    if (const passwd* pw = getpwuid(getuid()); pw != nullptr && pw->pw_shell != nullptr) {
      return pw->pw_shell;
    }
    return "/bin/sh";
  }

  SettingsStore::SettingsStore(DirectoryWatcher& watcher)
      : m_file("terminal", watcher, parseSettings, writeSettings), m_themes(watcher) {}

  SettingsStore::~SettingsStore() = default;

} // namespace term
