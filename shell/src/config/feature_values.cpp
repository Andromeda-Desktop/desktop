#include "config/feature_values.h"

#include "config/feature_settings.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace andromeda::config {

  namespace {

    std::logic_error noSuchFeature(const std::type_info& type) {
      return std::logic_error(std::string("app/feature_list.cpp names no feature with the settings ") + type.name());
    }

  } // namespace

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
      throw noSuchFeature(type);
    }
    return static_cast<std::size_t>(it - m_values.begin());
  }

  FeatureChanges::FeatureChanges() {
    compare(nullptr, FeatureValues(""));
    compare(nullptr, FeatureValues("shell"));
  }

  FeatureChanges::FeatureChanges(
      const FeatureValues& rootBefore, const FeatureValues& rootAfter, const FeatureValues& shellBefore,
      const FeatureValues& shellAfter
  ) {
    compare(&rootBefore, rootAfter);
    compare(&shellBefore, shellAfter);
  }

  void FeatureChanges::compare(const FeatureValues* before, const FeatureValues& after) {
    const auto values = after.values();
    for (std::size_t i = 0; i < values.size(); ++i) {
      const auto& [feature, settings] = values[i];
      const bool differs = before == nullptr || !feature->equal(before->values()[i].settings, settings);
      m_entries.push_back({.feature = feature, .settings = &settings.type(), .changed = differs});
    }
  }

  bool FeatureChanges::changed(const std::type_info& type) const {
    const auto it =
        std::ranges::find_if(m_entries, [&type](const Entry& entry) { return *entry.settings == type; });
    if (it == m_entries.end()) {
      throw noSuchFeature(type);
    }
    return it->changed;
  }

  bool FeatureChanges::any() const noexcept { return std::ranges::any_of(m_entries, &Entry::changed); }

  std::vector<std::string_view> FeatureChanges::changedKeys() const {
    std::vector<std::string_view> keys;
    for (const Entry& entry : m_entries) {
      if (entry.changed) {
        keys.push_back(entry.feature->table.key);
      }
    }
    return keys;
  }

} // namespace andromeda::config
