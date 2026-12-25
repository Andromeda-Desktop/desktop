#include "shell/osd/accessibility_osd.h"

#include "desktop-unstable-v1-client-protocol.h"
#include "i18n/i18n.h"
#include "shell/osd/osd_overlay.h"

#include <array>

namespace {

  struct Feature {
    std::uint32_t bit;
    const char* key;
    const char* label;
    const char* icon;
  };

  constexpr std::array kFeatures{
      Feature{
          DSK_SHELL_V1_ACCESSIBILITY_FEATURE_STICKY_KEYS, "input.accessibility.sticky_keys",
          "settings.schema.andromeda.input-accessibility-sticky-keys.label", "keyboard"
      },
      Feature{
          DSK_SHELL_V1_ACCESSIBILITY_FEATURE_SLOW_KEYS, "input.accessibility.slow_keys",
          "settings.schema.andromeda.input-accessibility-slow-keys.label", "keyboard"
      },
      Feature{
          DSK_SHELL_V1_ACCESSIBILITY_FEATURE_BOUNCE_KEYS, "input.accessibility.bounce_keys",
          "settings.schema.andromeda.input-accessibility-bounce-keys.label", "keyboard"
      },
      Feature{
          DSK_SHELL_V1_ACCESSIBILITY_FEATURE_MOUSE_KEYS, "input.accessibility.mouse_keys",
          "settings.schema.andromeda.input-accessibility-mouse-keys.label", "mouse"
      },
  };

  OsdContent content(const Feature& feature, bool enabled) {
    return OsdContent{
        .kind = OsdKind::Accessibility,
        .icon = feature.icon,
        .value = accessibilityNotice(feature.bit, enabled),
        .showProgress = false,
        .inactive = !enabled,
    };
  }

} // namespace

std::string accessibilityNotice(std::uint32_t feature, bool enabled) {
  for (const Feature& candidate : kFeatures) {
    if (candidate.bit == feature) {
      return i18n::tr(enabled ? "osd.accessibility.on" : "osd.accessibility.off", "name", i18n::tr(candidate.label));
    }
  }
  return {};
}

void showAccessibilityOsd(
    OsdOverlay& overlay, std::uint32_t feature, bool enabled,
    std::function<void(const std::string& key, const std::string& value)> write
) {
  for (const Feature& candidate : kFeatures) {
    if (candidate.bit != feature) {
      continue;
    }
    OsdContent shown = content(candidate, enabled);
    shown.undo = [&overlay, &candidate, enabled, write = std::move(write)] {
      write(candidate.key, enabled ? "false" : "true");
      overlay.show(content(candidate, !enabled));
    };
    overlay.show(shown);
    return;
  }
}
