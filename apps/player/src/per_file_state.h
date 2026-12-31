#pragma once

#include "app/state_store.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

// Resume places, subtitle delays and lyrics shifts: one entry per file under one key of the player's state.
inline constexpr std::size_t kMostPerFile = 1000;

// When each watched file was last watched, by the name of its entries.
using WatchedAt = std::map<std::string, std::int64_t>;

// Writes `value` at "/<map>/<file>"; null takes the entry away. Past kMostPerFile the files used longest ago go, never
// the one written: by `watched`, else by the file's resume place; a file neither knows goes first, in key order.
inline void keepPerFile(StateStore& state, const std::string& pointer, nlohmann::json value,
                        const std::function<WatchedAt()>& watched) {
  const nlohmann::json::json_pointer at(pointer);
  if (value.is_null()) {
    state.erase(pointer);
  } else {
    state.set(pointer, std::move(value));
  }
  const auto map = at.parent_pointer();
  if (!state.data().contains(map) || !state.data().at(map).is_object()) {
    return;
  }
  std::vector<std::string> nulls; // written by earlier versions
  std::vector<std::string> others;
  for (const auto& [file, entry] : state.data().at(map).items()) {
    if (entry.is_null()) {
      nulls.push_back(file);
    } else if (file != at.back()) {
      others.push_back(file);
    }
  }
  const std::size_t held = state.data().at(map).size() - nulls.size();
  for (const std::string& file : nulls) {
    state.erase((map / file).to_string());
  }
  if (held <= kMostPerFile) {
    return;
  }
  const WatchedAt seen = watched();
  std::vector<std::pair<std::int64_t, std::string>> used;
  used.reserve(others.size());
  for (std::string& file : others) {
    const auto known = seen.find(file);
    const std::int64_t when =
        known != seen.end() ? known->second : state.get<std::int64_t>("/resume/" + file + "/at", 0);
    used.emplace_back(when, std::move(file));
  }
  std::ranges::sort(used);
  for (std::size_t i = 0; i < held - kMostPerFile && i < used.size(); ++i) {
    state.erase((map / used[i].second).to_string());
  }
}
