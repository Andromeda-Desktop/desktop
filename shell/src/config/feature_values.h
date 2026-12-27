#pragma once

#include <any>
#include <cstddef>
#include <span>
#include <string_view>
#include <typeinfo>
#include <vector>

namespace andromeda::config {

  struct FeatureSettings;

  // The settings of every feature that keeps a table inside one section, or at the root (""), each in the type its
  // feature declares (feature_settings.h). The store copies and compares them without knowing the types. 500 files include this header
  // through config_types.h: it stays free of toml++ and of the schema.
  class FeatureValues {
  public:
    struct Value {
      const FeatureSettings* feature;
      std::any settings;
    };

    // Each feature of `section` at its defaults.
    explicit FeatureValues(std::string_view section);

    // Throws std::logic_error when no feature of the section declares `Settings`. An assignment ends the references.
    template <typename Settings> [[nodiscard]] const Settings& get() const {
      return *std::any_cast<Settings>(&m_values[indexOf(typeid(Settings))].settings);
    }
    template <typename Settings> [[nodiscard]] Settings& get() {
      return *std::any_cast<Settings>(&m_values[indexOf(typeid(Settings))].settings);
    }

    [[nodiscard]] std::span<Value> values() noexcept { return m_values; }

    bool operator==(const FeatureValues& other) const;

  private:
    [[nodiscard]] std::size_t indexOf(const std::type_info& type) const;

    std::vector<Value> m_values;
  };

} // namespace andromeda::config
