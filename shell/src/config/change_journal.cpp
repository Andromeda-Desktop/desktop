#include "config/change_journal.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <ranges>
#include <sstream>
#include <utility>

namespace andromeda::config {
  namespace {

    constexpr std::string_view kValueKey = "v";

    void collect(
        const toml::table& before, const toml::table& after, std::vector<std::string>& path,
        std::vector<SettingChange>& out, const std::function<bool(const std::vector<std::string>&)>& whole
    ) {
      static const toml::table kNone;
      const auto visit = [&](std::string_view key, const toml::node* was, const toml::node* is) {
        path.emplace_back(key);
        const auto* wasTable = was != nullptr ? was->as_table() : nullptr;
        const auto* isTable = is != nullptr ? is->as_table() : nullptr;
        const bool tables = (was == nullptr || wasTable != nullptr) && (is == nullptr || isTable != nullptr);
        if (tables && !(whole && (was == nullptr || is == nullptr) && whole(path))) {
          collect(wasTable != nullptr ? *wasTable : kNone, isTable != nullptr ? *isTable : kNone, path, out, whole);
        } else {
          SettingChange change{
              .path = path,
              .before = was != nullptr ? storedValue(*was) : std::string{},
              .after = is != nullptr ? storedValue(*is) : std::string{},
          };
          if (change.before != change.after) {
            out.push_back(std::move(change));
          }
        }
        path.pop_back();
      };
      for (const auto& [key, was] : before) {
        visit(key.str(), &was, after.get(key.str()));
      }
      for (const auto& [key, is] : after) {
        if (!before.contains(key.str())) {
          visit(key.str(), nullptr, &is);
        }
      }
    }

    bool sameValues(const ChangeRecord& record, const std::vector<SettingChange>& changes) {
      return record.changes.size() == changes.size() && std::ranges::all_of(changes, [&record](const auto& change) {
               return std::ranges::contains(record.changes, change.path, &SettingChange::path);
             });
    }

    // Adds `change` to the record; a value the record already holds keeps where it came from.
    void merge(ChangeRecord& record, SettingChange change) {
      const auto held = std::ranges::find(record.changes, change.path, &SettingChange::path);
      if (held == record.changes.end()) {
        record.changes.push_back(std::move(change));
      } else {
        held->after = std::move(change.after);
      }
    }

    bool isInside(const std::vector<std::string>& path, const std::vector<std::string>& table) {
      return path.size() > table.size() && std::equal(table.begin(), table.end(), path.begin());
    }

    void dropUnmoved(ChangeRecord& record) {
      std::erase_if(record.changes, [](const SettingChange& change) { return change.before == change.after; });
    }

  } // namespace

  std::string storedValue(const toml::node& value) {
    toml::table table;
    table.insert(kValueKey, value);
    std::ostringstream out;
    out << table;
    return out.str();
  }

  const toml::node* storedNode(const toml::table& stored) { return stored.get(kValueKey); }

