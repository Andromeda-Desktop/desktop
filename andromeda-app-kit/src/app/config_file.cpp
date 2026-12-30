#include "app/config_file.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"

#include <fstream>
#include <sstream>

namespace {

  constexpr Logger kLog("config");

  // Empty without a home: a shared folder such as /tmp would let another user plant the settings.
  std::filesystem::path configPath(const std::string& name) {
    const std::string config = xdg::configHome();
    return config.empty() ? std::filesystem::path() : std::filesystem::path(config) / "andromeda" / (name + ".toml");
  }

} // namespace

ConfigFile::ConfigFile(std::string name, DirectoryWatcher& watcher)
    : m_path(configPath(name)), m_watcher(watcher) {
  if (m_path.empty()) {
    kLog.warn("no home folder: {} settings stay in memory", name);
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(m_path.parent_path(), ec);
  load();
  m_watch = m_watcher.watch(
      m_path.parent_path(),
      [this](DirectoryWatcher::Event event, const std::string& from, const std::string& to) { onEvent(event, from, to); },
      DirectoryWatcher::Follow::Path);
  if (m_watch < 0) {
    kLog.warn("cannot watch {}", m_path.parent_path().string());
  }
}

ConfigFile::~ConfigFile() {
  if (m_watch >= 0) {
    m_watcher.unwatch(m_watch);
  }
}

// A plain write sends Changed per chunk, then Written: read once, at the end.
void ConfigFile::onEvent(DirectoryWatcher::Event event, const std::string& name, const std::string& newName) {
  using Event = DirectoryWatcher::Event;
  const std::string file = m_path.filename().string();
  switch (event) {
    case Event::Changed:
      return;
    case Event::Gone:
    case Event::Overflow:
      load();
      return;
    case Event::Renamed:
      if (name == file || newName == file) {
        load();
      }
      return;
    case Event::Created:
    case Event::MovedIn:
    case Event::Deleted:
    case Event::Written:
      if (name == file) {
        load();
      }
      return;
  }
}

void ConfigFile::load() {
  // An event from one of our own writes: the newest text is already in place.
  if (m_pendingWrites > 0 || m_path.empty()) {
    return;
  }
  std::ifstream in(m_path, std::ios::binary);
  if (!in) {
    if (m_exists || !m_text.empty()) {
      m_text.clear();
      m_exists = false;
      m_changed.emit();
    }
    return;
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  std::string text = std::move(buffer).str();
  if (m_exists && text == m_text) {
    return;
  }
  m_text = std::move(text);
  m_exists = true;
  m_changed.emit();
}

void ConfigFile::write(std::string text, std::function<void(bool ok)> done) {
  if (m_path.empty()) {
    m_text = std::move(text);
    m_exists = true;
    return;
  }
  ++m_pendingWrites;
  andromeda::writeFileAsync(m_path, text, andromeda::writeSynced, [this, alive = std::weak_ptr<void>(m_alive), done = std::move(done)](bool ok) {
    if (alive.expired()) {
      return;
    }
    if (!ok) {
      kLog.warn("cannot replace {}", m_path.string());
    }
    // The file is final only after the last pending write: reconcile with what reached the disk.
    if (--m_pendingWrites == 0) {
      load();
    }
    if (done) {
      done(ok);
    }
  });
  m_text = std::move(text);
  m_exists = true;
}
