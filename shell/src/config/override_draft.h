#pragma once

#include "config/config_types.h"
#include "config/override_value.h"
#include "protocols/toml.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

class ConfigService;

// One edit of the overrides as a feature sees it: a working copy, which ConfigService::editOverrides commits.
class OverrideDraft {
public:
  [[nodiscard]] const toml::node* find(const std::vector<std::string>& path) const;
  // Writes `value` at `path`, making the tables on the way.
  void set(const std::vector<std::string>& path, ConfigOverrideValue value);
  // Puts `table` at `path`, which names at least one key, in place of what is there.
  void setTable(const std::vector<std::string>& path, toml::table table);
  // The commit of this draft leaves no step in the undo history.
  void keepOutOfHistory() noexcept { m_outOfHistory = true; }
  // Commits nothing now: the edit is made again later. It counts as accepted.
  void postpone() noexcept { m_postponed = true; }
  // A table at `path`: the one there, else an empty one.
  void ensure(const std::vector<std::string>& path);
  // Drops also the tables this leaves empty, other than those the store keeps. False: nothing was there.
  bool erase(const std::vector<std::string>& path);
  // Moves the table at `oldPath` to `newPath`; false when there is no table there or `newPath` is taken.
  bool rename(const std::vector<std::string>& oldPath, const std::vector<std::string>& newPath);
  // The config with this draft, and the config of the files alone; nullopt when it does not parse.
  [[nodiscard]] std::optional<Config> read() const;
  [[nodiscard]] std::optional<Config> files() const;

private:
  friend class ConfigService;
  OverrideDraft(const ConfigService& store, toml::table table) : m_store(&store), m_table(std::move(table)) {}

  const ConfigService* m_store;
  toml::table m_table;
  bool m_outOfHistory = false;
  bool m_postponed = false;
};
