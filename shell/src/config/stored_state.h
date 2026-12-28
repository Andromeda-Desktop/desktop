#pragma once

#include "protocols/toml.h"

#include <functional>
#include <memory>
#include <string_view>

namespace andromeda::config {

  // The table `key` of `parent`, made when absent or when `key` holds something else.
  inline toml::table* ensureTable(toml::table& parent, std::string_view key) {
    if (auto* existing = parent.get_as<toml::table>(key)) {
      return existing;
    }
    auto [it, _] = parent.insert_or_assign(key, toml::table{});
    return it->second.as_table();
  }

  // App-managed state that a feature keeps in the settings files: its owner knows the keys and holds the values, and
  // the store says when the files were read and writes them. A store makes one for each feature that declares it
  // (FeatureSettings::makeState) and keeps it as long as itself.
  class StoredState {
  public:
    virtual ~StoredState() = default;

    // Takes the state from `tables`: the user's files with the overrides, or the overrides alone after they were read.
    virtual void read(const toml::table& tables) = 0;
    // No file holds the state any more.
    virtual void clear() = 0;
    // Called before a reload that the files asked for; what it returns runs after the load and announces what changed.
    [[nodiscard]] virtual std::function<void()> watchChanges() = 0;
    // While the result lives, what edits announce waits for its end.
    [[nodiscard]] virtual std::shared_ptr<void> holdAnnouncements() = 0;
    // Nobody is left to notify.
    virtual void dropCallbacks() = 0;
    // The setup wizard finishes: the last moment to save what only its absence gave.
    virtual void setupCompleted() {}
  };

} // namespace andromeda::config
