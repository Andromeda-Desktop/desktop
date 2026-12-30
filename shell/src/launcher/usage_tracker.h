#pragma once

#include "protocols/async_file_writer.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Tracks how many times each launcher result has been activated.
// Providers that opt in via LauncherProvider::trackUsage() get their results
// score-boosted based on activation history, surfacing frequently used entries.
class UsageTracker {
public:
  UsageTracker();

  // Counts and use times are kept for the results of a provider that were used last.
  static constexpr std::size_t kMaxUsedPerProvider = 1000;
  void record(std::string_view providerId, std::string_view resultId);
  // The result opened for this typed text (folded, trimmed). Kept for the kMaxPickTexts texts used last.
  void recordPick(std::string_view text, std::string_view providerId, std::string_view resultId);
  struct Pick {
    int count = 0;
    std::int64_t lastUsed = 0;
  };
  [[nodiscard]] std::optional<Pick> pick(std::string_view text, std::string_view providerId, std::string_view resultId);
  [[nodiscard]] bool hasPicks(std::string_view text);
  static constexpr std::size_t kMaxPickTexts = 300;
  // What was used last, newest first.
  struct Use {
    std::string providerId;
    std::string resultId;
    std::int64_t lastUsed = 0;
  };
  [[nodiscard]] std::vector<Use> recent();
  // As if the result had never been used.
  void forget(std::string_view providerId, std::string_view resultId);
  // The searches that led somewhere, newest first, each text once.
  void recordSearch(std::string_view text);
  void forgetSearch(std::string_view text);
  [[nodiscard]] const std::deque<std::string>& searches();
  static constexpr std::size_t kMaxSearches = 20;
  void clear();
  [[nodiscard]] int getCount(std::string_view providerId, std::string_view resultId);
  [[nodiscard]] int getRecentlyUsedIndex(std::string_view providerId, std::string_view resultId);
  [[nodiscard]] std::size_t getRecentlyUsedCount(std::string_view providerId);
  // Unix seconds of the last activation; nullopt for entries recorded before use times were kept.
  [[nodiscard]] std::optional<std::int64_t> getLastUsed(std::string_view providerId, std::string_view resultId);

private:
  void ensureLoaded();
  void save() const;
  // `justUsed` stays, whatever the clock says.
  void trim(const std::string& provider, std::string_view justUsed);

  andromeda::StateFile m_countsFile;
  andromeda::StateFile m_recentFile;
  andromeda::StateFile m_timesFile;
  andromeda::StateFile m_picksFile;
  andromeda::StateFile m_searchesFile;
  bool m_loaded = false;
  std::unordered_map<std::string, std::unordered_map<std::string, int>> m_counts;
  std::unordered_map<std::string, std::deque<std::string>> m_recentlyUsed;
  std::unordered_map<std::string, std::unordered_map<std::string, int>> m_recentlyUsedIndex;
  std::unordered_map<std::string, std::unordered_map<std::string, std::int64_t>> m_lastUsed;
  std::unordered_map<std::string, std::unordered_map<std::string, Pick>> m_picks; // text -> "provider:id"
  std::deque<std::string> m_searches;
};
