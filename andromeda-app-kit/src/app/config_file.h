#pragma once

#include "core/files/directory_watcher.h"
#include "core/signal.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

// An app's hand-editable settings file, $XDG_CONFIG_HOME/andromeda/<name>.toml: its text, a write that never
// stalls the UI thread, and a signal for edits made by anyone else. The schema stays with the owner of the text.
class ConfigFile {
public:
  // Reads the file and watches its folder; the watcher must outlive the file.
  ConfigFile(std::string name, DirectoryWatcher& watcher);
  ~ConfigFile();
  ConfigFile(const ConfigFile&) = delete;
  ConfigFile& operator=(const ConfigFile&) = delete;

  // The file as last read or written; empty when it is missing.
  [[nodiscard]] const std::string& text() const noexcept { return m_text; }
  [[nodiscard]] bool exists() const noexcept { return m_exists; }
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_path; }

  // text() is the new text at once; the file follows on the writer thread. Does not emit changed(). `done` runs on
  // the loop once the write ends, never without a home or after this object is gone.
  void write(std::string text, std::function<void(bool ok)> done = {});

  // Another writer changed the file (a hand edit, a second process): text() and exists() are already updated. Never
  // emitted for write(), nor while a write is still on its way: the last write settles the file.
  [[nodiscard]] Signal<>& changed() noexcept { return m_changed; }

private:
  void load();
  void onEvent(DirectoryWatcher::Event event, const std::string& name, const std::string& newName);

  std::filesystem::path m_path;
  DirectoryWatcher& m_watcher;
  DirectoryWatcher::WatchId m_watch = -1;
  std::string m_text;
  bool m_exists = false;
  int m_pendingWrites = 0; // writes not yet on disk; file events wait for the last one
  std::shared_ptr<char> m_alive = std::make_shared<char>();
  Signal<> m_changed;
};
