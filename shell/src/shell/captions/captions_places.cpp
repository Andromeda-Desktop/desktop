#include "shell/captions/captions_places.h"

#include <nlohmann/json.hpp>

namespace captions_places {
  namespace {
    nlohmann::json parsed(std::string_view places) {
      auto json = nlohmann::json::parse(places, nullptr, false);
      return json.is_object() ? json : nlohmann::json::object();
    }
  } // namespace

  std::optional<Place> read(std::string_view places, std::string_view connector) {
    const nlohmann::json all = parsed(places);
    const auto place = all.find(connector);
    if (place == all.end() || !place->is_object()) {
      return std::nullopt;
    }
    const auto x = place->find("x");
    const auto y = place->find("y");
    if (x == place->end() || y == place->end() || !x->is_number_integer() || !y->is_number_integer()) {
      return std::nullopt;
    }
    return Place{.left = x->get<int>(), .bottom = y->get<int>()};
  }

  std::string with(std::string_view places, std::string_view connector, Place place) {
    nlohmann::json all = parsed(places);
    all[std::string(connector)] = {{"x", place.left}, {"y", place.bottom}};
    return all.dump();
  }
} // namespace captions_places
