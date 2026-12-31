#include "shell/desktop_layer/desktop_icon_places.h"

#include "protocols/async_file_writer.h"
#include "util/json_text.h"

#include <fstream>
#include <nlohmann/json.hpp>

namespace desktop_icon_places {
  namespace {
    // A queued save wins over the disk: a save rewrites the whole file from what it reads.
    nlohmann::json readJson(const std::filesystem::path& file) {
      if (const auto pending = andromeda::pendingFileText(file)) {
        return nlohmann::json::parse(*pending, nullptr, false);
      }
      std::ifstream in(file);
      return nlohmann::json::parse(in, nullptr, false);
    }

    bool isPlace(const nlohmann::json& place) {
      return place.is_array() && place.size() >= 2 && place[0].is_number_integer() && place[1].is_number_integer();
    }
  } // namespace

  void trim(Places& places, const std::set<std::string>& present) {
    for (auto it = places.slots.begin(); it != places.slots.end() && places.slots.size() > kMostPlaces;) {
      if (present.contains(it->first)) {
        ++it;
        continue;
      }
      places.freeAt.erase(it->first);
      it = places.slots.erase(it);
    }
  }

  Places read(const std::filesystem::path& file, const std::string& output) {
    Places places;
    const auto json = readJson(file);
    const auto held = json.is_object() ? json.find(output) : json.end();
    if (!json.is_object() || held == json.end() || !held->is_object()) {
      return places;
    }
    for (const auto& [name, place] : held->items()) {
      if (isPlace(place)) {
        places.slots[name] = {.column = place[0].get<int>(), .row = place[1].get<int>()};
        if (place.size() >= 4 && place[2].is_number() && place[3].is_number()) {
          places.freeAt[name] = {place[2].get<float>(), place[3].get<float>()};
        }
      }
    }
    return places;
  }

  void write(const std::filesystem::path& file, const std::string& output, const Places& places) {
    auto json = readJson(file);
    if (!json.is_object()) {
      json = nlohmann::json::object();
    }
    auto& held = json[output];
    auto next = nlohmann::json::object();
    if (held.is_object()) {
      for (const auto& [name, place] : held.items()) {
        if (!isPlace(place)) {
          next[name] = place;
        }
      }
    }
    for (const auto& [name, slot] : places.slots) {
      auto place = nlohmann::json::array({slot.column, slot.row});
      if (const auto free = places.freeAt.find(name); free != places.freeAt.end()) {
        place.push_back(free->second.first);
        place.push_back(free->second.second);
      }
      // A newer version's elements stay at their positions, after the four of this one.
      if (held.is_object() && held.contains(name) && held[name].is_array() && held[name].size() > 4) {
        while (place.size() < 4) {
          place.push_back(nullptr);
        }
        for (std::size_t i = 4; i < held[name].size(); ++i) {
          place.push_back(held[name][i]);
        }
      }
      next[name] = std::move(place);
    }
    held = std::move(next);
    andromeda::writeFileAsync(
        file, jsonText(json, 2) + '\n',
        [output](const std::filesystem::path& target, const std::string& text) {
          const andromeda::StateFile state(target);
          // Judged here, on the bytes that are about to be replaced.
          if (const auto old = state.read(); old && !old->empty()) {
            const auto was = nlohmann::json::parse(*old, nullptr, false);
            if (!was.is_object() || (was.contains(output) && !was[output].is_object())) {
              state.damaged("it does not hold the places of the icons");
            }
          }
          return state.write(text, {.synced = true});
        }
    );
  }
} // namespace desktop_icon_places
