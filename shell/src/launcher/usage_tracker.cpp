#include "launcher/usage_tracker.h"

#include "util/file_utils.h"
#include "util/json_text.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <nlohmann/json.hpp>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

namespace {
  constexpr std::size_t kMaxRecentlyUsedCount = 20;

  std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  }

  std::string pickKey(std::string_view providerId, std::string_view resultId) {
    return std::string(providerId) + ':' + std::string(resultId);
  }

  // Hands the file's JSON to `take`, which returns false when it had to leave something out.
  template <typename Take> void readJson(const andromeda::StateFile& file, Take take) {
    if (const auto text = file.read()) {
      const auto json = nlohmann::json::parse(*text, nullptr, false);
      if (json.is_discarded() || !take(json)) {
        file.damaged("not all of it can be read");
      }
    }
  }

  // provider → id → number.
  template <typename Numbers> bool takeNumbers(const nlohmann::json& json, Numbers& into) {
    if (!json.is_object()) {
      return false;
    }
    bool whole = true;
    for (const auto& [provider, ids] : json.items()) {
      if (!ids.is_object()) {
        whole = false;
        continue;
      }
      for (const auto& [id, number] : ids.items()) {
        if (number.is_number_integer()) {
          into[provider][id] = number.template get<typename Numbers::mapped_type::mapped_type>();
        } else {
          whole = false;
        }
      }
    }
    return whole;
  }
}

UsageTracker::UsageTracker() {
  const std::string found = FileUtils::stateDir();
  const std::string dir = found.empty() ? "." : found;
  m_countsFile = andromeda::StateFile(dir + "/usage_counts.json");
  m_recentFile = andromeda::StateFile(dir + "/recently_used.json");
  m_timesFile = andromeda::StateFile(dir + "/usage_times.json");
  m_picksFile = andromeda::StateFile(dir + "/search_picks.json");
  m_searchesFile = andromeda::StateFile(dir + "/past_searches.json");
}

void UsageTracker::record(std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  ++m_counts[std::string(providerId)][std::string(resultId)];
  m_lastUsed[std::string(providerId)][std::string(resultId)] = nowSeconds();
  trim(std::string(providerId), resultId);

  auto& recentlyUsedList = m_recentlyUsed[std::string(providerId)];
  const auto id = std::string(resultId);
  std::erase(recentlyUsedList, id);
  recentlyUsedList.push_front(id);
  while (recentlyUsedList.size() > kMaxRecentlyUsedCount) {
    recentlyUsedList.pop_back();
  }
  auto& indexMap = m_recentlyUsedIndex[std::string(providerId)];
  indexMap.clear();
  for (std::size_t i = 0; i < recentlyUsedList.size(); ++i) {
    indexMap[recentlyUsedList[i]] = static_cast<int>(recentlyUsedList.size() - i);
  }

  save();
}

void UsageTracker::recordPick(std::string_view text, std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  auto& pick = m_picks[std::string(text)][pickKey(providerId, resultId)];
  ++pick.count;
  pick.lastUsed = nowSeconds();
  if (m_picks.size() > kMaxPickTexts) {
    // Never the text just picked for, even when the clock went back or many share its second.
    const auto last = [text](const auto& entry) {
      return entry.first == text
          ? std::numeric_limits<std::int64_t>::max()
          : std::ranges::max(entry.second | std::views::transform([](const auto& p) { return p.second.lastUsed; }));
    };
    m_picks.erase(std::ranges::min_element(m_picks, {}, last));
  }
  save();
}

std::optional<UsageTracker::Pick>
UsageTracker::pick(std::string_view text, std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  const auto picks = m_picks.find(std::string(text));
  if (picks == m_picks.end()) {
    return std::nullopt;
  }
  const auto it = picks->second.find(pickKey(providerId, resultId));
  return it == picks->second.end() ? std::nullopt : std::optional(it->second);
}

