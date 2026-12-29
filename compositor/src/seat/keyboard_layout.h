#pragma once

#include "settings/input_settings.h"

#include <optional>
#include <string>
#include <string_view>
#include <xkbcommon/xkbcommon.h>

namespace andromeda {

  [[nodiscard]] std::optional<xkb_layout_index_t> layoutGroupNamed(xkb_keymap* keymap, std::string_view name);

  // Find the target group with the same XKB layout name as sourceGroup.
  // Nullopt keeps deliberately different per-device layout vocabularies apart.
  [[nodiscard]] std::optional<xkb_layout_index_t>
  matchingLayoutGroup(xkb_keymap* target, xkb_keymap* source, xkb_layout_index_t sourceGroup);

  // The group a lock screen starts with: `preferred`, or the first one that types Latin letters when it types none, so
  // a password goes in as it was set. `preferred` again when no group types them.
  [[nodiscard]] xkb_layout_index_t passwordLayoutGroup(xkb_keymap* keymap, xkb_layout_index_t preferred);

  // XKB rule names a keymap is compiled from. An empty field leaves it to libxkbcommon's default.
  struct XkbNames {
    std::string layout;
    std::string variant;
    std::string options;
    std::string model;
    [[nodiscard]] bool empty() const { return layout.empty() && variant.empty() && options.empty() && model.empty(); }
    bool operator==(const XkbNames&) const = default;
  };

  // A device rule's XKB keys over [input.keyboard]. When that leaves all four empty, the system keymap applies.
  [[nodiscard]] XkbNames
  resolveXkbNames(const InputSettings::Keyboard& keyboard, const InputSettings::Device* device, const XkbNames& system);
  // Whether any keyboard, with or without a device rule, resolves to the system keymap.
  [[nodiscard]] bool usesSystemXkbNames(const InputSettings& input);

} // namespace andromeda
