#include "input/keyboard_layout.h"

#include <algorithm>

namespace andromeda {
  namespace {

    // Whether some key types a plain "a" in `group`. Every Latin layout has one, wherever it puts it.
    bool typesLatin(xkb_keymap* keymap, xkb_layout_index_t group) {
      const xkb_keycode_t last = xkb_keymap_max_keycode(keymap);
      for (xkb_keycode_t key = xkb_keymap_min_keycode(keymap); key <= last; ++key) {
        // A key with fewer groups answers for another one.
        if (group >= xkb_keymap_num_layouts_for_key(keymap, key)) {
          continue;
        }
        const xkb_keysym_t* keysyms = nullptr;
        if (xkb_keymap_key_get_syms_by_level(keymap, key, group, 0, &keysyms) == 1 && keysyms[0] == XKB_KEY_a) {
          return true;
        }
      }
      return false;
    }

  } // namespace

  xkb_layout_index_t passwordLayoutGroup(xkb_keymap* keymap, xkb_layout_index_t preferred) {
    if (keymap == nullptr || typesLatin(keymap, preferred)) {
      return preferred;
    }
    const xkb_layout_index_t count = xkb_keymap_num_layouts(keymap);
    for (xkb_layout_index_t group = 0; group < count; ++group) {
      if (typesLatin(keymap, group)) {
        return group;
      }
    }
    return preferred;
  }

  std::optional<xkb_layout_index_t> layoutGroupNamed(xkb_keymap* keymap, std::string_view name) {
    if (keymap == nullptr || name.empty()) {
      return std::nullopt;
    }
    const xkb_layout_index_t count = xkb_keymap_num_layouts(keymap);
    for (xkb_layout_index_t group = 0; group < count; ++group) {
      const char* candidate = xkb_keymap_layout_get_name(keymap, group);
      if (candidate != nullptr && candidate == name) {
        return group;
      }
    }
    return std::nullopt;
  }

  std::optional<xkb_layout_index_t>
  matchingLayoutGroup(xkb_keymap* target, xkb_keymap* source, xkb_layout_index_t sourceGroup) {
    if (target == nullptr || source == nullptr || sourceGroup >= xkb_keymap_num_layouts(source)) {
      return std::nullopt;
    }
    const char* sourceName = xkb_keymap_layout_get_name(source, sourceGroup);
    if (sourceName == nullptr) {
      return std::nullopt;
    }
    return layoutGroupNamed(target, sourceName);
  }

  const InputSettings::Device* InputSettings::findDevice(std::string_view name) const {
    const auto found = std::ranges::find_if(devices, [name](const Device& device) { return device.name == name; });
    return found == devices.end() ? nullptr : &*found;
  }

  XkbNames resolveXkbNames(
      const InputSettings::Keyboard& keyboard, const InputSettings::Device* device, const XkbNames& system
  ) {
    XkbNames names{
        .layout = device != nullptr && device->layout ? *device->layout : keyboard.layout,
        .variant = device != nullptr && device->variant ? *device->variant : keyboard.variant,
        .options = device != nullptr && device->options ? *device->options : keyboard.options,
        .model = device != nullptr && device->model ? *device->model : keyboard.model,
    };
    return names.empty() ? system : names;
  }

  bool usesSystemXkbNames(const InputSettings& input) {
    if (resolveXkbNames(input.keyboard, nullptr, {}).empty()) {
      return true;
    }
    return std::ranges::any_of(input.devices, [&input](const InputSettings::Device& device) {
      return resolveXkbNames(input.keyboard, &device, {}).empty();
    });
  }

} // namespace andromeda
