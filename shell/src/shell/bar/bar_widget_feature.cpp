#include "shell/bar/bar_widget_feature.h"

#include "bar/bar_widget_config.h"
#include "config/config_validate.h"
#include "core/log.h"
#include "dock/dock_settings.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugin_registry.h"
#include "shell/bar/bar_widget_registry.h"
#include "time/time_format.h"

#include <stdexcept>
#include <string>
#include <utility>

namespace settings {
  namespace schema = andromeda::config::schema;

  namespace {

    constexpr Logger kLog("config");

    // The Windows taskbar takes the dock's place, so it starts with the dock's apps until it has a list of its own, an
    // empty one included.
    void seedTaskbarPins(Config& config) {
      auto& widgets = config.features.get<BarWidgets>().byName;
      const auto taskbar = widgets.find("windows_taskbar");
      if (taskbar != widgets.end() && !taskbar->second.hasSetting("pinned")) {
        taskbar->second.settings["pinned"] = dockSettings(config).pinned;
      }
    }

    // Throws what makes a load leave the widget out.
    void checkLoadedWidget(const std::string& name, const WidgetConfig& widget) {
      const std::string prefix = "widget." + name + ".";
      if (const auto* fields = typedWidgetSettingSchema(widget.type)) {
        checkColorSettings(*fields, widget.settings, prefix);
      } else {
        checkColorSettings(widgetSettingSchema(widget.type), widget.settings, prefix);
      }
      if (widget.hasSetting("scale")) {
        (void)resolveWidgetContentScale(1.0F, &widget, "widget." + name + ".scale");
      }
      if (auto error = validateWidgetSemantics(widget.type, &widget); error.has_value()) {
        throw std::runtime_error("widget." + name + ": " + *error);
      }
    }

    void readWidgets(const toml::table& widgetTbl, Config& config, schema::Diagnostics& /*diag*/) {
      BarWidgets& widgets = config.features.get<BarWidgets>();
      for (const auto& [name, node] : widgetTbl) {
        const auto* entryTbl = node.as_table();
        if (entryTbl == nullptr) {
          continue;
        }

        const std::string widgetName(name.str());
        WidgetConfig wc = andromeda::config::readBarWidgetConfig(widgetName, *entryTbl, widgets);

        try {
          checkLoadedWidget(widgetName, wc);
          widgets.byName[widgetName] = std::move(wc);
        } catch (const std::exception& e) {
          widgets.byName.erase(widgetName);
          kLog.warn("widget.{}: {}", widgetName, e.what());
        }
      }
    }

    void validateWidgets(
        const toml::table& root, schema::Diagnostics& diag, andromeda::config::ValidationScope& scope
    ) {
      const auto* widgets = root["widget"].as_table();
      if (widgets == nullptr) {
        return;
      }
      BarWidgets resolved;
      andromeda::config::seedBuiltinWidgets(resolved);
      for (const auto& [name, node] : *widgets) {
        const auto* tbl = node.as_table();
        if (tbl == nullptr) {
          continue;
        }
        const std::string nameStr(name.str());
        const std::string base = "widget." + nameStr;
        WidgetConfig wc = andromeda::config::readBarWidgetConfig(nameStr, *tbl, resolved);
        const std::string type = wc.type;
        auto& pluginRegistry =
            scope.once<scripting::PluginRegistry>([&root] { return scripting::candidatePluginRegistry(root); });
        const auto pluginEntry = pluginRegistry.resolve(type);
        const bool isPluginWidget =
            pluginEntry.has_value() && pluginEntry->entry->kind == scripting::PluginEntryKind::Widget;
        if (type == "sysmon" || type == "temp" || type == "custom_button") {
          continue;
        }
        if (!isBuiltInWidgetType(type) && !isPluginWidget) {
          diag.warn(base, "unrecognized widget type \"" + type + "\"");
          resolved.byName[nameStr] = std::move(wc);
          continue;
        }
        const auto fields = widgetSettingSchema(type, pluginRegistry);
        // Plugin widgets resolve their settings from a static plugin.toml manifest, so
        // unknown keys are flagged like any other widget.
        andromeda::config::validateSettingsMap(
            *tbl, fields, base, /*flagUnknown=*/true, diag, /*ignoreKeys=*/{"type"}, base
        );
        if (auto error = validateWidgetSemantics(type, &wc); error.has_value()) {
          diag.componentError(base, base, *error);
        }
        if (type == "clock") {
          if (const auto timezone = (*tbl)["timezone"].value<std::string>();
              timezone.has_value() && !isValidTimezone(*timezone)) {
            diag.componentError(
                base + ".timezone", base, "unknown timezone \"" + *timezone + "\"", "clock.timezone.unknown"
            );
          }
        }
        resolved.byName[nameStr] = std::move(wc);
      }
    }

    bool restoreWidget(Config& candidate, const Config& active, std::string_view ownerPath) {
      const auto name = andromeda::config::componentOwnerId(ownerPath, "widget.");
      if (!name.has_value()) {
        return false;
      }
      auto& kept = candidate.features.get<BarWidgets>().byName;
      const auto& running = active.features.get<BarWidgets>().byName;
      kept.erase(*name);
      if (const auto activeWidget = running.find(*name); activeWidget != running.end()) {
        kept.emplace(*name, activeWidget->second);
      }
      return true;
    }

    std::optional<bool>
    overrideInEffect(const std::vector<std::string>& path, const Config& withOverride, const Config& withoutOverride) {
      if (path.size() != 3 || path[0] != "widget") {
        return std::nullopt;
      }
      return widgetSettingOverrideIsEffective(path[1], path[2], withOverride, withoutOverride);
    }

  } // namespace

  const andromeda::config::FeatureSettings& barWidgetsFeature() {
    static const andromeda::config::FeatureSettings feature = [] {
      schema::SectionSpec row{
          .name = "widget",
          .read = readWidgets,
          .write = [](const Config& in) { return writeBarWidgets(in.features.get<BarWidgets>()); },
          // `validate` gives all of this section's warnings.
          .collectUnknown = [](const toml::table&, std::vector<std::string>&) {},
          .listPaths = [](std::vector<std::string>&) {},
          .checkAgainstDefaults = [](const toml::table&, schema::Diagnostics&) {},
          .sectionEqual = {},
          .allowUnknownPaths = {},
          .knowsPath = [](const std::vector<std::string>&) { return false; },
      };
      andromeda::config::FeatureSettings declared = andromeda::config::declareRootSection<BarWidgets>(
          andromeda::config::RootPlace::BeforeStore, std::move(row), barWidgetsEqual
      );
      declared.defaults = [] {
        BarWidgets widgets;
        andromeda::config::seedBuiltinWidgets(widgets);
        return std::any(std::move(widgets));
      };
      declared.validate = validateWidgets;
      declared.restore = restoreWidget;
      declared.overrides = {
          // The type says whose settings the table holds, also when a built-in widget has the same.
          .presenceIsSemantic = [](
                                    const std::vector<std::string>& path
                                ) { return path.size() == 3 && path[0] == "widget" && path[2] == "type"; },
          .overrideInEffect = overrideInEffect,
      };
      declared.amendConfig = seedTaskbarPins;
      return declared;
    }();
    return feature;
  }

} // namespace settings
