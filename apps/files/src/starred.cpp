#include "starred.h"

#include "state_file.h"
#include "core/log.h"

#include <algorithm>
#include <glib.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("starred");
}

fs::path Starred::storePath() const { return fs::path(g_get_user_data_dir()) / "andromeda" / "files" / m_file; }

Starred::Starred(std::string file) : m_file(std::move(file)) {
  if (const auto text = readStateFile(storePath())) {
    std::vector<std::string> paths;
    takeStrings(nlohmann::json::parse(*text, nullptr, false), paths);
    m_paths.assign(paths.begin(), paths.end());
  }
}

bool Starred::contains(const fs::path& path) const { return std::ranges::find(m_paths, path) != m_paths.end(); }

bool Starred::toggle(const std::vector<fs::path>& paths) {
  const bool star = std::ranges::any_of(paths, [this](const fs::path& p) { return !contains(p); });
  for (const fs::path& p : paths) {
    std::erase(m_paths, p);
    if (star) {
      m_paths.insert(m_paths.begin(), p);
    }
  }
  save();
  kLog.info("{} {} items", star ? "starred" : "unstarred", paths.size());
  return star;
}

void Starred::moved(const std::vector<std::pair<fs::path, fs::path>>& moves) {
  bool changed = false;
  for (fs::path& p : m_paths) {
    // The deepest move that holds this path wins: the item itself, or the folder it is in.
    const std::pair<fs::path, fs::path>* best = nullptr;
    for (const auto& move : moves) {
      const auto rel = p.lexically_relative(move.first);
      const bool inside = p == move.first || (!rel.empty() && *rel.begin() != "..");
      if (inside && (best == nullptr || move.first.native().size() > best->first.native().size())) {
        best = &move;
      }
    }
    if (best != nullptr) {
      p = p == best->first ? best->second : best->second / p.lexically_relative(best->first);
      changed = true;
    }
  }
  if (changed) {
    save();
  }
}

void Starred::moveNear(const fs::path& path, const fs::path& target, bool after) {
  if (path == target || !contains(path) || !contains(target)) {
    return;
  }
  std::erase(m_paths, path);
  const auto at = std::ranges::find(m_paths, target);
  m_paths.insert(after ? std::next(at) : at, path);
  save();
}

void Starred::put(const std::vector<fs::path>& paths, const fs::path& target, bool after) {
  if (std::ranges::contains(paths, target)) {
    return;
  }
  std::erase_if(m_paths, [&](const fs::path& p) { return std::ranges::contains(paths, p); });
  auto at = std::ranges::find(m_paths, target);
  if (at != m_paths.end() && after) {
    ++at;
  }
  m_paths.insert(at, paths.begin(), paths.end());
  save();
}

void Starred::save() const {
  nlohmann::json list = nlohmann::json::array();
  for (const fs::path& p : m_paths) {
    list.push_back(p.string());
  }
  saveStateJson(storePath(), list, 1, [](const nlohmann::json& old) {
    std::vector<std::string> taken;
    return takeStrings(old, taken);
  });
}
