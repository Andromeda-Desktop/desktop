#include "config/feature_values.h"

#include "config/feature_settings.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace andromeda::config {

  FeatureValues::FeatureValues(std::string_view section) {
    for (const FeatureSettings* feature : featureSettings()) {
      if (feature->section == section) {
        m_values.push_back({feature, feature->defaults()});
      }
    }
  }

  bool FeatureValues::operator==(const FeatureValues& other) const {
    return std::ranges::equal(m_values, other.m_values, [](const Value& a, const Value& b) {
      return a.feature == b.feature && a.feature->equal(a.settings, b.settings);
    });
  }

  std::size_t FeatureValues::indexOf(const std::type_info& type) const {
    const auto it =
        std::ranges::find_if(m_values, [&type](const Value& value) { return value.settings.type() == type; });
    if (it == m_values.end()) {
      throw std::logic_error(std::string("app/feature_list.cpp names no feature with the settings ") + type.name());
    }
    return static_cast<std::size_t>(it - m_values.begin());
  }

} // namespace andromeda::config
