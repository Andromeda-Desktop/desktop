#include "launcher/usage_tracker.h"

#include "protocols/async_file_writer.h"
#include "util/file_utils.h"
#include "util/json_text.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <ranges>
#include <tuple>

namespace {
  constexpr std::size_t kMaxRecentlyUsedCount = 20;

  std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  }

  std::string pickKey(std::string_view providerId, std::string_view resultId) {
    return std::string(providerId) + ':' + std::string(resultId);
  }
}

UsageTracker::UsageTracker() {
  const std::string dir = FileUtils::stateDir();
  m_usageCountsPath = (dir.empty() ? "." : dir) + "/usage_counts.json";
  m_recentlyUsedPath = (dir.empty() ? "." : dir) + "/recently_used.json";
  m_lastUsedPath = (dir.empty() ? "." : dir) + "/usage_times.json";
  m_picksPath = (dir.empty() ? "." : dir) + "/search_picks.json";
  m_searchesPath = (dir.empty() ? "." : dir) + "/past_searches.json";
}

void UsageTracker::record(std::string_view providerId, std::string_view resultId) {
  ensureLoaded();
  ++m_counts[std::string(providerId)][std::string(resultId)];
  m_lastUsed[std::string(providerId)][std::string(resultId)] = nowSeconds();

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
  m_searches.clear();
  m_picks.clear();
  m_counts.clear();
  m_recentlyUsed.clear();
  m_recentlyUsedIndex.clear();
  m_lastUsed.clear();
  m_loaded = true;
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

  {
    std::ifstream file(m_usageCountsPath);
    if (file.is_open()) {
      try {
        const auto json = nlohmann::json::parse(file);
        for (const auto& [provider, ids] : json.items()) {
          for (const auto& [id, count] : ids.items()) {
            m_counts[provider][id] = count.get<int>();
          }
        }
      } catch (const nlohmann::json::exception&) {
        // Ignore malformed file — starts fresh
      }
    }
  }
  {
    std::ifstream file(m_lastUsedPath);
    if (file.is_open()) {
      try {
        const auto json = nlohmann::json::parse(file);
        for (const auto& [provider, ids] : json.items()) {
          for (const auto& [id, seconds] : ids.items()) {
            m_lastUsed[provider][id] = seconds.get<std::int64_t>();
          }
        }
      } catch (const nlohmann::json::exception&) {
        // Ignore malformed file — starts fresh
      }
    }
  }
  {
    std::ifstream file(m_recentlyUsedPath);
    if (file.is_open()) {
      try {
        const auto json = nlohmann::json::parse(file);
        for (const auto& [provider, ids] : json.items()) {
          for (std::size_t i = 0; i < ids.size(); ++i) {
            const auto& id = ids[i].get<std::string>();
            m_recentlyUsed[provider].push_back(id);
            m_recentlyUsedIndex[provider][id] = static_cast<int>(ids.size() - i);
          }
        }
      } catch (const nlohmann::json::exception&) {
        // Ignore malformed file — starts fresh
      }
    }
  }
  {
    std::ifstream file(m_picksPath);
    if (file.is_open()) {
      try {
        const auto json = nlohmann::json::parse(file);
        for (const auto& [text, picks] : json.items()) {
          for (const auto& [key, pick] : picks.items()) {
            m_picks[text][key] = {.count = pick.at(0).get<int>(), .lastUsed = pick.at(1).get<std::int64_t>()};
          }
        }
      } catch (const nlohmann::json::exception&) {
        // Ignore malformed file — starts fresh
      }
    }
  }
  {
    std::ifstream file(m_searchesPath);
    if (file.is_open()) {
      try {
        const auto json = nlohmann::json::parse(file);
        for (const auto& text : json) {
          m_searches.push_back(text.get<std::string>());
        }
      } catch (const nlohmann::json::exception&) {
        // Ignore malformed file — starts fresh
      }
    }
  }
  // Counts from before use times were kept migrate as used now (docs/search.md §3).
  const auto now = nowSeconds();
  bool migrated = false;
  for (const auto& [provider, ids] : m_counts) {
    auto& times = m_lastUsed[provider];
    for (const auto& [id, count] : ids) {
      migrated |= times.try_emplace(id, now).second;
    }
  }
  if (migrated) {
    save();
  }
}

// Serialized here, written by the background file writer: a launch must never wait on the disk.
void UsageTracker::save() const {
  andromeda::writeFileAsync(m_usageCountsPath, jsonText(m_counts, 2) + '\n');
  andromeda::writeFileAsync(m_recentlyUsedPath, jsonText(m_recentlyUsed, 2) + '\n');
  andromeda::writeFileAsync(m_lastUsedPath, jsonText(m_lastUsed, 2) + '\n');
  // "ps": {"Applications:/usr/share/applications/gimp.desktop": [count, last use]}
  auto picks = nlohmann::json::object();
  for (const auto& [text, results] : m_picks) {
    for (const auto& [key, pick] : results) {
      picks[text][key] = {pick.count, pick.lastUsed};
    }
  }
  andromeda::writeFileAsync(m_picksPath, jsonText(picks, 2) + '\n');
  andromeda::writeFileAsync(m_searchesPath, jsonText(m_searches, 2) + '\n');
}
