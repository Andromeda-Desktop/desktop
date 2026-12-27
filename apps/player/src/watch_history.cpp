#include "watch_history.h"

#include "folder_queue.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <nlohmann/json.hpp>
#include <set>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr std::size_t kMostCards = 60;

  bool numbered(const fs::path& path) {
    return std::ranges::any_of(path.stem().native(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
  }
} // namespace

WatchHistory WatchHistory::parse(const nlohmann::json& saved) {
  WatchHistory out;
  if (!saved.is_array()) {
    return out;
  }
  for (const nlohmann::json& one : saved) {
    try {
      Entry entry{.path = one.at("path").get<std::string>(), .position = one.value("pos", 0.0), .length = one.value("length", 0.0),
                  .at = one.value("at", std::int64_t{0}), .done = one.value("done", false), .hidden = one.value("hidden", false)};
      if (entry.path.starts_with('/') && std::isfinite(entry.position) && std::isfinite(entry.length)
          && out.m_entries.size() < kMost && out.find(entry.path) == nullptr) {
        out.m_entries.push_back(std::move(entry));
      }
    } catch (const nlohmann::json::exception&) {
      continue; // one damaged entry
    }
  }
  std::ranges::stable_sort(out.m_entries, std::ranges::greater{}, &Entry::at);
  return out;
}

nlohmann::json WatchHistory::json() const {
  nlohmann::json out = nlohmann::json::array();
  for (const Entry& e : m_entries) {
    out.push_back({{"path", e.path}, {"pos", e.position}, {"length", e.length}, {"at", e.at}, {"done", e.done}, {"hidden", e.hidden}});
  }
  return out;
}

void WatchHistory::note(Entry entry) {
  forget(entry.path);
  const auto place = std::ranges::find_if(m_entries, [&](const Entry& e) { return e.at <= entry.at; });
  m_entries.insert(place, std::move(entry));
  if (m_entries.size() > kMost) {
    m_entries.resize(kMost);
  }
}

bool WatchHistory::forget(std::string_view path) {
  return std::erase_if(m_entries, [&](const Entry& e) { return e.path == path; }) > 0;
}

void WatchHistory::hide(const std::string& path) {
  if (const auto own = std::ranges::find(m_entries, path, &Entry::path); own != m_entries.end() && !own->done) {
    own->hidden = true;
    return;
  }
  const fs::path folder = fs::path(path).parent_path();
  for (Entry& entry : m_entries) {
    entry.hidden = entry.hidden || (entry.done && fs::path(entry.path).parent_path() == folder);
  }
}

const WatchHistory::Entry* WatchHistory::find(std::string_view path) const {
  const auto it = std::ranges::find(m_entries, path, &Entry::path);
  return it != m_entries.end() ? &*it : nullptr;
}

double WatchHistory::tail(double length) { return std::clamp(length * 0.03, 15.0, 180.0); }

std::vector<WatchCard> watchCards(const std::vector<WatchHistory::Entry>& entries, const std::vector<fs::path>& plain,
                                  const std::function<double(const fs::path&)>& length) {
  const auto folderOf = [&](const fs::path& path) {
    const fs::path folder = path.parent_path();
    return std::ranges::contains(plain, folder) ? std::string() : folder.filename().string();
  };
  const auto onDisk = [](const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
  };
  const auto entryOf = [&](const std::string& path) { return std::ranges::find(entries, path, &WatchHistory::Entry::path); };
  std::vector<WatchCard> out;
  std::set<fs::path> followed; // the folders whose next video is found: the last one seen there decides
  for (const WatchHistory::Entry& entry : entries) {
    if (out.size() >= kMostCards) {
      break;
    }
    const fs::path path = entry.path;
    if (!entry.done) {
      if (!entry.hidden && onDisk(path)) {
        out.push_back({.path = entry.path, .position = entry.position, .length = entry.length > 0.0 ? entry.length : length(path),
                       .folder = folderOf(path)});
      }
      continue;
    }
    const std::string folder = folderOf(path);
    if (folder.empty() || !numbered(path) || !followed.insert(path.parent_path()).second || entry.hidden) {
      continue;
    }
    for (const std::string& after : FolderQueue::around(path).after) {
      const auto known = entryOf(after);
      if (known != entries.end() && known->done) {
        continue;
      }
      // One that was begun has its own card.
      if (known == entries.end() && numbered(after)) {
        out.push_back({.path = after, .length = length(after), .folder = folder, .next = true});
      }
      break;
    }
  }
  return out;
}