bool UsageTracker::hasPicks(std::string_view text) {
  ensureLoaded();
  return m_picks.contains(std::string(text));
}

std::vector<UsageTracker::Use> UsageTracker::recent() {
  ensureLoaded();
  std::vector<Use> out;
  for (const auto& [provider, ids] : m_lastUsed) {
    for (const auto& [id, seconds] : ids) {
      out.push_back({.providerId = provider, .resultId = id, .lastUsed = seconds});
    }
  }
  // Uses within one second keep a fixed order.
  std::ranges::sort(out, [](const Use& a, const Use& b) {
    return std::tie(b.lastUsed, a.providerId, a.resultId) < std::tie(a.lastUsed, b.providerId, b.resultId);
  });
  return out;
}

void UsageTracker::forget(std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  const std::string provider(providerId);
  const std::string id(resultId);
  const auto drop = [&](auto& byProvider) {
    if (const auto it = byProvider.find(provider); it != byProvider.end()) {
      it->second.erase(id);
    }
  };
  drop(m_counts);
  drop(m_lastUsed);
  drop(m_recentlyUsedIndex);
  if (const auto it = m_recentlyUsed.find(provider); it != m_recentlyUsed.end()) {
    std::erase(it->second, id);
  }
  std::erase_if(m_picks, [key = pickKey(providerId, resultId)](auto& entry) {
    entry.second.erase(key);
    return entry.second.empty();
  });
  save();
}

void UsageTracker::recordSearch(std::string_view text) {
  ensureLoaded();
  if (text.empty()) {
    return;
  }
  std::erase(m_searches, text);
  m_searches.emplace_front(text);
  if (m_searches.size() > kMaxSearches) {
    m_searches.pop_back();
  }
  save();
}

void UsageTracker::forgetSearch(std::string_view text) {
  ensureLoaded();
  if (std::erase(m_searches, text) > 0) {
    save();
  }
}

const std::deque<std::string>& UsageTracker::searches() {
  ensureLoaded();
  return m_searches;
}

void UsageTracker::clear() {
  // A file is written only after it was read.
  ensureLoaded();
  m_searches.clear();
  m_picks.clear();
  m_counts.clear();
  m_recentlyUsed.clear();
  m_recentlyUsedIndex.clear();
  m_lastUsed.clear();
  for (const auto* file : {&m_countsFile, &m_recentFile, &m_timesFile, &m_picksFile, &m_searchesFile}) {
    file->removeCopies();
  }
  save();
}

int UsageTracker::getCount(std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  const auto provIt = m_counts.find(std::string(providerId));
  if (provIt == m_counts.end()) {
    return 0;
  }
  const auto idIt = provIt->second.find(std::string(resultId));
  return idIt != provIt->second.end() ? idIt->second : 0;
}

int UsageTracker::getRecentlyUsedIndex(std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  const auto provIt = m_recentlyUsedIndex.find(std::string(providerId));
  if (provIt == m_recentlyUsedIndex.end()) {
    return 0;
  }
  const auto idIt = provIt->second.find(std::string(resultId));
  return idIt != provIt->second.end() ? idIt->second : 0;
}

std::size_t UsageTracker::getRecentlyUsedCount(std::string_view providerId) {
  ensureLoaded();
  const auto provIt = m_recentlyUsed.find(std::string(providerId));
  return provIt != m_recentlyUsed.end() ? provIt->second.size() : 0;
}

std::optional<std::int64_t> UsageTracker::getLastUsed(std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  const auto provIt = m_lastUsed.find(std::string(providerId));
  if (provIt == m_lastUsed.end()) {
    return std::nullopt;
  }
  const auto idIt = provIt->second.find(std::string(resultId));
  return idIt != provIt->second.end() ? std::optional(idIt->second) : std::nullopt;
}

