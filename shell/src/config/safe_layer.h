#pragma once

#include "protocols/toml.h"

#include <functional>
#include <string>
#include <utility>

// Safe mode's hold on the settings (app/safe_mode.h): what a ConfigService makes of the merged files before it reads
// them, and which part of the settings it must not write meanwhile. Set once at the start of the shell, before the
// first ConfigService; every other process leaves it empty.
namespace safe_layer {

  struct Layer {
    // The settings in effect, from the user's merged ones.
    std::function<toml::table(const toml::table& user)> apply;
    // The part of a settings table that is out of effect. A change there would be made without seeing it, on top of
    // defaults, and would lose what the user has.
    std::function<toml::table(const toml::table& table)> hidden;
    // A directory of this session to use as the settings directory, for files that stop whoever reads them. Empty: the
    // user's own are read.
    std::string scratch;
  };

  namespace detail {
    inline Layer gLayer;
  }

  [[nodiscard]] inline bool active() { return static_cast<bool>(detail::gLayer.apply); }
  [[nodiscard]] inline const Layer& layer() { return detail::gLayer; }
  inline void set(Layer layer) { detail::gLayer = std::move(layer); }

} // namespace safe_layer
