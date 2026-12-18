#include "settings_store.h"

#include "core/log.h"

#include <cstdlib>
#include <pwd.h>
#include <unistd.h>

namespace term {

  namespace {

    constexpr Logger kLog("settings");

  } // namespace

  std::string defaultShell() {
    if (const char* shell = std::getenv("SHELL"); shell != nullptr && *shell != '\0') {
      return shell;
    }
    if (const passwd* pw = getpwuid(getuid()); pw != nullptr && pw->pw_shell != nullptr) {
      return pw->pw_shell;
    }
    return "/bin/sh";
  }

  SettingsStore::SettingsStore(DirectoryWatcher& watcher) : m_file("terminal", watcher), m_themes(watcher) { load(); }

  SettingsStore::~SettingsStore() = default;

  void SettingsStore::load() {
    if (!m_file.exists()) {
      set(Settings{}, Missing{});
      return;
    }
    auto parsed = parseSettings(m_file.text());
    if (auto* error = std::get_if<SettingsError>(&parsed)) {
      kLog.warn("{}:{}: {}", m_file.path().string(), error->line, error->message);
      set(m_settings, Invalid{std::move(*error)});
      return;
    }
    set(std::get<Settings>(std::move(parsed)), Loaded{});
  }

  void SettingsStore::update(const Settings& settings) {
    // A file with an error is the user's unfinished edit: the change holds until they fix it, never over it.
    if (std::holds_alternative<Invalid>(m_state)) {
      set(settings, std::move(m_state));
      return;
    }
    m_file.write(writeSettings(settings, m_file.text()));
    set(settings, Loaded{});
  }

  void SettingsStore::set(Settings settings, FileState state) {
    m_settings = std::move(settings);
    m_state = std::move(state);
    m_changed.emit();
  }

} // namespace term
