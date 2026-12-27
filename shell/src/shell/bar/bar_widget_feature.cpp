#include "shell/bar/bar_widget_feature.h"

#include "config/config_validate.h"
#include "config/widget_config.h"
#include "core/log.h"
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

    // Throws what makes a load leave the widget out.
    void checkLoadedWidget(const std::string& name, const WidgetConfig& widget) {
      checkColorSettings(widgetSettingSchema(widget.type), widget.settings, "widget." + name + ".");
      if (widget.hasSetting("scale")) {
        (void)resolveWidgetContentScale(1.0F, &widget, "widget." + name + ".scale");
      }
      if (auto error = validateWidgetSemantics(widget.type, &widget); error.has_value()) {
        throw std::runtime_error("widget." + name + ": " + *error);
      }
    }

    void readWidgets(const toml::table& root, Config& config) {
      const auto* widgetTbl = root["widget"].as_table();
      if (widgetTbl == nullptr) {
        return;
      }
      for (const auto& [name, node] : *widgetTbl) {
        const auto* entryTbl = node.as_table();
        if (entryTbl == nullptr) {
          continue;
        }

        const std::string widgetName(name.str());
        WidgetConfig wc = andromeda::config::readBarWidgetConfig(widgetName, *entryTbl, config);

        try {
          checkLoadedWidget(widgetName, wc);
          config.widgets[widgetName] = std::move(wc);
        } catch (const std::exception& e) {
          config.widgets.erase(widgetName);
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
      Config resolvedConfig;
      andromeda::config::seedBuiltinWidgets(resolvedConfig);
      for (const auto& [name, node] : *widgets) {
        const auto* tbl = node.as_table();
        if (tbl == nullptr) {
          continue;
        }
        const std::string nameStr(name.str());
        const std::string base = "widget." + nameStr;
        WidgetConfig wc = andromeda::config::readBarWidgetConfig(nameStr, *tbl, resolvedConfig);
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
          resolvedConfig.widgets[nameStr] = std::move(wc);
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
        resolvedConfig.widgets[nameStr] = std::move(wc);
      }
    }

    bool restoreWidget(Config& candidate, const Config& active, std::string_view ownerPath) {
      const auto name = andromeda::config::componentOwnerId(ownerPath, "widget.");
      if (!name.has_value()) {
        return false;
      }
      candidate.widgets.erase(*name);
      if (const auto activeWidget = active.widgets.find(*name); activeWidget != active.widgets.end()) {
        candidate.widgets.emplace(*name, activeWidget->second);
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

  const andromeda::config::HeldFeature& barWidgetsFeature() {
    static const andromeda::config::HeldFeature feature{
        .read = readWidgets,
        .validate = validateWidgets,
        .restore = restoreWidget,
        .overrideInEffect = overrideInEffect,
    };
    return feature;
  }

} // namespace settings
