#pragma once

#include "core/timer_manager.h"
#include "protocols/async_file_writer.h"

#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

// Per-app state that survives a crash: one JSON object in $XDG_STATE_HOME/andromeda/<app-id>/state.json.
// A change goes to a writer thread 500 ms after the last change, or at once by save(), so a slow disk never stalls
// the windows; the writer keeps only the newest copy, retries a failed write with doubling delay up to 60 s, and
// replaces the file whole and on the disk (andromeda::StateFile). flush() writes and waits, for the exit paths.
class StateStore {
public:
  explicit StateStore(std::filesystem::path file);
  ~StateStore();

  StateStore(const StateStore&) = delete;
  StateStore& operator=(const StateStore&) = delete;

  [[nodiscard]] static std::filesystem::path pathFor(std::string_view appId);

  // A missing or corrupt file leaves the store empty; a corrupt one is kept as state.json.broken before the first
  // write, and after a read error nothing is written.
  void load();
  [[nodiscard]] const nlohmann::json& data() const noexcept { return m_data; }
  // What was loaded is not all understood: the file is kept as .broken before the next write in its place.
  void damaged(std::string_view why) const { m_stateFile.damaged(why); }
  // Value under a JSON pointer ("/window/width"), or fallback when absent or of another type.
  template <typename T> [[nodiscard]] T get(std::string_view pointer, T fallback) const {
    const nlohmann::json::json_pointer ptr{std::string(pointer)};
    if (!m_data.contains(ptr)) {
      return fallback;
    }
    try {
      return m_data.at(ptr).get<T>();
    } catch (const nlohmann::json::exception&) {
      return fallback;
    }
  }
  void set(std::string_view pointer, nlohmann::json value);
  // Removes the key at a JSON pointer, saved like set(); nothing when it is absent.
  void erase(std::string_view pointer);
  // After the person cleared something: saves at once, and no copy of an older file stays.
  void removeCopies();

  // Hands the change to the writer without waiting for the disk.
  void save();
  // Writes the change and waits for the disk; false when that write failed.
  bool flush();
  // A change is not on disk yet.
  [[nodiscard]] bool dirty() const;
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_file; }

private:
  class Writer;

  Writer& writer();

  std::filesystem::path m_file;
  andromeda::StateFile m_stateFile;
  nlohmann::json m_data = nlohmann::json::object();
  Timer m_saveTimer;
  std::unique_ptr<Writer> m_writer;
  // A change the writer has not been handed yet.
  bool m_dirty = false;
};
