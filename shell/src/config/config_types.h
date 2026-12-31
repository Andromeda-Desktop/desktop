#pragma once

#include "config/feature_values.h"

#include <memory>
#include <tuple>

// [shell]. Every key and every table in it belongs to a feature.
struct ShellConfig {
  andromeda::config::FeatureValues features{"shell"};

  bool operator==(const ShellConfig&) const = default;
};

// The settings in effect. A feature reads its own through the function its settings header declares; a new setting
// changes that header, never this one, which most of the shell includes.
struct Config {
  ShellConfig shell;
  andromeda::config::FeatureValues features{""}; // the features whose section is at the root
};

// Which top-level config sections changed across a reload. Default-constructed
// to all-true (conservative: "assume everything changed") so any path that does
// not compute a precise diff still fans the reload out to every subscriber.
struct ConfigChangeSet {
  andromeda::config::FeatureChanges features; // at the root or in [shell]

  // The config before this reload and the one in effect; `before` is null when everything counts as changed.
  std::shared_ptr<const Config> before = nullptr;
  const Config* after = nullptr;

  // Throws std::logic_error when no feature declares `Settings`.
  template <typename Settings> [[nodiscard]] bool changed() const { return features.changed<Settings>(); }
  // Whether `select` gives another value than before. It returns a std::tie of members, so nothing is copied.
  template <typename Select> [[nodiscard]] bool changed(Select select) const {
    return before == nullptr || select(*before) != select(*after);
  }
};

// Per-section diff using the same comparison semantics as configEqual()
// (widgets/desktop widgets get their specialized comparators). Implemented
// in config_overrides.cpp alongside those comparators.
[[nodiscard]] ConfigChangeSet computeConfigChangeSet(const Config& prev, const Config& next);