  std::int64_t wallClockMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
  }

  std::string storedText(std::string_view text) { return storedValue(toml::value<std::string>(std::string(text))); }

  std::optional<toml::table> parseStoredValue(std::string_view stored) {
    if (stored.empty()) {
      return std::nullopt;
    }
    try {
      toml::table table = toml::parse(stored);
      return table.contains(kValueKey) ? std::optional(std::move(table)) : std::nullopt;
    } catch (const toml::parse_error&) {
      return std::nullopt;
    }
  }

  std::vector<SettingChange> changedValues(
      const toml::table& before, const toml::table& after, std::string_view root,
      const std::function<bool(const std::vector<std::string>& path)>& whole
  ) {
    std::vector<SettingChange> out;
    std::vector<std::string> path;
    if (!root.empty()) {
      path.emplace_back(root);
    }
    collect(before, after, path, out, whole);
    return out;
  }

  bool journalKeeps(std::span<const std::string> path) {
    constexpr auto kSkipped = std::to_array<std::pair<std::string_view, std::string_view>>({
        {"calendar", "account"},
        {"desktop_widgets", "widget"},
        {"desktop_widgets", "widgets"},
        {"lockscreen_widgets", "widget"},
        {"lockscreen_widgets", "widgets"},
        {"plugin_settings", {}},
        {"plugins", {}},
        {"shell", "avatar_path"}, // the account holds the picture too
        {"wallpaper", "default"},
        {"wallpaper", "favorite"},
        {"wallpaper", "favorites"},
        {"wallpaper", "last"},
        {"wallpaper", "monitors"},
    });
    return std::ranges::none_of(kSkipped, [&path](const auto& skipped) {
      const auto& [first, second] = skipped;
      return !path.empty() && path[0] == first && (second.empty() || (path.size() > 1 && path[1] == second));
    });
  }

  void ChangeJournal::record(std::vector<SettingChange> changes, std::int64_t nowMs) {
    std::erase_if(changes, [](const SettingChange& change) {
      return change.before == change.after || !journalKeeps(change.path);
    });
    if (changes.empty()) {
      return;
    }
    m_redo.clear();
    const std::int64_t passed = nowMs - m_lastMs;
    m_lastMs = nowMs;
    const bool joins = !m_records.empty()
        && passed >= 0
        && (passed <= kSameActionMs || (passed <= kSameChangeMs && sameValues(m_records.back(), changes)));
    if (!joins) {
      m_records.push_back({.time = nowMs / 1000});
    }
    for (auto& change : changes) {
      merge(m_records.back(), std::move(change));
    }
    dropUnmoved(m_records.back());
    if (m_records.back().changes.empty()) {
      m_records.pop_back();
      m_lastMs = 0; // the record before it is an older change: nothing joins it
    }
    trim(nowMs);
  }

  std::vector<SettingChange> ChangeJournal::undo(std::size_t index, const Stored& stored) {
    if (index >= m_records.size()) {
      return {};
    }
    ChangeRecord taken = std::move(m_records[index]);
    m_records.erase(m_records.begin() + static_cast<std::ptrdiff_t>(index));
    for (std::size_t i = index; i < m_records.size(); ++i) {
      for (const auto& later : m_records[i].changes) {
        // A bar that came or went since then took this value with it.
        std::erase_if(taken.changes, [&later](const SettingChange& change) {
          return isInside(change.path, later.path);
        });
      }
      std::erase_if(m_records[i].changes, [&taken](const SettingChange& later) {
        return std::ranges::any_of(taken.changes, [&later](SettingChange& change) {
          if (change.path == later.path) {
            change.after = later.after;
            return true;
          }
          return isInside(later.path, change.path);
        });
      });
    }
    std::erase_if(m_records, [](const ChangeRecord& record) { return record.changes.empty(); });
    // The next change is a new one, however soon it comes.
    m_lastMs = 0;
    for (auto& change : taken.changes) {
      if (auto now = stored ? stored(change.path) : std::nullopt) {
        change.after = *std::move(now);
      }
    }
    std::vector<SettingChange> writes = taken.changes;
    for (auto& change : writes) {
      std::swap(change.before, change.after);
    }
    if (!taken.changes.empty()) {
      m_redo.push_back(std::move(taken));
    }
    return writes;
  }

  std::vector<SettingChange> ChangeJournal::undoLast() {
    return m_records.empty() ? std::vector<SettingChange>{} : undo(m_records.size() - 1);
  }

  std::vector<SettingChange> ChangeJournal::redo(std::int64_t nowMs) {
    if (m_redo.empty()) {
      return {};
    }
    ChangeRecord record = std::move(m_redo.back());
    m_redo.pop_back();
    record.time = nowMs / 1000;
    std::vector<SettingChange> writes = record.changes;
    m_records.push_back(std::move(record));
    m_lastMs = 0;
    return writes;
  }

  void ChangeJournal::trim(std::int64_t nowMs) {
    std::erase_if(m_records, [nowMs](const ChangeRecord& record) { return nowMs / 1000 - record.time > kMaxAge; });
    if (m_records.size() > kMaxRecords) {
      m_records.erase(m_records.begin(), m_records.end() - static_cast<std::ptrdiff_t>(kMaxRecords));
    }
  }

  toml::table ChangeJournal::toToml() const {
    toml::array records;
    for (const auto& record : m_records) {
      toml::array changes;
      for (const auto& change : record.changes) {
        toml::array path;
        for (const auto& part : change.path) {
          path.push_back(part);
        }
        changes.push_back(toml::table{{"path", std::move(path)}, {"before", change.before}, {"after", change.after}});
      }
      records.push_back(toml::table{{"time", record.time}, {"changes", std::move(changes)}});
    }
    return toml::table{{"records", std::move(records)}};
  }

  void ChangeJournal::load(const toml::table* table, std::int64_t nowMs) {
    m_records.clear();
    m_redo.clear();
    m_lastMs = 0;
    const auto* records = table != nullptr ? (*table)["records"].as_array() : nullptr;
    if (records == nullptr) {
      return;
    }
    for (const auto& node : *records) {
      const auto* stored = node.as_table();
      const auto* changes = stored != nullptr ? (*stored)["changes"].as_array() : nullptr;
      if (changes == nullptr) {
        continue;
      }
      ChangeRecord record{.time = (*stored)["time"].value_or(std::int64_t{0})};
      for (const auto& item : *changes) {
        const auto* change = item.as_table();
        const auto* path = change != nullptr ? (*change)["path"].as_array() : nullptr;
        if (path == nullptr) {
          continue;
        }
        SettingChange out{
            .before = (*change)["before"].value_or(std::string{}), .after = (*change)["after"].value_or(std::string{})
        };
        for (const auto& part : *path) {
          out.path.push_back(part.value_or(std::string{}));
        }
        if (!out.path.empty()) {
          record.changes.push_back(std::move(out));
        }
      }
      if (!record.changes.empty()) {
        m_records.push_back(std::move(record));
      }
    }
    trim(nowMs);
  }

} // namespace andromeda::config