void UsageTracker::ensureLoaded() {
  if (m_loaded) {
    return;
  }
  m_loaded = true;

  readJson(m_countsFile, [this](const nlohmann::json& json) { return takeNumbers(json, m_counts); });
  readJson(m_timesFile, [this](const nlohmann::json& json) { return takeNumbers(json, m_lastUsed); });
  readJson(m_recentFile, [this](const nlohmann::json& json) {
    if (!json.is_object()) {
      return false;
    }
    bool whole = true;
    for (const auto& [provider, ids] : json.items()) {
      if (!ids.is_array()) {
        whole = false;
        continue;
      }
      auto& list = m_recentlyUsed[provider];
      for (const auto& id : ids) {
        if (id.is_string()) {
          list.push_back(id.get<std::string>());
        } else {
          whole = false;
        }
      }
      for (std::size_t i = 0; i < list.size(); ++i) {
        m_recentlyUsedIndex[provider][list[i]] = static_cast<int>(list.size() - i);
      }
    }
    return whole;
  });
  readJson(m_picksFile, [this](const nlohmann::json& json) {
    if (!json.is_object()) {
      return false;
    }
    bool whole = true;
    for (const auto& [text, picks] : json.items()) {
      if (!picks.is_object()) {
        whole = false;
        continue;
      }
      for (const auto& [key, pick] : picks.items()) {
        if (pick.is_array() && pick.size() == 2 && pick[0].is_number_integer() && pick[1].is_number_integer()) {
          m_picks[text][key] = {.count = pick[0].get<int>(), .lastUsed = pick[1].get<std::int64_t>()};
        } else {
          whole = false;
        }
      }
    }
    return whole;
  });
  readJson(m_searchesFile, [this](const nlohmann::json& json) {
    if (!json.is_array()) {
      return false;
    }
    bool whole = true;
    for (const auto& text : json) {
      if (text.is_string()) {
        m_searches.push_back(text.get<std::string>());
      } else {
        whole = false;
      }
    }
    return whole;
  });
  // Counts from before use times were kept migrate as used now (docs/search.md §3).
  const auto now = nowSeconds();
  bool migrated = false;
  for (const auto& [provider, ids] : m_counts) {
    auto& times = m_lastUsed[provider];
    for (const auto& [id, count] : ids) {
      migrated |= times.try_emplace(id, now).second;
    }
  }
  for (const auto& [provider, ids] : m_lastUsed) {
    trim(provider, {});
  }
  if (migrated) {
    save();
  }
}

void UsageTracker::trim(const std::string& provider, std::string_view justUsed) {
  auto& times = m_lastUsed[provider];
  if (times.size() <= kMaxUsedPerProvider) {
    return;
  }
  std::vector<std::pair<std::int64_t, std::string>> oldest;
  for (const auto& [id, seconds] : times) {
    if (id != justUsed) {
      oldest.emplace_back(seconds, id);
    }
  }
  std::ranges::sort(oldest);
  oldest.resize(times.size() - kMaxUsedPerProvider);
  for (const auto& [seconds, id] : oldest) {
    times.erase(id);
    m_counts[provider].erase(id);
  }
}

// Serialized here, written by the background file writer: a launch must never wait on the disk.
void UsageTracker::save() const {
  const andromeda::ReplaceOptions synced{.synced = true};
  m_countsFile.writeAsync(jsonText(m_counts, 2) + '\n', synced);
  m_recentFile.writeAsync(jsonText(m_recentlyUsed, 2) + '\n', synced);
  m_timesFile.writeAsync(jsonText(m_lastUsed, 2) + '\n', synced);
  // "ps": {"Applications:/usr/share/applications/gimp.desktop": [count, last use]}
  auto picks = nlohmann::json::object();
  for (const auto& [text, results] : m_picks) {
    for (const auto& [key, pick] : results) {
      picks[text][key] = {pick.count, pick.lastUsed};
    }
  }
  m_picksFile.writeAsync(jsonText(picks, 2) + '\n', synced);
  m_searchesFile.writeAsync(jsonText(m_searches, 2) + '\n', synced);
}
