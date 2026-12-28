#pragma once

#include "protocols/toml.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda::config {

  // One stored value that moved. A value is the text of a table {v = value}; empty: the setting was not stored, so its
  // default applied.
  struct SettingChange {
    std::vector<std::string> path;
    std::string before;
    std::string after;
    bool operator==(const SettingChange&) const = default;
  };

  // Owner of the journal's table in state.toml.
  inline constexpr std::string_view kChangeJournalOwner = "settings_changes";
  [[nodiscard]] std::int64_t wallClockMs();

  // What one action changed: one press can move several values.
  struct ChangeRecord {
    std::int64_t time = 0; // seconds since the epoch
    std::vector<SettingChange> changes;
    bool operator==(const ChangeRecord&) const = default;
  };

  // The user's recent changes of settings, newest last, each with the value it replaced. Settings lists them and takes
  // them back. It holds what the settings file and the compositor's settings file hold, nothing more.
  class ChangeJournal {
  public:
    static constexpr std::size_t kMaxRecords = 100;
    static constexpr std::int64_t kMaxAge = 30 * 24 * 3600;
    // Moves of one value this close together are one change: a slider drag, a value tried and corrected.
    static constexpr std::int64_t kSameChangeMs = 3000;
    // Writes of one action reach the config and the compositor one after the other.
    static constexpr std::int64_t kSameActionMs = 60;

    // `nowMs` is the wall clock in milliseconds.
    void record(std::vector<SettingChange> changes, std::int64_t nowMs);

    // Takes the record out, together with every later change of the same values, and returns the values to write.
    // The taken values can come back once with redo(), until the next change. `stored` says what a path holds now, which
    // is what redo() brings back: a bar with every later change in it. nullopt: the newest recorded value.
    using Stored = std::function<std::optional<std::string>(const std::vector<std::string>& path)>;
    [[nodiscard]] std::vector<SettingChange> undo(std::size_t index, const Stored& stored = {});
    [[nodiscard]] std::vector<SettingChange> undoLast();
    [[nodiscard]] std::vector<SettingChange> redo(std::int64_t nowMs);

    [[nodiscard]] const std::vector<ChangeRecord>& records() const noexcept { return m_records; }
    [[nodiscard]] bool canRedo() const noexcept { return !m_redo.empty(); }
    // The record redo() would bring back; null without one.
    [[nodiscard]] const ChangeRecord* redoNext() const noexcept { return m_redo.empty() ? nullptr : &m_redo.back(); }

    [[nodiscard]] toml::table toToml() const;
    // Drops what it cannot read, and records older than kMaxAge.
    void load(const toml::table* table, std::int64_t nowMs);

  private:
    void trim(std::int64_t nowMs);

    std::vector<ChangeRecord> m_records;
    std::vector<ChangeRecord> m_redo;
    std::int64_t m_lastMs = 0;
  };

  // Every value that differs between two versions of a settings table, with `root` in front of its path. An array is
  // one value, and so is a table that came or went and for which `whole` holds: a bar the user added.
  [[nodiscard]] std::vector<SettingChange> changedValues(
      const toml::table& before, const toml::table& after, std::string_view root = {},
      const std::function<bool(const std::vector<std::string>& path)>& whole = {}
  );

  [[nodiscard]] std::string storedValue(const toml::node& value);
  [[nodiscard]] std::string storedText(std::string_view text);
  [[nodiscard]] const toml::node* storedNode(const toml::table& stored);
  // {v = value}, or nullopt for empty or unreadable text.
  [[nodiscard]] std::optional<toml::table> parseStoredValue(std::string_view stored);

  // Settings that change without the user, or that hold more than a setting: the wallpaper in use, widget places,
  // accounts and plugins. They stay out of the journal.
  [[nodiscard]] bool journalKeeps(std::span<const std::string> path);

} // namespace andromeda::config
