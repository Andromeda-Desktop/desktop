#include "shell/settings/settings_registry_internal.h"
#include "config/app_icon_settings.h"

#include "bar/bar_settings_schema.h"
#include "config/config_types.h"
#include "config/schema/config_schema.h"
#include "config/schema/ranges.h"
#include "core/files/directory_scanner.h"
#include "core/log.h"
#include "core/process/process.h"
#include "i18n/i18n.h"
#include "launcher/panel_catalog.h"
#include "pipewire/sound_player.h"
#include "bar/widget_gesture.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/control_center/control_center_panel.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/color_spec_picker.h"
#include "wallpaper/wallpaper_paths.h"
#include "shell/osd/osd_settings_schema.h"
#include "shell/wallpaper/wallpaper_paths.h"
#include "system/sysmon_threshold_profile.h"
#include "system/system_font.h"
#include "theme/builtin_palettes.h"
#include "ui/app_icon_colorization.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "compositors/settings_control.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

namespace settings {
  using namespace registry_detail;

  namespace {
    // One Size slider: icons and text grow with the bar.
    void linkContentScale(SettingEntry& size, std::vector<std::string> scalePath) {
      std::get<SliderSetting>(size.control).linkedCommit = [scalePath](double thickness) {
        const double scale = std::clamp(thickness / static_cast<double>(Style::barThicknessDefault), 0.5, 4.0);
        return std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>{{scalePath, scale}};
      };
      size.linkedPaths = {std::move(scalePath)};
    }
  } // namespace

  void registry_detail::add_osd_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    const auto& env = ctx.env;
    auto& entries = ctx.entries;

    auto osdRows = generateSchemaEntries(osdSettingsSchema(), osdSettings(cfg), {"osd"}, &env);
    appendRow(entries, osdRows, "enabled");
    const std::size_t osdGatedStart = entries.size();
    appendRow(entries, osdRows, "position");
    // Gate every OSD entry after the master toggle on osd.enabled, preserving any per-entry visibility.
    for (std::size_t i = osdGatedStart; i < entries.size(); ++i) {
      SettingVisibility prev = std::move(entries[i].visibleWhen);
      entries[i].visibleWhen = prev
          ? SettingVisibility{[prev = std::move(prev)](const Config& c) { return osdSettings(c).enabled && prev(c); }}
          : SettingVisibility{[](const Config& c) { return osdSettings(c).enabled; }};
    }
  }

  void registry_detail::add_bar_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    auto& entries = ctx.entries;
    const auto& positionSelect = ctx.positionSelect;

    // Bar: register every configured bar so global search can surface settings from all of them.
    for (const auto& bar : bars(cfg)) {
      constexpr SettingsSection section = SettingsSection::Bar;
      const std::vector<std::string> root = {"bar", bar.name};
      auto path = [&](std::string key) {
        std::vector<std::string> p = root;
        p.push_back(std::move(key));
        return p;
      };
      auto barRows = generateSchemaEntries(barFieldsSchema(), bar, root);
      appendRow(entries, barRows, "enabled");
      entries.push_back(makeEntry(
          section, "general", tr("settings.schema.shared.position.label"),
          tr("settings.schema.bar.position.description"), path("position"), positionSelect(bar.position), "edge"
      ));
      appendRow(entries, barRows, "hide");
      appendRow(entries, barRows, "thickness");
      linkContentScale(entries.back(), path("scale"));
      for (const auto* key : {"islands", "show_tooltip", "start", "center", "end"}) {
        appendRow(entries, barRows, key);
      }
    }
  }

  void registry_detail::add_baroverrides_settings(RegistryContext& ctx) {
    using i18n::tr;
    const auto& cfg = ctx.cfg;
    auto& entries = ctx.entries;
    const auto& positionSelect = ctx.positionSelect;

    // Bar monitor overrides (all bars).
    for (const auto& bar : bars(cfg)) {
      for (const auto& ovr : bar.monitorOverrides) {
        constexpr SettingsSection section = SettingsSection::Bar;
        const std::vector<std::string> root = {"bar", bar.name, "monitor", ovr.match};
        auto monitorPath = [&](std::string key) {
          std::vector<std::string> p = root;
          p.push_back(std::move(key));
          return p;
        };

        const BarConfig resolved = resolveBarMonitorOverride(bar, ovr);
        auto ovrRows = generateSchemaEntries(barFieldsSchema(), resolved, root);
        appendRow(entries, ovrRows, "enabled");
        entries.push_back(makeEntry(
            section, "general", tr("settings.schema.shared.position.label"),
            tr("settings.schema.bar.position.description"), monitorPath("position"),
            positionSelect(ovr.position.value_or(bar.position)), "edge"
        ));
        appendRow(entries, ovrRows, "hide");
        appendRow(entries, ovrRows, "thickness");
        linkContentScale(entries.back(), monitorPath("scale"));
        for (const auto* key : {"show_tooltip", "start", "center", "end"}) {
          appendRow(entries, ovrRows, key);
        }
      }
    }
  }

} // namespace settings
