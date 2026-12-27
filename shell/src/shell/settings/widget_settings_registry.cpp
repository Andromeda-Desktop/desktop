#include "shell/settings/widget_settings_registry.h"

#include "config/island_lanes.h"
#include "config/schema/ranges.h"
#include "i18n/i18n.h"
#include "scripting/plugin_i18n.h"
#include "scripting/plugin_panel_shell.h"
#include "scripting/plugin_registry.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/bar/widgets/active_window_widget_definition.h"
#include "shell/bar/widgets/battery_widget_definition.h"
#include "shell/bar/widgets/bluetooth_widget_definition.h"
#include "shell/bar/widgets/brightness_widget_definition.h"
#include "shell/bar/widgets/clipboard_widget_definition.h"
#include "shell/bar/widgets/clock_widget_definition.h"
#include "shell/bar/widgets/control_center_widget_definition.h"
#include "shell/bar/widgets/keyboard_layout_widget_definition.h"
#include "shell/bar/widgets/launcher_widget_definition.h"
#include "shell/bar/widgets/stats_widget_definition.h"
#include "shell/bar/widgets/live_pill_widget_definition.h"
#include "shell/bar/widgets/lock_keys_widget_definition.h"
#include "shell/bar/widgets/media_widget_definition.h"
#include "shell/bar/widgets/network_widget_definition.h"
#include "shell/bar/widgets/nightlight_widget_definition.h"
#include "shell/bar/widgets/notification_widget_definition.h"
#include "shell/bar/widgets/on_screen_keyboard_widget_definition.h"
#include "shell/bar/widgets/power_profile_widget_definition.h"
#include "shell/bar/widgets/privacy_widget_definition.h"
#include "shell/bar/widgets/screenshot_widget_definition.h"
#include "shell/bar/widgets/session_widget_definition.h"
#include "shell/bar/widgets/settings_widget_definition.h"
#include "shell/bar/widgets/shelf_widget_definition.h"
#include "shell/bar/widgets/spacer_widget_definition.h"
#include "shell/bar/widgets/taskbar_widget_definition.h"
#include "shell/bar/widgets/tray_widget_definition.h"
#include "shell/bar/widgets/volume_widget_definition.h"
#include "shell/bar/widgets/weather_widget_definition.h"
#include "shell/bar/widgets/workspaces_widget_definition.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace settings {
  namespace schema = andromeda::config::schema;

  // File/Folder/Glyph carry a String value; Select an Enum; ColorSpec a Color; the rest map 1:1.
  schema::WidgetSettingType schemaTypeForControl(WidgetControlKind control) {
    switch (control) {
    case WidgetControlKind::Bool:
      return schema::WidgetSettingType::Bool;
    case WidgetControlKind::Int:
      return schema::WidgetSettingType::Int;
    case WidgetControlKind::Double:
      return schema::WidgetSettingType::Double;
    case WidgetControlKind::OptionalDouble:
      return schema::WidgetSettingType::OptionalDouble;
    case WidgetControlKind::String:
    case WidgetControlKind::File:
    case WidgetControlKind::Folder:
    case WidgetControlKind::Glyph:
      return schema::WidgetSettingType::String;
    case WidgetControlKind::StringList:
      return schema::WidgetSettingType::StringList;
    case WidgetControlKind::StringMap:
      return schema::WidgetSettingType::StringMap;
    case WidgetControlKind::Select:
      return schema::WidgetSettingType::Enum;
    case WidgetControlKind::ColorSpec:
      return schema::WidgetSettingType::Color;
    }
    return schema::WidgetSettingType::String;
  }

  namespace {

    using i18n::tr;

    std::optional<scripting::ResolvedPluginEntry>
    resolvePluginWidget(std::string_view type, scripting::PluginRegistry* pluginRegistry = nullptr);

    struct TypedWidgetDefinitionProjection {
      std::string_view (*type)();
      schema::WidgetSettingSchema (*schemaFields)();
      std::vector<WidgetSettingSpec> (*presentedSettingSpecs)();
      const std::vector<noctalia::bar::WidgetCommonSettingOverride>& (*commonOverrides)();
      std::string (*glyph)(const WidgetConfig* config);
      std::optional<std::string> (*validateConfig)(const WidgetConfig* config);
    };

    template <auto DefinitionAccessor> auto resolveProjectedOptions(const WidgetConfig* config) {
      const auto& definition = DefinitionAccessor();
      if constexpr (requires { definition.resolve(config, definition.type); }) {
        return definition.resolve(config, definition.type);
      } else {
        using Definition = std::remove_cvref_t<decltype(definition)>;
        return definition.resolve(config, definition.type, typename Definition::ContextType{});
      }
    }

    template <auto DefinitionAccessor> constexpr TypedWidgetDefinitionProjection projectWidgetDefinition() {
      return TypedWidgetDefinitionProjection{
          .type = [] { return DefinitionAccessor().type; },
          .schemaFields = [] { return DefinitionAccessor().schemaFields(); },
          .presentedSettingSpecs = [] { return DefinitionAccessor().presentedSettingSpecs(); },
          .commonOverrides = [] -> const std::vector<noctalia::bar::WidgetCommonSettingOverride>& {
            return DefinitionAccessor().commonOverrides;
          },
          .glyph = [](const WidgetConfig* config) -> std::string {
            const auto& definition = DefinitionAccessor();
            return definition.glyph ? definition.glyph(resolveProjectedOptions<DefinitionAccessor>(config))
                                    : std::string{};
          },
          .validateConfig = [](const WidgetConfig* config) -> std::optional<std::string> {
            const auto& definition = DefinitionAccessor();
            return definition.validateOptions
                ? definition.validateOptions(resolveProjectedOptions<DefinitionAccessor>(config))
                : std::nullopt;
          },
      };
    }

    constexpr std::array kTypedWidgetDefinitions{
        projectWidgetDefinition<activeWindowWidgetDefinition>(),
        projectWidgetDefinition<batteryWidgetDefinition>(),
        projectWidgetDefinition<bluetoothWidgetDefinition>(),
        projectWidgetDefinition<brightnessWidgetDefinition>(),
        projectWidgetDefinition<clipboardWidgetDefinition>(),
        projectWidgetDefinition<onScreenKeyboardWidgetDefinition>(),
        projectWidgetDefinition<clockWidgetDefinition>(),
        projectWidgetDefinition<controlCenterWidgetDefinition>(),
        projectWidgetDefinition<keyboardLayoutWidgetDefinition>(),
        projectWidgetDefinition<launcherWidgetDefinition>(),
        projectWidgetDefinition<liveAheadWidgetDefinition>(),
        projectWidgetDefinition<liveLeftWidgetDefinition>(),
        projectWidgetDefinition<lockKeysWidgetDefinition>(),
        projectWidgetDefinition<mediaWidgetDefinition>(),
        projectWidgetDefinition<networkWidgetDefinition>(),
        projectWidgetDefinition<nightlightWidgetDefinition>(),
        projectWidgetDefinition<notificationWidgetDefinition>(),
        projectWidgetDefinition<powerProfileWidgetDefinition>(),
        projectWidgetDefinition<privacyWidgetDefinition>(),
        projectWidgetDefinition<screenshotWidgetDefinition>(),
        projectWidgetDefinition<sessionWidgetDefinition>(),
        projectWidgetDefinition<settingsWidgetDefinition>(),
        projectWidgetDefinition<shelfWidgetDefinition>(),
        projectWidgetDefinition<spacerWidgetDefinition>(),
        projectWidgetDefinition<statsWidgetDefinition>(),
        projectWidgetDefinition<taskbarWidgetDefinition>(),
        projectWidgetDefinition<trayWidgetDefinition>(),
        projectWidgetDefinition<volumeWidgetDefinition>(),
        projectWidgetDefinition<weatherWidgetDefinition>(),
        projectWidgetDefinition<workspacesWidgetDefinition>(),
    };

    const TypedWidgetDefinitionProjection* findTypedWidgetDefinitionProjection(std::string_view type) {
      const auto* projection =
          std::ranges::find_if(kTypedWidgetDefinitions, [type](const TypedWidgetDefinitionProjection& candidate) {
            return candidate.type() == type;
          });
      return projection != kTypedWidgetDefinitions.end() ? &*projection : nullptr;
    }

    // Applies a definition's common-setting overrides. A key that names no common
    // setting is a definition bug, not a silent no-op.
    void applyCommonOverrides(
        std::vector<WidgetSettingSpec>& commonSpecs,
        const std::vector<noctalia::bar::WidgetCommonSettingOverride>& overrides, std::string_view type
    ) {
      for (const auto& entry : overrides) {
        const auto spec = std::ranges::find_if(commonSpecs, [&entry](const WidgetSettingSpec& candidate) {
          return candidate.schema.key == entry.key;
        });
        if (spec == commonSpecs.end()) {
          throw std::logic_error(
              std::format("widget definition '{}' overrides unknown common setting '{}'", type, entry.key)
          );
        }
        if (entry.defaultValue.has_value()) {
          spec->schema.defaultValue = *entry.defaultValue;
        }
      }
    }

    struct WidgetSheetRule {
      std::string_view type;
      std::string_view key;
      bool caption = false; // the label alone is unclear, so the row shows the description
    };

    // The options each widget's sheet offers, in order; every other key is a config-file setting.
    constexpr auto kWidgetSheetRules = std::to_array<WidgetSheetRule>({
        {"active_window", "display", true},
        {"active_window", "title_scroll"},
        {"active_window", "show_empty_label"},
        {"battery", "device"},
        {"battery", "display_mode"},
        {"battery", "label_content"},
        {"battery", "show_label"},
        {"battery", "hide_when_full"},
        {"battery", "hide_when_plugged"},
        {"bluetooth", "show_label"},
        {"bluetooth", "hide_when_adapter_off"},
        {"bluetooth", "hide_when_no_connected_device"},
        {"brightness", "show_label"},
        {"brightness", "show_when_unavailable"},
        {"clipboard", "glyph"},
        {"clock", "display"},
        {"clock", "format", true},
        {"clock", "timezone", true},
        {"clock", "follow_time_format"},
        {"control-center", "glyph"},
        {"keyboard_layout", "display"},
        {"keyboard_layout", "show_label"},
        {"keyboard_layout", "hide_when_single_layout"},
        {"launcher", "glyph"},
        {"live_ahead", "show_events"},
        {"live_ahead", "show_codes"},
        {"live_ahead", "show_downloads"},
        {"live_ahead", "show_song"},
        {"live_ahead", "show_files"},
        {"live_ahead", "show_weather"},
        {"live_left", "show_files"},
        {"live_left", "show_downloads"},
        {"live_left", "show_song"},
        {"live_left", "show_codes"},
        {"live_left", "show_weather"},
        {"lock_keys", "display"},
        {"lock_keys", "show_caps_lock"},
        {"lock_keys", "show_num_lock"},
        {"lock_keys", "show_scroll_lock"},
        {"lock_keys", "hide_when_off"},
        {"media", "album_art_only"},
        {"media", "hide_album_art"},
        {"media", "hide_artist"},
        {"media", "artist_first"},
        {"media", "show_progress"},
        {"media", "title_scroll"},
        {"media", "hide_when_no_media"},
        {"media", "hide_when_idle"},
        {"network", "show_label"},
        {"network", "show_vpn_label"},
        {"network", "vpn_status", true},
        {"notifications", "show_count"},
        {"notifications", "hide_when_no_unread"},
        {"privacy", "hide_inactive"},
        {"screenshot", "glyph"},
        {"shelf", "glyph"},
        {"session", "glyph"},
        {"settings", "glyph"},
        {"spacer", "length"},
        {"stats", "values"},
        {"taskbar", "pinned"},
        {"taskbar", "show_running"},
        {"taskbar", "combine_apps", true},
        {"taskbar", "group_by_workspace"},
        {"taskbar", "only_active_workspace"},
        {"taskbar", "show_all_outputs"},
        {"taskbar", "show_window_title"},
        {"taskbar", "window_previews"},
        {"taskbar", "show_active_indicator"},
        {"tray", "bar_slots", true},
        {"tray", "drawer"},
        {"tray", "hidden", true},
        {"tray", "pinned", true},
        {"tray", "hide_passive"},
        {"volume", "device"},
        {"volume", "show_label"},
        {"volume", "hide_when_inactive"},
        {"weather", "show_temperature"},
        {"weather", "show_condition"},
        {"workspaces", "style", true},
        {"workspaces", "show_labels"},
        {"workspaces", "label_source"},
        {"workspaces", "labels_only_when_occupied"},
        {"workspaces", "show_icons"},
        {"workspaces", "hide_when_empty"},
        {"workspaces", "show_all_outputs"},
    });

    constexpr std::array<std::string_view, 3> kWidgetSheetLookKeys{"scale", "color", "capsule"};

    const std::vector<WidgetTypeSpec> kWidgetTypeSpecs = {
        {.type = "active_window", .labelKey = "settings.widgets.types.active-window", .glyph = "app-window"},
        {.type = "battery", .labelKey = "settings.widgets.types.battery", .glyph = "battery-4"},
        {.type = "bluetooth", .labelKey = "settings.widgets.types.bluetooth", .glyph = "bluetooth"},
        {.type = "brightness", .labelKey = "settings.widgets.types.brightness", .glyph = "brightness-high"},
        {.type = "clock", .labelKey = "settings.widgets.types.clock", .glyph = "clock"},
        {.type = "control-center", .labelKey = "settings.widgets.types.control-center", .glyph = "andromeda-logo"},
        {.type = "clipboard", .labelKey = "settings.widgets.types.clipboard", .glyph = "clipboard"},
        {.type = "keyboard_layout", .labelKey = "settings.widgets.types.keyboard-layout", .glyph = "keyboard"},
        {.type = "launcher", .labelKey = "settings.widgets.types.launcher", .glyph = "search"},
        {.type = "live_ahead", .labelKey = "settings.widgets.types.live-ahead", .glyph = "calendar-event"},
        {.type = "live_capsules", .labelKey = "settings.widgets.types.live-capsules", .glyph = "activity"},
        {.type = "live_left", .labelKey = "settings.widgets.types.live-left", .glyph = "history"},
        {.type = "live_places", .labelKey = "settings.widgets.types.live-places", .glyph = "activity"},
        {.type = "lock_keys", .labelKey = "settings.widgets.types.lock-keys", .glyph = "lock"},
        {.type = "media", .labelKey = "settings.widgets.types.media", .glyph = "disc"},
        {.type = "network", .labelKey = "settings.widgets.types.network", .glyph = "wifi-off"},
        {.type = "nightlight", .labelKey = "settings.widgets.types.nightlight", .glyph = "nightlight-off"},
        {.type = "notifications", .labelKey = "settings.widgets.types.notifications", .glyph = "bell"},
        {.type = "on_screen_keyboard", .labelKey = "settings.widgets.types.on-screen-keyboard", .glyph = "keyboard"},
        {.type = "phone", .labelKey = "settings.widgets.types.phone", .glyph = "device-mobile"},
        {.type = "power_profile", .labelKey = "settings.widgets.types.power-profile", .glyph = "balanced"},
        {.type = "privacy", .labelKey = "settings.widgets.types.privacy", .glyph = "shield-lock"},
        {.type = "screenshot", .labelKey = "settings.widgets.types.screenshot", .glyph = "screenshot"},
        {.type = "shelf", .labelKey = "settings.widgets.types.shelf", .glyph = "stack-2"},
        {.type = "session", .labelKey = "settings.widgets.types.session", .glyph = "shutdown"},
        {.type = "settings", .labelKey = "settings.widgets.types.settings", .glyph = "settings"},
        {.type = "spacer", .labelKey = "settings.widgets.types.spacer", .glyph = "arrows-horizontal"},
        {.type = "stats", .labelKey = "settings.widgets.types.stats", .glyph = "activity"},
        {.type = "taskbar", .labelKey = "settings.widgets.types.taskbar", .glyph = "apps"},
        {.type = "tray", .labelKey = "settings.widgets.types.tray", .glyph = "apps"},
        {.type = "volume", .labelKey = "settings.widgets.types.volume", .glyph = "volume-high"},
        {.type = "weather", .labelKey = "settings.widgets.types.weather", .glyph = "weather-cloud"},
        {.type = "window_menu", .labelKey = "settings.widgets.types.window-menu", .glyph = "app-window"},
        {.type = "workspaces", .labelKey = "settings.widgets.types.workspaces", .glyph = "layout-grid"},
    };

    // What an islands bar is made of (config/island_lanes.h). `twin`: the widget of a bar in one piece that does the
    // same.
    struct IslandWidget {
      std::string_view name;
      std::string_view labelKey;
      std::string_view glyph;
      std::string_view twin;
      bool piece = false;
    };
    constexpr auto kIslandWidgets = std::to_array<IslandWidget>({
        {"launcher_button", "settings.widgets.types.launcher", "layout-grid", "launcher"},
        {"control_center_button", "settings.widgets.types.control-center", "adjustments-horizontal", "control-center"},
        {"island_workspaces", "settings.widgets.types.workspaces", "layout-grid", "workspaces"},
        {"island_app", "settings.widgets.types.app-name", "app-window", "active_window"},
        {"typing_language", "settings.widgets.types.keyboard-layout", "keyboard", "keyboard_layout"},
        {"island_network", "settings.widgets.types.network", "wifi", "network"},
        {"island_bluetooth", "settings.widgets.types.bluetooth", "bluetooth", "bluetooth"},
        {"island_volume", "settings.widgets.types.volume", "volume-high", "volume"},
        {"island_battery", "settings.widgets.types.battery", "battery-4", "battery"},
        {"clock_room", "settings.widgets.types.clock", "clock", "clock", true},
        {"island_break", "settings.widgets.types.gap", "arrows-horizontal", "spacer", true},
        {"island_divider", "settings.widgets.types.line", "minus", {}, true},
    });

    const IslandWidget* findIslandWidget(std::string_view name) {
      const auto it = std::ranges::find(kIslandWidgets, name, &IslandWidget::name);
      return it != kIslandWidgets.end() ? &*it : nullptr;
    }

    const WidgetTypeSpec* findWidgetTypeSpec(std::string_view type) {
      for (const auto& spec : kWidgetTypeSpecs) {
        if (spec.type == type) {
          return &spec;
        }
      }
      return nullptr;
    }

    std::string defaultWidgetGlyph(std::string_view type) {
      const auto* spec = findWidgetTypeSpec(type);
      if (spec != nullptr && !spec->glyph.empty()) {
        return std::string(spec->glyph);
      }
      return "apps";
    }

    std::string widgetGlyph(std::string_view type, const WidgetConfig* config = nullptr) {
      if (auto pw = resolvePluginWidget(type)) {
        return pw->manifest->icon.empty() ? std::string("apps") : pw->manifest->icon;
      }
      if (const auto* projection = findTypedWidgetDefinitionProjection(type); projection != nullptr) {
        if (auto glyph = projection->glyph(config); !glyph.empty()) {
          return glyph;
        }
      }
      return defaultWidgetGlyph(type);
    }

    // Resolve a widget `type` to a plugin [[widget]] entry, or nullopt for built-ins.
    std::optional<scripting::ResolvedPluginEntry>
    resolvePluginWidget(std::string_view type, scripting::PluginRegistry* pluginRegistry) {
      auto& registry = pluginRegistry != nullptr ? *pluginRegistry : scripting::PluginRegistry::instance();
      registry.ensureScanned();
      auto entry = registry.resolve(type);
      if (entry.has_value() && entry->entry->kind == scripting::PluginEntryKind::Widget) {
        return entry;
      }
      return std::nullopt;
    }

    // Display label for a plugin [[widget]] entry: the plugin name, plus the
    // entry id when the plugin ships more than one widget so same-plugin
    // widgets stay distinguishable.
    std::string pluginWidgetDisplayLabel(const scripting::ResolvedPluginEntry& entry) {
      if (entry.manifest->name.empty()) {
        return entry.fullId();
      }
      const auto widgetEntries = std::ranges::count_if(entry.manifest->entries, [](const scripting::PluginEntry& e) {
        return e.kind == scripting::PluginEntryKind::Widget;
      });
      if (widgetEntries > 1) {
        return entry.manifest->name + " · " + entry.entry->id;
      }
      return entry.manifest->name;
    }

    std::string appendVersion(std::string text, std::string_view version) {
      if (version.empty()) {
        return text;
      }
      std::string versionText = "version " + std::string(version);
      if (text.empty()) {
        return versionText;
      }
      text += " (";
      text += versionText;
      text += ')';
      return text;
    }

    WidgetSettingSpec
    baseSpec(std::string_view key, WidgetControlKind control, WidgetSettingValue defaultValue, bool advanced) {
      WidgetSettingSpec spec;
      spec.schema.key = std::string(key);
      spec.schema.type = schemaTypeForControl(control);
      spec.schema.defaultValue = std::move(defaultValue);
      spec.control = control;
      spec.labelKey = std::string("settings.widgets.settings.") + i18n::keySegment(key) + ".label";
      spec.descriptionKey = std::string("settings.widgets.settings.") + i18n::keySegment(key) + ".description";
      spec.advanced = advanced;
      return spec;
    }

    WidgetSettingSpec boolSpec(std::string_view key, bool defaultValue, bool advanced = false) {
      return baseSpec(key, WidgetControlKind::Bool, defaultValue, advanced);
    }

    WidgetSettingSpec intSpec(
        std::string_view key, std::int64_t defaultValue, double minValue, double maxValue, double step = 1.0,
        bool advanced = false
    ) {
      auto spec = baseSpec(key, WidgetControlKind::Int, defaultValue, advanced);
      spec.schema.minValue = minValue;
      spec.schema.maxValue = maxValue;
      spec.schema.step = step;
      return spec;
    }

    WidgetSettingSpec doubleSpec(
        std::string_view key, double defaultValue, double minValue, double maxValue, double step = 1.0,
        bool advanced = false
    ) {
      auto spec = baseSpec(key, WidgetControlKind::Double, defaultValue, advanced);
      spec.schema.minValue = minValue;
      spec.schema.maxValue = maxValue;
      spec.schema.step = step;
      return spec;
    }

    WidgetSettingSpec
    optionalDoubleSpec(std::string_view key, double minValue, double maxValue, bool advanced = false) {
      auto spec = baseSpec(key, WidgetControlKind::OptionalDouble, 0.0, advanced);
      spec.schema.minValue = minValue;
      spec.schema.maxValue = maxValue;
      return spec;
    }

    WidgetSettingSpec colorSpec(std::string_view key, std::string defaultValue = {}, bool advanced = false) {
      return baseSpec(key, WidgetControlKind::ColorSpec, std::move(defaultValue), advanced);
    }

    WidgetSettingSpec stringMapSpec(std::string_view key, bool advanced = false) {
      return baseSpec(key, WidgetControlKind::StringMap, WidgetSettingStringMap{}, advanced);
    }

    WidgetSettingSpec selectSpec(
        std::string_view key, std::string defaultValue, std::vector<WidgetSettingSelectOption> options,
        bool advanced = false
    ) {
      auto spec = baseSpec(key, WidgetControlKind::Select, std::move(defaultValue), advanced);
      for (const auto& option : options) {
        spec.schema.enumValues.push_back(option.value);
      }
      spec.options = std::move(options);
      return spec;
    }

    std::string widgetInstanceDisplayLabel(std::string_view name) {
      if (name == "cpu") {
        return tr("settings.widgets.instances.cpu");
      }
      if (name == "temp") {
        return tr("settings.widgets.instances.temp");
      }
      if (name == "ram") {
        return tr("settings.widgets.instances.ram");
      }
      if (name == "date") {
        return tr("settings.widgets.instances.date");
      }
      if (name == "output_volume") {
        return tr("settings.widgets.instances.output-volume");
      }
      if (name == "input_volume") {
        return tr("settings.widgets.instances.input-volume");
      }
      if (name == "network_tx") {
        return tr("settings.widgets.instances.network-tx");
      }
      if (name == "network_rx") {
        return tr("settings.widgets.instances.network-rx");
      }
      return std::string(name);
    }

    void addPickerEntry(
        std::vector<WidgetPickerEntry>& entries, std::unordered_set<std::string>& seen, std::string value,
        std::string label, std::string description, std::string icon, WidgetReferenceKind kind
    ) {
      if (!seen.insert(value).second) {
        return;
      }
      entries.push_back(
          WidgetPickerEntry{
              .value = std::move(value),
              .label = std::move(label),
              .description = std::move(description),
              .icon = std::move(icon),
              .kind = kind,
          }
      );
    }

    void collectLaneUnknowns(
        const std::vector<std::string>& widgets, std::vector<WidgetPickerEntry>& entries,
        std::unordered_set<std::string>& seen, const Config& cfg
    ) {
      for (const auto& name : widgets) {
        if (isBuiltInWidgetType(name) || cfg.widgets.contains(name) || findIslandWidget(name) != nullptr) {
          continue;
        }
        addPickerEntry(entries, seen, name, name, name, "warning", WidgetReferenceKind::Unknown);
      }
    }

  } // namespace

  const std::vector<WidgetTypeSpec>& widgetTypeSpecs() { return kWidgetTypeSpecs; }

  bool isBuiltInWidgetType(std::string_view type) { return findWidgetTypeSpec(type) != nullptr; }

  std::optional<std::string> validateWidgetSemantics(std::string_view type, const WidgetConfig* config) {
    const auto* projection = findTypedWidgetDefinitionProjection(type);
    return projection != nullptr ? projection->validateConfig(config) : std::nullopt;
  }

  bool isPluginWidgetType(std::string_view type) { return resolvePluginWidget(type).has_value(); }

  bool widgetTypeRequiresNamedConfig(std::string_view type) {
    return type == "spacer" || resolvePluginWidget(type).has_value();
  }

  bool isLanePiece(std::string_view name) {
    const IslandWidget* island = findIslandWidget(name);
    return island != nullptr && island->piece;
  }

  bool widgetTakesSetting(std::string_view name, std::string_view key) {
    // As the widget factory builds them.
    if (name == "island_network" || name == "island_bluetooth" || name == "island_volume") {
      return key != "show_label";
    }
    if (name == "island_battery") {
      return key != "display_mode" && key != "label_content" && key != "show_label";
    }
    return true;
  }

  std::string widgetTypeForReference(const Config& cfg, std::string_view name) {
    if (isLanePiece(name)) {
      return {};
    }
    if (const std::string base = islandBaseWidgetName(name); base != name) {
      return widgetTypeForReference(cfg, base);
    }
    if (const auto it = cfg.widgets.find(std::string(name)); it != cfg.widgets.end() && !it->second.type.empty()) {
      return it->second.type;
    }
    if (isBuiltInWidgetType(name)) {
      return std::string(name);
    }
    return {};
  }

  std::string titleFromWidgetKey(std::string_view key) {
    std::string out;
    out.reserve(key.size());
    bool upperNext = true;
    for (const char c : key) {
      if (c == '_' || c == '-') {
        out.push_back(' ');
        upperNext = true;
      } else if (upperNext) {
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        upperNext = false;
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  WidgetReferenceInfo widgetReferenceInfo(const Config& cfg, std::string_view name, bool includeManifestVersion) {
    if (const IslandWidget* island = findIslandWidget(name); island != nullptr) {
      return WidgetReferenceInfo{
          .title = tr(island->labelKey), .detail = std::string(name), .kind = WidgetReferenceKind::BuiltIn
      };
    }
    if (const auto* spec = findWidgetTypeSpec(name)) {
      if (const auto it = cfg.widgets.find(std::string(name));
          it != cfg.widgets.end() && !it->second.type.empty() && it->second.type != name) {
        return WidgetReferenceInfo{
            .title = std::string(name),
            .detail = it->second.type,
            .kind = WidgetReferenceKind::Named,
        };
      }
      return WidgetReferenceInfo{
          .title = tr(spec->labelKey),
          .detail = std::string(name),
          .kind = WidgetReferenceKind::BuiltIn,
      };
    }

    if (const auto it = cfg.widgets.find(std::string(name)); it != cfg.widgets.end()) {
      std::string title = widgetInstanceDisplayLabel(name);
      std::string detail = it->second.type.empty() ? tr("settings.entities.widget.detail.custom") : it->second.type;
      if (auto pw = resolvePluginWidget(it->second.type)) {
        if (!pw->manifest->name.empty()) {
          title = pluginWidgetDisplayLabel(*pw);
        }
        if (includeManifestVersion) {
          detail = appendVersion(std::move(detail), pw->manifest->version);
        }
      }
      return WidgetReferenceInfo{
          .title = std::move(title),
          .detail = std::move(detail),
          .kind = WidgetReferenceKind::Named,
      };
    }

    return WidgetReferenceInfo{
        .title = widgetInstanceDisplayLabel(name),
        .detail = std::string(name),
        .kind = WidgetReferenceKind::Unknown,
    };
  }

  std::vector<WidgetPickerEntry> widgetPickerEntries(const Config& cfg) {
    std::vector<WidgetPickerEntry> entries;
    std::unordered_set<std::string> seen;

    // An islands bar has its own of some widgets: the picker names each thing once, unless there are bars of both
    // kinds.
    const bool islands = std::ranges::any_of(cfg.bars, &BarConfig::islands);
    const bool onePiece = std::ranges::any_of(cfg.bars, [](const BarConfig& bar) { return !bar.islands; });
    if (islands) {
      for (const auto& island : kIslandWidgets) {
        addPickerEntry(
            entries, seen, std::string(island.name), tr(island.labelKey), std::string(island.name),
            std::string(island.glyph), WidgetReferenceKind::BuiltIn
        );
      }
    }
    for (const auto& spec : kWidgetTypeSpecs) {
      if (!spec.visibleInPicker
          || (islands && !onePiece && std::ranges::contains(kIslandWidgets, spec.type, &IslandWidget::twin))) {
        continue;
      }
      const auto configIt = cfg.widgets.find(std::string(spec.type));
      const WidgetConfig* widgetConfig = configIt != cfg.widgets.end() ? &configIt->second : nullptr;
      addPickerEntry(
          entries, seen, std::string(spec.type), tr(spec.labelKey), std::string(spec.type),
          widgetGlyph(
              widgetConfig != nullptr && !widgetConfig->type.empty() ? widgetConfig->type : spec.type, widgetConfig
          ),
          WidgetReferenceKind::BuiltIn
      );
    }

    for (const auto& [name, widget] : cfg.widgets) {
      if (isBuiltInWidgetType(name)) {
        continue;
      }
      // Only surface named instances of built-in multi-instance types (spacer).
      // Plugin-typed instances are already represented by their registry [[widget]] entry below,
      // and stale/invalid types (e.g. "scripted") are surfaced loudly by config_validate.
      if (!widget.type.empty() && !isBuiltInWidgetType(widget.type)) {
        continue;
      }
      std::string label = widgetInstanceDisplayLabel(name);
      std::string description = widget.type.empty() ? tr("settings.entities.widget.detail.custom") : widget.type;
      addPickerEntry(
          entries, seen, name, label, std::move(description), widgetGlyph(widget.type, &widget),
          WidgetReferenceKind::Named
      );
    }

    // Plugin [[widget]] entries appear as one-click adds (value = entry id).
    scripting::PluginRegistry::instance().ensureScanned();
    for (const auto& entry : scripting::PluginRegistry::instance().entriesOfKind(scripting::PluginEntryKind::Widget)) {
      const std::string entryId = entry.fullId();
      if (!seen.insert(entryId).second) {
        continue;
      }
      std::string label = pluginWidgetDisplayLabel(entry);
      // Lead with the entry id so same-plugin widgets stay distinguishable.
      std::string description = appendVersion(entry.manifest->description, entry.manifest->version);
      description = description.empty() ? entryId : std::format("{} - {}", entryId, description);
      entries.push_back(
          WidgetPickerEntry{
              .value = entryId,
              .label = std::move(label),
              .description = std::move(description),
              .icon = entry.manifest->icon.empty() ? "apps" : entry.manifest->icon,
              .kind = WidgetReferenceKind::Plugin,
          }
      );
    }

    for (const auto& bar : cfg.bars) {
      collectLaneUnknowns(bar.startWidgets, entries, seen, cfg);
      collectLaneUnknowns(bar.centerWidgets, entries, seen, cfg);
      collectLaneUnknowns(bar.endWidgets, entries, seen, cfg);
      for (const auto& ovr : bar.monitorOverrides) {
        if (ovr.startWidgets.has_value()) {
          collectLaneUnknowns(*ovr.startWidgets, entries, seen, cfg);
        }
        if (ovr.centerWidgets.has_value()) {
          collectLaneUnknowns(*ovr.centerWidgets, entries, seen, cfg);
        }
        if (ovr.endWidgets.has_value()) {
          collectLaneUnknowns(*ovr.endWidgets, entries, seen, cfg);
        }
      }
    }

    std::ranges::sort(entries, [](const auto& a, const auto& b) {
      const int result = std::strcoll(a.label.c_str(), b.label.c_str());
      if (result == 0) {
        return a.value < b.value;
      }
      return result < 0;
    });
    return entries;
  }

  std::vector<WidgetSettingSpec> commonWidgetSettingSpecs() {
    auto enabled = boolSpec("enabled", true);
    auto interactive = boolSpec("interactive", true);
    // Non-interactive widgets never show tooltips.
    auto showTooltip = boolSpec("show_tooltip", true);
    showTooltip.schema.inheritsFromBar = true;
    showTooltip.visibleWhen = WidgetSettingVisibility{"interactive", {"true"}};
    auto scale = doubleSpec("scale", 1.0, 0.2, 2.5, 0.05);
    auto widgetColor = colorSpec("color", {}, true);

    auto capsuleToggle = boolSpec("capsule", false);
    auto capsuleFill = colorSpec("capsule_fill", "", true);
    capsuleFill.visibleWhen = WidgetSettingVisibility{"capsule", {"true"}};

    // Gesture -> action bindings. Reaches every widget type, including those without a typed
    // definition and plugin widgets, because this list is merged into all of them.
    // Non-interactive widgets ignore pointer input, so gesture bindings are irrelevant.
    auto actions = stringMapSpec("actions");
    actions.visibleWhen = WidgetSettingVisibility{"interactive", {"true"}};

    return {
        std::move(enabled),     std::move(interactive),   std::move(showTooltip), std::move(scale),
        std::move(widgetColor), std::move(capsuleToggle), std::move(capsuleFill), std::move(actions),
    };
  }

  std::vector<WidgetSheetRow> widgetSheetRows(std::string_view type, const std::vector<WidgetSettingSpec>& specs) {
    std::vector<WidgetSheetRow> rows;
    const auto add = [&](std::string_view key, WidgetSheetCard card, bool caption) {
      const auto it = std::ranges::find(specs, key, [](const WidgetSettingSpec& spec) {
        return std::string_view(spec.schema.key);
      });
      if (it != specs.end() && !std::ranges::contains(rows, &*it, &WidgetSheetRow::spec)) {
        rows.push_back(WidgetSheetRow{.spec = &*it, .card = card, .caption = caption});
      }
    };
    if (const auto plugin = resolvePluginWidget(type)) {
      for (const auto& field : plugin->entry->settings) {
        add(field.key, WidgetSheetCard::Options, true);
      }
    } else {
      for (const auto& rule : kWidgetSheetRules) {
        if (rule.type == type) {
          add(rule.key, WidgetSheetCard::Options, rule.caption);
        }
      }
    }
    for (const auto key : kWidgetSheetLookKeys) {
      add(key, WidgetSheetCard::Look, false);
    }
    add("actions", WidgetSheetCard::Actions, false);
    return rows;
  }

  namespace {

    // The gesture-actions spec carries this type's resolved defaults so the editor can show what
    // each gesture already does, rather than a column of blanks.
    void applyGestureActionDefaults(
        std::vector<WidgetSettingSpec>& specs, std::string_view type, const WidgetConfig* config
    ) {
      const auto it = std::ranges::find(specs, "actions", [](const WidgetSettingSpec& spec) {
        return std::string_view(spec.schema.key);
      });
      if (it != specs.end()) {
        it->schema.defaultValue = noctalia::bar::defaultActionsForType(type, config);
      }
    }

  } // namespace

  namespace {

    // The specs a built-in type gets besides its own definition's.
    std::vector<WidgetSettingSpec>
    sharedSettingSpecs(std::string_view type, const TypedWidgetDefinitionProjection* projection) {
      auto specs = commonWidgetSettingSpecs();
      if (projection != nullptr) {
        applyCommonOverrides(specs, projection->commonOverrides(), type);
      }
      if (widgetTypeReadsCapsuleRadius(type)) {
        specs.push_back(optionalDoubleSpec("capsule_radius", 0.0, 80.0));
      }
      return specs;
    }

    std::vector<WidgetSettingSpec> typeWidgetSettingSpecs(std::string_view type, const WidgetConfig* config) {
      std::vector<WidgetSettingSpec> specs;
      const auto* projection = findTypedWidgetDefinitionProjection(type);
      auto commonSpecs = sharedSettingSpecs(type, projection);

      if (projection != nullptr) {
        specs = projection->presentedSettingSpecs();
      }

      specs.insert(
          specs.end(), std::make_move_iterator(commonSpecs.begin()), std::make_move_iterator(commonSpecs.end())
      );
      applyGestureActionDefaults(specs, type, config);
      return specs;
    }

  } // namespace

  std::vector<WidgetSettingSpec> manifestSettingSpecs(
      const std::vector<scripting::ManifestField>& fields, const scripting::PluginTranslationCatalog* translations
  ) {
    // Host-injected panel shell fields carry no label key; their labels come from
    // pluginPanelShellSettingSpecs() and callers drop the specs produced here.
    const auto translate = [&](const std::string& key) {
      if (key.empty() || translations == nullptr) {
        return key;
      }
      return translations->translate(key);
    };

    std::vector<WidgetSettingSpec> specs;
    specs.reserve(fields.size());
    for (const auto& field : fields) {
      WidgetSettingSpec spec;
      spec.schema.key = field.key;
      spec.literalLabel = translate(field.labelKey);
      spec.literalDescription = translate(field.descriptionKey);
      spec.advanced = field.advanced;
      spec.schema.minValue = field.minValue;
      spec.schema.maxValue = field.maxValue;
      spec.schema.step = field.step;

      switch (field.type) {
      case scripting::ManifestFieldType::Bool:
        spec.control = WidgetControlKind::Bool;
        spec.schema.defaultValue = field.boolDefault;
        break;
      case scripting::ManifestFieldType::Int:
        spec.control = WidgetControlKind::Int;
        spec.schema.defaultValue = static_cast<std::int64_t>(field.numberDefault);
        break;
      case scripting::ManifestFieldType::Double:
        spec.control = WidgetControlKind::Double;
        spec.schema.defaultValue = field.numberDefault;
        break;
      case scripting::ManifestFieldType::StringList:
        spec.control = WidgetControlKind::StringList;
        spec.schema.defaultValue = field.stringListDefault;
        break;
      case scripting::ManifestFieldType::StringMap:
        spec.control = WidgetControlKind::StringMap;
        spec.schema.defaultValue = field.stringMapDefault;
        break;
      case scripting::ManifestFieldType::File:
        spec.control = WidgetControlKind::File;
        spec.schema.defaultValue = field.stringDefault;
        spec.extensions = field.extensions;
        break;
      case scripting::ManifestFieldType::Folder:
        spec.control = WidgetControlKind::Folder;
        spec.schema.defaultValue = field.stringDefault;
        break;
      case scripting::ManifestFieldType::Select:
        spec.control = WidgetControlKind::Select;
        spec.schema.defaultValue = field.stringDefault;
        spec.literalLabels = true;
        for (const auto& opt : field.options) {
          spec.schema.enumValues.push_back(opt.value);
          spec.options.push_back(WidgetSettingSelectOption{.value = opt.value, .labelKey = translate(opt.labelKey)});
        }
        break;
      case scripting::ManifestFieldType::Color:
        spec.control = WidgetControlKind::ColorSpec;
        spec.schema.defaultValue = field.stringDefault;
        break;
      case scripting::ManifestFieldType::Glyph:
        spec.control = WidgetControlKind::Glyph;
        spec.schema.defaultValue = field.stringDefault;
        break;
      case scripting::ManifestFieldType::String:
      default:
        spec.control = WidgetControlKind::String;
        spec.schema.defaultValue = field.stringDefault;
        break;
      }
      spec.schema.type = schemaTypeForControl(spec.control);

      if (field.visibleWhen.has_value()) {
        spec.visibleWhen = WidgetSettingVisibility{field.visibleWhen->key, field.visibleWhen->values};
      }
      specs.push_back(std::move(spec));
    }
    return specs;
  }

  std::vector<WidgetSettingSpec> pluginPanelShellSettingSpecs(const scripting::PluginEntry& entry) {
    if (entry.kind != scripting::PluginEntryKind::Panel) {
      return {};
    }
    const std::string placementKey = scripting::panelShellSettingKey(entry.id, "placement");
    const std::string positionKey = scripting::panelShellSettingKey(entry.id, "position");
    const std::string openNearClickKey = scripting::panelShellSettingKey(entry.id, "open_near_click");
    const std::string layerKey = scripting::panelShellSettingKey(entry.id, "layer");
    const std::string entryTitle = entry.id;
    const auto entryPrefix = [&](std::string_view suffix) {
      std::string label = entryTitle;
      label.append(" · ");
      label.append(suffix);
      return label;
    };

    auto placementSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = placementKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.placement.label"));
      spec.literalDescription = tr("settings.plugins.panels.placement.description");
      spec.control = WidgetControlKind::Select;
      spec.segmented = true;
      spec.literalLabels = true;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelPlacementDefault;
      spec.options = {
          {"attached", tr("settings.options.shell.panel-placement.attached")},
          {"floating", tr("settings.options.shell.panel-placement.floating")},
      };
      for (const auto& option : spec.options) {
        spec.schema.enumValues.push_back(option.value);
      }
      spec.schema.type = schemaTypeForControl(spec.control);
      return spec;
    };

    auto positionSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = positionKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.position.label"));
      spec.literalDescription = tr("settings.plugins.panels.position.description");
      spec.control = WidgetControlKind::Select;
      spec.literalLabels = true;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelPositionDefault;
      spec.options = {
          {"auto", tr("settings.options.panel-position.auto")},
          {"center", tr("settings.options.screen-position.center")},
          {"top_left", tr("settings.options.screen-position.top-left")},
          {"top_center", tr("settings.options.screen-position.top-center")},
          {"top_right", tr("settings.options.screen-position.top-right")},
          {"center_left", tr("settings.options.screen-position.center-left")},
          {"center_right", tr("settings.options.screen-position.center-right")},
          {"bottom_left", tr("settings.options.screen-position.bottom-left")},
          {"bottom_center", tr("settings.options.screen-position.bottom-center")},
          {"bottom_right", tr("settings.options.screen-position.bottom-right")},
      };
      for (const auto& option : spec.options) {
        spec.schema.enumValues.push_back(option.value);
      }
      spec.schema.type = schemaTypeForControl(spec.control);
      return spec;
    };

    auto layerSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = layerKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.layer.label"));
      spec.literalDescription = tr("settings.plugins.panels.layer.description");
      spec.control = WidgetControlKind::Select;
      spec.segmented = true;
      spec.literalLabels = true;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelLayerDefault;
      spec.options = {
          {"top", tr("settings.options.layer.top")},
          {"overlay", tr("settings.options.layer.overlay")},
      };
      for (const auto& option : spec.options) {
        spec.schema.enumValues.push_back(option.value);
      }
      spec.schema.type = schemaTypeForControl(spec.control);
      spec.visibleWhen = WidgetSettingVisibility{placementKey, {"floating"}};
      return spec;
    };

    auto openNearClickSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = openNearClickKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.open-near-click.label"));
      spec.literalDescription = tr("settings.plugins.panels.open-near-click.description");
      spec.control = WidgetControlKind::Bool;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelOpenNearClickDefault;
      spec.schema.type = schema::WidgetSettingType::Bool;
      spec.visibleWhen = WidgetSettingVisibility{
          {placementKey, {"attached"}},
          {positionKey, {"auto"}},
      };
      return spec;
    };

    const scripting::ManifestField* placementField = nullptr;
    const scripting::ManifestField* positionField = nullptr;
    const scripting::ManifestField* openNearClickField = nullptr;
    const scripting::ManifestField* layerField = nullptr;
    for (const auto& field : entry.settings) {
      if (field.key == placementKey) {
        placementField = &field;
      } else if (field.key == positionKey) {
        positionField = &field;
      } else if (field.key == openNearClickKey) {
        openNearClickField = &field;
      } else if (field.key == layerKey) {
        layerField = &field;
      }
    }

    return {
        placementSpec(placementField),
        positionSpec(positionField),
        layerSpec(layerField),
        openNearClickSpec(openNearClickField),
    };
  }

  bool widgetSettingIsVisible(
      const Config& config, std::string_view widgetName, const WidgetSettingSpec& spec,
      const std::vector<WidgetSettingSpec>& allSpecs, const WidgetSettingCapabilities& capabilities
  ) {
    const auto capabilityAvailable = [&](WidgetSettingCapability capability) {
      switch (capability) {
      case WidgetSettingCapability::TaskbarWorkspaceGrouping:
        return capabilities.taskbarWorkspaceGrouping;
      }
      return false;
    };
    const auto* widget = [&] -> const WidgetConfig* {
      const auto it = config.widgets.find(std::string(widgetName));
      return it != config.widgets.end() ? &it->second : nullptr;
    }();
    const auto findSpec = [&](std::string_view key) -> const WidgetSettingSpec* {
      const auto it = std::ranges::find(allSpecs, key, [](const WidgetSettingSpec& candidate) {
        return std::string_view(candidate.schema.key);
      });
      return it != allSpecs.end() ? &*it : nullptr;
    };
    const auto effectiveValue = [&](std::string_view key) -> std::optional<WidgetSettingValue> {
      const auto* dependency = findSpec(key);
      if (dependency != nullptr
          && dependency->requiresCapability.has_value()
          && !capabilityAvailable(*dependency->requiresCapability)) {
        return dependency->schema.defaultValue;
      }
      if (widget != nullptr) {
        if (const auto setting = widget->settings.find(std::string(key)); setting != widget->settings.end()) {
          return setting->second;
        }
      }
      if (dependency != nullptr) {
        return dependency->schema.defaultValue;
      }
      return std::nullopt;
    };
    const auto valueText = [](const WidgetSettingValue& value) {
      if (const auto* textValue = std::get_if<std::string>(&value)) {
        return *textValue;
      }
      if (const auto* integer = std::get_if<std::int64_t>(&value)) {
        return std::to_string(*integer);
      }
      if (const auto* boolean = std::get_if<bool>(&value)) {
        return std::string(*boolean ? "true" : "false");
      }
      return std::string{};
    };

    if (spec.requiresCapability.has_value() && !capabilityAvailable(*spec.requiresCapability)) {
      return false;
    }
    if (!spec.visibleWhen.has_value()) {
      return true;
    }
    const auto matches = [&](const WidgetSettingVisibilityCondition& condition) {
      const auto value = effectiveValue(condition.key);
      if (!value.has_value()) {
        return false;
      }
      if (condition.nonEmpty) {
        if (const auto* list = std::get_if<std::vector<std::string>>(&*value)) {
          return !list->empty();
        }
        if (const auto* textValue = std::get_if<std::string>(&*value)) {
          return !textValue->empty();
        }
        return false;
      }
      const std::string current = valueText(*value);
      return std::ranges::contains(condition.values, current);
    };
    if (!std::ranges::all_of(spec.visibleWhen->all, matches)) {
      return false;
    }
    return spec.visibleWhen->any.empty() || std::ranges::any_of(spec.visibleWhen->any, matches);
  }

  std::vector<WidgetSettingSpec> widgetSettingSpecs(std::string_view type, const WidgetConfig* config) {
    if (auto pw = resolvePluginWidget(type)) {
      scripting::PluginTranslationCatalog translations;
      translations.load(pw->pluginDir);
      std::vector<WidgetSettingSpec> specs = manifestSettingSpecs(pw->entry->settings, &translations);
      // Host-owned gate for pointer-axis / onScroll handlers (same key as built-in widgets).
      specs.push_back(boolSpec("enable_scroll", true));
      auto commonSpecs = commonWidgetSettingSpecs();
      specs.insert(
          specs.end(), std::make_move_iterator(commonSpecs.begin()), std::make_move_iterator(commonSpecs.end())
      );
      applyGestureActionDefaults(specs, type, config);
      return specs;
    }
    return typeWidgetSettingSpecs(type, config);
  }

  namespace {

    bool widgetSettingValuesEqual(const WidgetSettingValue& a, const WidgetSettingValue& b) {
      const auto numericValue = [](const WidgetSettingValue& value) -> std::optional<double> {
        if (const auto* i = std::get_if<std::int64_t>(&value)) {
          return static_cast<double>(*i);
        }
        if (const auto* d = std::get_if<double>(&value)) {
          return *d;
        }
        return std::nullopt;
      };

      const auto aNum = numericValue(a);
      const auto bNum = numericValue(b);
      if (aNum.has_value() || bNum.has_value()) {
        return aNum.has_value() && bNum.has_value() && std::abs(*aNum - *bNum) <= 1.0e-5;
      }
      if (a.index() != b.index()) {
        return false;
      }
      return std::visit(
          [&](const auto& lhs) {
            using T = std::decay_t<decltype(lhs)>;
            const auto* rhs = std::get_if<T>(&b);
            return rhs != nullptr && lhs == *rhs;
          },
          a
      );
    }

  } // namespace

  std::optional<WidgetSettingSpec> findWidgetSettingSpec(std::string_view widgetType, std::string_view settingKey) {
    return findWidgetSettingSpec(widgetType, settingKey, nullptr);
  }

  std::optional<WidgetSettingSpec>
  findWidgetSettingSpec(std::string_view widgetType, std::string_view settingKey, const WidgetConfig* config) {
    const std::string key(settingKey);
    for (const auto& spec : widgetSettingSpecs(widgetType, config)) {
      if (spec.schema.key == key) {
        return spec;
      }
    }
    return std::nullopt;
  }

  namespace {

    std::optional<schema::WidgetSettingSchema> typedWidgetSettingSchema(std::string_view type) {
      const auto* projection = findTypedWidgetDefinitionProjection(type);
      if (projection == nullptr) {
        return std::nullopt;
      }

      auto fields = projection->schemaFields();
      std::ranges::transform(
          sharedSettingSpecs(type, projection), std::back_inserter(fields),
          [](const WidgetSettingSpec& spec) { return spec.schema; }
      );
      return fields;
    }

  } // namespace

  andromeda::config::schema::WidgetSettingSchema widgetSettingSchema(std::string_view type) {
    if (auto fields = typedWidgetSettingSchema(type)) {
      return std::move(*fields);
    }
    andromeda::config::schema::WidgetSettingSchema out;
    for (const auto& spec : widgetSettingSpecs(type, nullptr)) {
      out.push_back(spec.schema);
    }
    return out;
  }

  andromeda::config::schema::WidgetSettingSchema
  widgetSettingSchema(std::string_view type, const WidgetConfig* config, scripting::PluginRegistry* pluginRegistry) {
    andromeda::config::schema::WidgetSettingSchema out;
    if (auto pluginEntry = resolvePluginWidget(type, pluginRegistry)) {
      for (const auto& spec : manifestSettingSpecs(pluginEntry->entry->settings)) {
        out.push_back(spec.schema);
      }
      // Host-owned scroll gate (same key as built-in scroll-capable widgets).
      out.push_back(
          schema::WidgetSettingField{
              .key = "enable_scroll",
              .type = schema::WidgetSettingType::Bool,
              .defaultValue = true,
          }
      );
      // Generic bar-widget settings (scale, color, capsule, gestures, ...) are applied to
      // plugin widgets at runtime too, so keep this schema in sync with widgetSettingSpecs().
      for (const auto& spec : commonWidgetSettingSpecs()) {
        out.push_back(spec.schema);
      }
      return out;
    }
    if (auto fields = typedWidgetSettingSchema(type)) {
      return std::move(*fields);
    }
    for (const auto& spec : widgetSettingSpecs(type, config)) {
      out.push_back(spec.schema);
    }
    return out;
  }

  std::optional<andromeda::config::schema::WidgetSettingField>
  findWidgetSettingField(std::string_view widgetType, std::string_view settingKey) {
    if (auto fields = typedWidgetSettingSchema(widgetType)) {
      const auto field = std::ranges::find(*fields, settingKey, &schema::WidgetSettingField::key);
      return field != fields->end() ? std::optional<schema::WidgetSettingField>(*field) : std::nullopt;
    }
    if (const auto spec = findWidgetSettingSpec(widgetType, settingKey)) {
      return spec->schema;
    }
    return std::nullopt;
  }

  bool configOverrideValueMatchesWidgetSetting(
      const ConfigOverrideValue& overrideValue, const WidgetSettingValue& settingValue
  ) {
    const auto matchesBool = [&](bool value) {
      if (const auto* settingBool = std::get_if<bool>(&settingValue)) {
        return value == *settingBool;
      }
      return false;
    };
    const auto matchesInt = [&](std::int64_t value) {
      if (const auto* settingInt = std::get_if<std::int64_t>(&settingValue)) {
        return value == *settingInt;
      }
      if (const auto* settingDouble = std::get_if<double>(&settingValue)) {
        return std::abs(static_cast<double>(value) - *settingDouble) <= 1.0e-5;
      }
      return false;
    };
    const auto matchesDouble = [&](double value) {
      if (const auto* settingDouble = std::get_if<double>(&settingValue)) {
        return std::abs(value - *settingDouble) <= 1.0e-5;
      }
      if (const auto* settingInt = std::get_if<std::int64_t>(&settingValue)) {
        return std::abs(value - static_cast<double>(*settingInt)) <= 1.0e-5;
      }
      return false;
    };
    const auto matchesString = [&](const std::string& value) {
      if (const auto* settingString = std::get_if<std::string>(&settingValue)) {
        return value == *settingString;
      }
      return false;
    };
    const auto matchesStringList = [&](const std::vector<std::string>& value) {
      if (const auto* settingList = std::get_if<std::vector<std::string>>(&settingValue)) {
        return value == *settingList;
      }
      return false;
    };

    return std::visit(
        [&](const auto& value) -> bool {
          using T = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<T, bool>) {
            return matchesBool(value);
          } else if constexpr (std::is_same_v<T, std::int64_t>) {
            return matchesInt(value);
          } else if constexpr (std::is_same_v<T, double>) {
            return matchesDouble(value);
          } else if constexpr (std::is_same_v<T, std::string>) {
            return matchesString(value);
          } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            return matchesStringList(value);
          }
          return false;
        },
        overrideValue
    );
  }

  bool widgetOverrideValueMatchesRegistryDefault(
      std::string_view widgetType, std::string_view settingKey, const ConfigOverrideValue& overrideValue
  ) {
    const auto field = findWidgetSettingField(widgetType, settingKey);
    if (!field.has_value()) {
      return false;
    }
    // OptionalDouble unset means inherit/auto, 0 is a valid explicit radius and must persist. Bar-inherited
    // settings resolve an unset value from the bar, so an explicit default value must persist too.
    if (field->type == schema::WidgetSettingType::OptionalDouble || field->inheritsFromBar) {
      return false;
    }
    return configOverrideValueMatchesWidgetSetting(overrideValue, field->defaultValue);
  }

  bool widgetSettingOverrideIsEffective(
      std::string_view widgetName, std::string_view settingKey, const Config& withOverride,
      const Config& withoutOverride
  ) {
    const auto widgetInConfig = [](const Config& cfg, std::string_view name) -> const WidgetConfig* {
      const auto widgetIt = cfg.widgets.find(std::string(name));
      if (widgetIt == cfg.widgets.end()) {
        return nullptr;
      }
      return &widgetIt->second;
    };
    const auto valueInConfig = [&](const Config& cfg, std::string_view name,
                                   std::string_view key) -> std::optional<WidgetSettingValue> {
      const auto* widget = widgetInConfig(cfg, name);
      if (widget == nullptr) {
        return std::nullopt;
      }
      const auto settingIt = widget->settings.find(std::string(key));
      if (settingIt == widget->settings.end()) {
        return std::nullopt;
      }
      return settingIt->second;
    };
    const auto tableInConfig = [&](
                                   const Config& cfg, std::string_view name, std::string_view key
                               ) -> std::optional<std::unordered_map<std::string, std::string>> {
      const auto* widget = widgetInConfig(cfg, name);
      if (widget == nullptr) {
        return std::nullopt;
      }
      const auto tableIt = widget->tables.find(std::string(key));
      if (tableIt == widget->tables.end()) {
        return std::nullopt;
      }
      return tableIt->second;
    };

    std::string widgetType(widgetName);
    if (const auto* withWidget = widgetInConfig(withOverride, widgetName); withWidget != nullptr) {
      widgetType = withWidget->type;
    } else if (const auto* withoutWidget = widgetInConfig(withoutOverride, widgetName); withoutWidget != nullptr) {
      widgetType = withoutWidget->type;
    }

    const auto field = findWidgetSettingField(widgetType, settingKey);
    if (field.has_value() && field->type == schema::WidgetSettingType::StringMap) {
      const auto withTable = tableInConfig(withOverride, widgetName, settingKey);
      const auto withoutTable = tableInConfig(withoutOverride, widgetName, settingKey);
      if (!withTable.has_value() && !withoutTable.has_value()) {
        return false;
      }
      return withTable.value_or(std::unordered_map<std::string, std::string>{})
          != withoutTable.value_or(std::unordered_map<std::string, std::string>{});
    }
    const auto withValue = valueInConfig(withOverride, widgetName, settingKey);
    const auto withoutValue = valueInConfig(withoutOverride, widgetName, settingKey);
    if (!withValue.has_value() && !withoutValue.has_value()) {
      return false;
    }
    if (!field.has_value()) {
      if (!withValue.has_value() || !withoutValue.has_value()) {
        return true;
      }
      return !widgetSettingValuesEqual(*withValue, *withoutValue);
    }
    if (field->type == schema::WidgetSettingType::OptionalDouble || field->inheritsFromBar) {
      if (!withValue.has_value() || !withoutValue.has_value()) {
        return true;
      }
      return !widgetSettingValuesEqual(*withValue, *withoutValue);
    }

    const auto resolvedValue = [&](const Config& cfg) -> WidgetSettingValue {
      if (const auto value = valueInConfig(cfg, widgetName, settingKey); value.has_value()) {
        return *value;
      }
      return field->defaultValue;
    };

    return !widgetSettingValuesEqual(resolvedValue(withOverride), resolvedValue(withoutOverride));
  }

  namespace {

    // The manifest-declared default for a plugin-level setting key, mirroring the
    // plugin settings editor's spec assembly: plugin [[setting]] fields first, then
    // each [[panel]] entry's shell placement specs and panel-declared fields.
    std::optional<WidgetSettingValue> pluginSettingDefault(std::string_view pluginId, std::string_view settingKey) {
      const auto* manifest = scripting::PluginRegistry::instance().findManifest(pluginId);
      if (manifest == nullptr) {
        return std::nullopt;
      }
      const auto fieldDefault =
          [&](const std::vector<scripting::ManifestField>& fields) -> std::optional<WidgetSettingValue> {
        const auto it = std::ranges::find_if(fields, [&](const scripting::ManifestField& field) {
          return field.key == settingKey;
        });
        if (it == fields.end()) {
          return std::nullopt;
        }
        return it->defaultValue();
      };
      if (auto value = fieldDefault(manifest->settings)) {
        return value;
      }
      for (const auto& entry : manifest->entries) {
        if (entry.kind != scripting::PluginEntryKind::Panel) {
          continue;
        }
        for (const auto& spec : pluginPanelShellSettingSpecs(entry)) {
          if (spec.schema.key == settingKey) {
            return spec.schema.defaultValue;
          }
        }
        if (auto value = fieldDefault(entry.settings)) {
          return value;
        }
      }
      return std::nullopt;
    }

  } // namespace

  bool pluginSettingOverrideIsEffective(
      std::string_view pluginId, std::string_view settingKey, const Config& withOverride, const Config& withoutOverride
  ) {
    const auto valueInConfig = [&](const Config& cfg) -> std::optional<WidgetSettingValue> {
      const auto pluginIt = cfg.plugins.pluginSettings.find(std::string(pluginId));
      if (pluginIt == cfg.plugins.pluginSettings.end()) {
        return std::nullopt;
      }
      const auto keyIt = pluginIt->second.find(std::string(settingKey));
      if (keyIt == pluginIt->second.end()) {
        return std::nullopt;
      }
      return keyIt->second;
    };
    const auto withValue = valueInConfig(withOverride);
    const auto withoutValue = valueInConfig(withoutOverride);
    if (!withValue.has_value() && !withoutValue.has_value()) {
      return false;
    }

    const auto defaultValue = pluginSettingDefault(pluginId, settingKey);
    if (!defaultValue.has_value()) {
      // Unknown key (plugin not loaded or stale override): presence alone decides.
      if (!withValue.has_value() || !withoutValue.has_value()) {
        return true;
      }
      return !widgetSettingValuesEqual(*withValue, *withoutValue);
    }
    return !widgetSettingValuesEqual(withValue.value_or(*defaultValue), withoutValue.value_or(*defaultValue));
  }

} // namespace settings
