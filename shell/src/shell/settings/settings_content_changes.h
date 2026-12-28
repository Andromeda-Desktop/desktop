#pragma once

#include "config/change_journal.h"
#include "shell/settings/settings_registry.h"

#include <cstddef>
#include <ctime>
#include <functional>
#include <span>
#include <string>
#include <vector>

class Flex;

// The Your Changes page: what the change journal holds, in the words of the rows that made the changes.
namespace settings {

  struct ChangeText {
    std::string title;
    std::string page; // page id; empty when no row holds the setting
    std::string before;
    std::string after;
    std::size_t others = 0; // rows this change moved besides the titled one
  };

  // What a row shows now, as text; empty for a row without a value.
  [[nodiscard]] std::string settingShownText(const SettingEntry& entry);

  // `registry` holds the rows of today's config, `defaults` those of a config without any change.
  [[nodiscard]] ChangeText describeChange(
      const andromeda::config::ChangeRecord& record, std::span<const SettingEntry> registry,
      std::span<const SettingEntry> defaults
  );

  struct SettingsChangesContext {
    float scale = 1.0F;
    std::span<const andromeda::config::ChangeRecord> records;
    std::span<const SettingEntry> registry;
    std::span<const SettingEntry> defaults;
    std::time_t now = 0;
    std::function<void(std::vector<std::size_t> indices)> undo; // newest first
    std::function<void(std::string page)> openPage;
    // Asks first, then undoes all `count` changes.
    std::function<void(std::size_t count)> undoAll;
    // What was undone last while the page stood open, and what puts it back; null when nothing was.
    const andromeda::config::ChangeRecord* undone = nullptr;
    std::function<void()> putBack;
  };

  void addSettingsChanges(Flex& content, const SettingsChangesContext& ctx);

} // namespace settings
