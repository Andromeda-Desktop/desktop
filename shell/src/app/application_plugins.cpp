#include "application.h"
#include "clipboard/clipboard_service.h"
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_panel_shell.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "scripting/plugins_config.h"
#include "shell/panel/plugin_panel.h"
#include "widgets/plugin_setting_specs.h"

void Application::tellPluginsChanged() {
  for (const auto& feature : m_features) {
    feature->pluginsChanged();
  }
}

void Application::reloadPluginPanels() {
  // Retire the previously registered plugin panels (closing any that are open),
  // then register the current enabled set under their canonical full ids.
  for (const auto& id : m_pluginPanelIds) {
    m_panelManager.unregisterPanel(id);
  }
  m_pluginPanelIds.clear();

  auto& registry = scripting::PluginRegistry::instance();
  const auto& pluginSettings = m_configService.config().features.get<settings::PluginSettings>().byPlugin;
  static const std::unordered_map<std::string, WidgetSettingValue> kNoOverrides;

  for (const auto& resolved : registry.entriesOfKind(scripting::PluginEntryKind::Panel)) {
    if (resolved.entry == nullptr || resolved.manifest == nullptr) {
      continue;
    }
    // Panels are singletons: plugin_settings holds both plugin-level and entry-level keys.
    const auto psIt = pluginSettings.find(resolved.manifest->id);
    const auto& overrides = psIt != pluginSettings.end() ? psIt->second : kNoOverrides;
    auto seeded = scripting::seedEntrySettings(*resolved.entry, overrides);
    scripting::mergePluginSettings(*resolved.manifest, overrides, seeded);
    const auto shellConfig = scripting::resolvePluginPanelShellConfig(*resolved.entry, seeded);

    std::string fullId = resolved.fullId();
    m_panelManager.registerPanel(
        fullId,
        std::make_unique<PluginPanel>(
            scripting::PluginRuntimeContext{
                .entryId = fullId,
                .sourcePath = resolved.sourcePath,
                .pluginDir = resolved.pluginDir,
                .settings = std::move(seeded),
                .scriptApi = m_scriptApi,
                .fileWatcher = &m_fileWatcher,
                .httpClient = &m_httpClient,
                .clipboard = &clipboardService(),
            },
            PluginPanelOptions{
                .width = resolved.entry->panelWidth,
                .height = resolved.entry->panelHeight,
                .widthFill = resolved.entry->panelWidthFill,
                .heightFill = resolved.entry->panelHeightFill,
                .heightContent = resolved.entry->panelHeightContent,
                .maxHeight = resolved.entry->panelMaxHeight,
                .dismissOnOutsideClick = resolved.entry->panelDismissOnOutsideClick,
                .keyboardFocus = resolved.entry->panelKeyboardFocus,
                .persistent = resolved.entry->panelPersistent,
                .captureKeys = resolved.entry->panelCaptureKeys,
                .shellConfig = shellConfig,
            }
        )
    );
    m_pluginPanelIds.push_back(std::move(fullId));
  }
}

void Application::reloadPluginLayers() {
  auto& registry = scripting::PluginRegistry::instance();
  const auto& pluginSettings = m_configService.config().features.get<settings::PluginSettings>().byPlugin;
  static const std::unordered_map<std::string, WidgetSettingValue> kNoOverrides;

  std::vector<PluginLayerHost::Definition> definitions;
  for (const auto& resolved : registry.entriesOfKind(scripting::PluginEntryKind::Layer)) {
    if (resolved.entry == nullptr || resolved.manifest == nullptr) {
      continue;
    }
    const auto psIt = pluginSettings.find(resolved.manifest->id);
    const auto& overrides = psIt != pluginSettings.end() ? psIt->second : kNoOverrides;
    auto seeded = scripting::seedEntrySettings(*resolved.entry, overrides);
    scripting::mergePluginSettings(*resolved.manifest, overrides, seeded);
    definitions.push_back(
        PluginLayerHost::Definition{
            .entryId = resolved.fullId(),
            .sourcePath = resolved.sourcePath,
            .pluginDir = resolved.pluginDir,
            .settings = std::move(seeded),
            .config = resolved.entry->layerConfig,
            .visible = resolved.entry->layerVisible,
        }
    );
  }
  m_pluginLayerHost.reload(std::move(definitions));
}

void Application::runPluginAutoUpdate() {
  // Each update runs off-thread and serializes per-source via a source lock, so a tick
  // that overlaps a still-running update queues behind it rather than racing (at 6h it never does).
  m_pluginManager.updateAutoUpdateScope(m_configService.config().features.get<PluginsConfig>().autoUpdate);
}
