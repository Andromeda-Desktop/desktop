#include "config/config_types.h"

#include "config/schema/ranges.h"
#include "core/input/key_modifiers.h"
#include "render/core/color.h"
#include "util/string_utils.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <stdexcept>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {
  std::string colorSpecError(const std::string& raw, std::string_view context) {
    std::string message;
    if (!context.empty()) {
      message += context;
      message += ": ";
    }
    message += "invalid color value \"";
    message += raw;
    message += "\" (expected a color role token or hex color)";
    return message;
  }

  ColorSpec parseColorSpecString(const std::string& raw, std::string_view context) {
    const std::string trimmed = StringUtils::trim(raw);
    Color fixed;
    if (tryParseHexColor(trimmed, fixed)) {
      return fixedColorSpec(fixed);
    }
    if (auto role = colorRoleFromToken(trimmed)) {
      return colorSpecFromRole(*role);
    }
    throw std::runtime_error(colorSpecError(raw, context));
  }

} // namespace

std::vector<KeyChord> defaultKeybindSet(KeybindAction action) {
  switch (action) {
  case KeybindAction::Validate:
    return {
        {.sym = XKB_KEY_Return, .modifiers = 0},
        {.sym = XKB_KEY_KP_Enter, .modifiers = 0},
        {.sym = XKB_KEY_space, .modifiers = 0},
    };
  case KeybindAction::Cancel:
    return {{.sym = XKB_KEY_Escape, .modifiers = 0}};
  case KeybindAction::Left:
    return {{.sym = XKB_KEY_Left, .modifiers = 0}};
  case KeybindAction::Right:
    return {{.sym = XKB_KEY_Right, .modifiers = 0}};
  case KeybindAction::Up:
    return {{.sym = XKB_KEY_Up, .modifiers = 0}};
  case KeybindAction::Down:
    return {{.sym = XKB_KEY_Down, .modifiers = 0}};
  case KeybindAction::TabNext:
    return {{.sym = XKB_KEY_Tab, .modifiers = 0}};
  case KeybindAction::TabPrevious:
    return {{.sym = XKB_KEY_ISO_Left_Tab, .modifiers = KeyMod::Shift}};
  case KeybindAction::Delete:
    return {{.sym = XKB_KEY_Delete, .modifiers = 0}};
  case KeybindAction::Copy:
    return {{.sym = XKB_KEY_c, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::Save:
    return {{.sym = XKB_KEY_s, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::SelectAll:
    return {{.sym = XKB_KEY_a, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::CategoryNext:
    return {{.sym = XKB_KEY_Tab, .modifiers = KeyMod::Ctrl}};
  case KeybindAction::CategoryPrevious:
    return {{.sym = XKB_KEY_ISO_Left_Tab, .modifiers = KeyMod::Ctrl | KeyMod::Shift}};
  }
  return {};
}

bool widgetTypeReadsCapsuleRadius(std::string_view type) { return type == "taskbar" || type == "workspaces"; }

ColorSpec colorSpecFromConfigString(const std::string& raw, std::string_view context) {
  return parseColorSpecString(raw, context);
}

namespace {
  int colorByteForExport(float value) { return static_cast<int>(std::lround(std::clamp(value, 0.0F, 1.0F) * 255.0F)); }

  std::string colorToConfigString(const Color& color) {
    if (color.a >= 0.999F) {
      return formatRgbHex(color);
    }
    char buffer[16];
    std::snprintf(
        buffer, sizeof(buffer), "#%02X%02X%02X%02X", colorByteForExport(color.r), colorByteForExport(color.g),
        colorByteForExport(color.b), colorByteForExport(color.a)
    );
    return std::string(buffer);
  }
} // namespace

std::string colorSpecToConfigString(const ColorSpec& spec) {
  if (spec.role.has_value()) {
    return std::string(colorRoleToken(*spec.role));
  }
  Color color = spec.fixed;
  color.a *= spec.alpha;
  return colorToConfigString(color);
}

std::optional<HookKind> hookKindFromKey(std::string_view key) { return enumFromKey(kHookKinds, key); }

std::string_view hookKindKey(HookKind kind) {
  const std::string_view key = enumToKey(kHookKinds, kind);
  return key.empty() ? "unknown" : key;
}

bool outputMatchesSelector(const std::string& match, const WaylandOutput& output) {
  // Exact connector name match.
  if (!output.connectorName.empty() && match == output.connectorName) {
    return true;
  }

  // Each identity field is searched independently so selector semantics don't depend on
  // whether the compositor advertised output management, nor on any join order.
  return std::ranges::any_of(
      std::initializer_list{&output.description, &output.make, &output.model, &output.serialNumber},
      [&](const std::string* field) { return StringUtils::containsWholeToken(*field, match); }
  );
}
