#pragma once

#include "settings.h"
#include "ui/signal.h"
#include "ui/themes/theme_store.h"

#include <filesystem>
#include <memory>
#include <string>
#include <variant>

typedef struct _GFileMonitor GFileMonitor;

namespace term {

  namespace themes = desk::themes;

  // The shell when Settings::shell is empty: $SHELL, else the passwd entry, else /bin/sh.
  [[nodiscard]] std::string defaultShell();

  // The preferences file and its live state. A hand edit applies as soon as the file is written; a bad file keeps
  // the last good settings in use and reports the error.
  class SettingsStore {
  public:
    struct Missing {};
    struct Loaded {};
    struct Invalid {
      SettingsError error;
    };
    using FileState = std::variant<Missing, Loaded, Invalid>;

    // The watcher serves the theme packages; it must outlive the store.
    explicit SettingsStore(DirectoryWatcher& watcher);
    ~SettingsStore();
    SettingsStore(const SettingsStore&) = delete;
    SettingsStore& operator=(const SettingsStore&) = delete;

    [[nodiscard]] const Settings& settings() const noexcept { return m_settings; }
    [[nodiscard]] const FileState& fileState() const noexcept { return m_state; }
    // The shell setting, or defaultShell() when it is empty.
    [[nodiscard]] std::string shell() const { return m_settings.shell.empty() ? defaultShell() : m_settings.shell; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_path; }
    // Writes the file at once; listeners run before it returns.
    void update(const Settings& settings);
    [[nodiscard]] const desk::themes::ThemeStore& themes() const noexcept { return m_themes; }
    // Settings, the file state or an installed theme changed.
    [[nodiscard]] Signal<>& changed() noexcept { return m_changed; }

  private:
    void load();
    void set(Settings settings, FileState state);

    std::filesystem::path m_path;
    Settings m_settings;
    FileState m_state;
    std::string m_bytes; // the file as last read or written: an event with the same bytes changes nothing
    GFileMonitor* m_monitor = nullptr;
    int m_pendingWrites = 0; // writes not yet on disk; file events wait for the last one
    std::shared_ptr<char> m_alive = std::make_shared<char>();
    Signal<> m_changed;
    desk::themes::ThemeStore m_themes;
    Signal<>::ScopedConnection m_themesChanged = m_themes.changed().connect([this] { m_changed.emit(); });
  };

} // namespace term
