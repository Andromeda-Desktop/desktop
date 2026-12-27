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
    [[nodiscard]] std::span<const Value> values() const noexcept { return m_values; }

    bool operator==(const FeatureValues& other) const;

  private:
    [[nodiscard]] std::size_t indexOf(const std::type_info& type) const;

    std::vector<Value> m_values;
  };

  // Which features' settings differ between two loads: those of the root and of [shell].
  class FeatureChanges {
  public:
    // Each feature counts as changed: before the first load there is nothing to compare with.
    FeatureChanges();
    FeatureChanges(
        const FeatureValues& rootBefore, const FeatureValues& rootAfter, const FeatureValues& shellBefore,
        const FeatureValues& shellAfter
    );

    // Throws std::logic_error when no feature of either section declares `Settings`.
    template <typename Settings> [[nodiscard]] bool changed() const { return changed(typeid(Settings)); }
    [[nodiscard]] bool any() const noexcept;
    // The table keys of the changed features.
    [[nodiscard]] std::vector<std::string_view> changedKeys() const;

  private:
    struct Entry {
      const FeatureSettings* feature;
      const std::type_info* settings;
      bool changed;
    };

    // `before` holds the same section as `after`; null: every feature of `after` counts as changed.
    void compare(const FeatureValues* before, const FeatureValues& after);
    [[nodiscard]] bool changed(const std::type_info& type) const;

    std::vector<Entry> m_entries;
  };

} // namespace andromeda::config
