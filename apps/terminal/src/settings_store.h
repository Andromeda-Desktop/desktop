#pragma once

#include "app/settings_file.h"
#include "core/signal.h"
#include "settings.h"
#include "ui/themes/theme_store.h"

#include <filesystem>
#include <string>

namespace term {

  namespace themes = desk::themes;

  // The shell when Settings::shell is empty: $SHELL, else the passwd entry, else /bin/sh.
  [[nodiscard]] std::string defaultShell();

  // The preferences file (SettingsFile) and the installed themes.
  class SettingsStore {
    using File = SettingsFile<Settings, SettingsError>;

  public:
    using Missing = File::Missing;
    using Loaded = File::Loaded;
    using Invalid = File::Invalid;
    using FileState = File::State;

    // The watcher serves the settings file and the theme packages; it must outlive the store.
    explicit SettingsStore(DirectoryWatcher& watcher);
    ~SettingsStore();
    SettingsStore(const SettingsStore&) = delete;
    SettingsStore& operator=(const SettingsStore&) = delete;

    [[nodiscard]] const Settings& settings() const noexcept { return m_file.settings(); }
    [[nodiscard]] const FileState& fileState() const noexcept { return m_file.state(); }
    // The shell setting, or defaultShell() when it is empty.
    [[nodiscard]] std::string shell() const { return settings().shell.empty() ? defaultShell() : settings().shell; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_file.path(); }
    // Writes the file at once; listeners run before it returns.
    void update(const Settings& settings) { m_file.update(settings); }
    [[nodiscard]] const desk::themes::ThemeStore& themes() const noexcept { return m_themes; }
    // Settings, the file state or an installed theme changed.
    [[nodiscard]] Signal<>& changed() noexcept { return m_file.changed(); }

  private:
    File m_file;
    desk::themes::ThemeStore m_themes;
    Signal<>::ScopedConnection m_themesChanged = m_themes.changed().connect([this] { m_file.changed().emit(); });
  };

} // namespace term
