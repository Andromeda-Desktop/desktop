#pragma once

#include "protocols/async_file_writer.h"
#include "protocols/toml.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class StateStore {
public:
  StateStore() = default;
  explicit StateStore(std::filesystem::path path);

  void setPath(std::filesystem::path path);
  // Gets the result of each write, on the main loop: the setters return before the file is written.
  void setSavedCallback(std::function<void(bool ok)> callback);
  void load();

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return m_path; }
  [[nodiscard]] const std::string& parseError() const noexcept { return m_parseError; }
  [[nodiscard]] std::optional<bool> boolValue(std::string_view owner, std::string_view key) const;
  [[nodiscard]] std::optional<std::string> stringValue(std::string_view owner, std::string_view key) const;

  [[nodiscard]] bool ownerValid(std::string_view owner) const;
  [[nodiscard]] bool contains(std::string_view owner, std::string_view key) const;
  [[nodiscard]] std::optional<std::vector<std::string>>
  stringArrayValue(std::string_view owner, std::string_view key) const;
  bool setStringArray(std::string_view owner, std::string_view key, const std::vector<std::string>& value);

  bool setBool(std::string_view owner, std::string_view key, bool value);
  bool setString(std::string_view owner, std::string_view key, std::string_view value);
  bool clearOwner(std::string_view owner);
  [[nodiscard]] const toml::table* ownerTable(std::string_view owner) const;
  bool setOwnerTable(std::string_view owner, toml::table table);

private:
  [[nodiscard]] bool write();

  std::filesystem::path m_path;
  andromeda::StateFile m_file;
  toml::table m_state;
  std::string m_parseError;
  std::function<void(bool ok)> m_saved;
};
