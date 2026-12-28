#pragma once

#include "app/config_file.h"
#include "app/state_store.h"
#include "core/log.h"
#include "core/signal.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

struct SettingsFileError {
  std::string message;
  int line = 0; // 1-based; 0 when the error has no position
};

// An app's settings file and its live values. A hand edit applies as soon as the file is written; a bad file keeps
// the last good settings in use and reports the error.
template <typename Settings, typename Error = SettingsFileError> class SettingsFile {
public:
  struct Missing {};
  struct Loaded {};
  struct Invalid {
    Error error;
  };
  using State = std::variant<Missing, Loaded, Invalid>;
  using Parse = std::variant<Settings, Error> (*)(std::string_view text);
  // The file text for `settings`, keeping what `previous` holds beyond them.
  using Format = std::string (*)(const Settings& settings, std::string_view previous);

  // $XDG_CONFIG_HOME/andromeda/<name>.toml; the watcher must outlive this.
  SettingsFile(std::string name, DirectoryWatcher& watcher, Parse parse, Format format)
      : m_file(std::move(name), watcher), m_parse(parse), m_format(format) {
    load();
  }
  SettingsFile(const SettingsFile&) = delete;
  SettingsFile& operator=(const SettingsFile&) = delete;

  [[nodiscard]] const Settings& settings() const noexcept { return m_settings; }
  [[nodiscard]] const State& state() const noexcept { return m_state; }
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_file.path(); }

  // Writes the file at once; changed() listeners run before it returns.
  void update(const Settings& settings) {
    // A file with an error is the user's unfinished edit: the change holds until they fix it, never over it.
    if (std::holds_alternative<Invalid>(m_state)) {
      set(settings, std::move(m_state));
      return;
    }
    m_file.write(m_format(settings, m_file.text()));
    set(settings, Loaded{});
  }

  // Moves the choices an earlier version kept under `keys` of state.json: a missing file is written from `old` (empty
  // when no state holds any), and the keys leave the state only once a file is on disk.
  void adopt(StateStore& state, std::vector<std::string> keys, const std::optional<Settings>& old) {
    const auto drop = [&state, keys = std::move(keys)] {
      for (const std::string& key : keys) {
        state.erase(key);
      }
    };
    if (!std::holds_alternative<Missing>(m_state)) {
      drop();
      return;
    }
    if (!old) {
      return;
    }
    m_file.write(m_format(*old, {}), [this, drop, settings = *old](bool ok) {
      if (ok) {
        drop();
        return;
      }
      // The failed write reads back as a missing file; the values stay in use and in the state.
      replace(settings, Missing{});
    });
    set(*old, Loaded{});
  }

  // The settings or the file state changed, by update() or by another writer.
  [[nodiscard]] Signal<>& changed() noexcept { return m_changed; }
  // Another writer changed the file; carries the settings before it, so the owner applies only what differs.
  [[nodiscard]] Signal<const Settings&>& edited() noexcept { return m_edited; }

private:
  static constexpr Logger kLog{"settings"};

  void load() {
    if (!m_file.exists()) {
      replace(Settings{}, Missing{});
      return;
    }
    auto parsed = m_parse(m_file.text());
    if (auto* error = std::get_if<Error>(&parsed)) {
      kLog.warn("{}:{}: {}", m_file.path().string(), error->line, error->message);
      set(m_settings, Invalid{std::move(*error)});
      return;
    }
    replace(std::get<Settings>(std::move(parsed)), Loaded{});
  }

  void replace(Settings settings, State state) {
    const Settings before = m_settings;
    set(std::move(settings), std::move(state));
    m_edited.emit(before);
  }

  void set(Settings settings, State state) {
    m_settings = std::move(settings);
    m_state = std::move(state);
    m_changed.emit();
  }

  ConfigFile m_file;
  Parse m_parse;
  Format m_format;
  Settings m_settings;
  State m_state;
  Signal<> m_changed;
  Signal<const Settings&> m_edited;
  Signal<>::ScopedConnection m_fileChanged = m_file.changed().connect([this] { load(); });
};
