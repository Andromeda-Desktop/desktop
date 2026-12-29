#include "shell/launcher/launcher.h"

#include "app/launcher_feature.h"
#include "app/live/live_sources.h"
#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "cli/schema_msg.h"
#include "clipboard/clipboard_service.h"
#include "clipboard/clipboard_settings.h"
#include "compositors/settings_control.h"
#include "compositors/virtual_keyboard_service.h"
#include "config/config_service.h"
#include "core/files/file_watcher.h"
#include "core/log.h"
#include "core/timer_manager.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "launcher/clipboard_provider.h"
#include "launcher/dmenu_ipc.h"
#include "launcher/dmenu_provider.h"
#include "launcher/files_provider.h"
#include "launcher/launcher_provider.h"
#include "launcher/launcher_settings.h"
#include "launcher/plugin_launcher_provider.h"
#include "launcher/store_provider.h"
#include "notification/notification_manager.h"
#include "notification/notifications.h"
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "scripting/plugins_config.h"
#include "shell/clipboard/clipboard_paste.h"
#include "shell/live_activity.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_provider.h"
#include "shell/settings/settings_window.h"
#include "shell/shortcuts/shortcut_services.h"
#include "system/app_launch_ipc.h"
#include "util/string_utils.h"
#include "widgets/plugin_setting_specs.h"

#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("dmenu");

  LauncherServices launcherServices(ShellServices& services, std::function<void(bool isImage)> pasteCopied) {
    return {
        .config = services.get<ConfigService>(),
        .panels = services.get<PanelManager>(),
        .platform = services.get<CompositorPlatform>(),
        .wayland = services.get<ShellWaylandConnection>(),
        .theme = services.get<noctalia::theme::ThemeService>(),
        .liveAppearance = services.get<LiveAppearanceSync>(),
        .settingsWindow = services.get<SettingsWindow>(),
        .ipc = services.get<IpcService>(),
        .session = services.get<SessionActionRunner>(),
        .notifications = services.get<NotificationManager>(),
        .toast = services.get<ToastOverlay>(),
        .desktopIcons = services.get<DesktopIcons>(),
        .clipboard = services.get<ClipboardService>(),
        .timers = services.get<CountdownService>(),
        .calculator = services.get<CalculatorService>(),
        .http = services.get<HttpClient>(),
        .thumbnails = services.get<ThumbnailService>(),
        .textures = services.get<AsyncTextureCache>(),
        .accounts = services.find<AccountsService>(),
        .bus = services.find<SessionBus>(),
        .appMenus = [&services] { return services.find<AppMenuRegistrar>(); },
        .brightness = [&services] { return services.find<BrightnessService>(); },
        .pipewire = [&services] { return services.find<PipeWireService>(); },
        .people = [&services] { return services.find<PeopleService>(); },
        .link = [&services] { return services.find<LinkService>(); },
        .switchUser = services.get<UserSwitch>().to,
        .installProgress = [&services] { services.get<LiveActivities>().refresh(); },
        .pasteCopied = std::move(pasteCopied),
    };
  }

  class LauncherShellFeature final : public shell_features::Feature {
  public:
    explicit LauncherShellFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_panels(services.get<PanelManager>()) {}

    void registerPanels(PanelManager& panels) override {
      m_launcher = makeLauncher(
          launcherServices(m_services, [this](bool isImage) { paste(isImage); }), m_services.get<ShortcutServices>()
      );
      m_panel = m_launcher.panel.get();
      m_panel->setDefaultFilesResolver([]() -> std::optional<Launcher::DefaultApp> {
        auto choice = resolveDefaultApp("files");
        if (!choice.has_value()) {
          return std::nullopt;
        }
        return Launcher::DefaultApp{.entry = std::move(choice->entry), .action = std::move(choice->action)};
      });
      panels.registerPanel("launcher", std::move(m_launcher.panel));
    }

    void start() override {
      pluginsChanged();
      readMenus();
      m_config.addReloadCallback(
          // The launcher's providers answer the open query from any setting.
          [this](const ConfigChangeSet&) { return m_panels.isOpenPanel("launcher"); },
          [this] { m_panel->syncUsageOrderingState(); }, "launcher-usage"
      );
      m_config.addReloadCallback(
          [](const ConfigChangeSet& change) {
            return change.changed([](const Config& config) { return std::tie(launcherSettings(config).dmenu); });
          },
          [this] { readMenus(); }, "dmenu-providers"
      );
      m_services.get<SettingsWindow>().setResetLauncherUsage([this] {
        m_panel->clearUsage();
        notify::info(
            kShellNotificationAppName, i18n::tr("notifications.internal.launcher-usage-reset"),
            i18n::tr("notifications.internal.launcher-usage-reset-success"), NoticeTarget::Nothing{}
        );
      });
      live_sources::addStoreInstalls(m_services.get<LiveActivities>(), [this] { return m_launcher.store; });
    }

    void registerIpc(IpcService& ipc) override {
      ipc.bind(noctalia::cli::msg::launcherRun, [this](const std::string& args) { return runResult(args); });
      m_menus.setLauncher({
          .addProvider = [this](std::unique_ptr<LauncherProvider> provider) {
            m_panel->addProvider(std::move(provider));
          },
          .setScopedProvider = [this](std::string_view providerId, std::string_view placeholder) {
            m_panel->setScopedProvider(providerId, placeholder);
          },
          .clearProvidersWithIdPrefix =
              [this](std::string_view prefix) { m_panel->clearProvidersWithIdPrefix(prefix); },
          .isOpen = [this] { return m_panels.isOpenPanel("launcher"); },
          .open = [this] { m_panels.openPanel("launcher", PanelOpenRequest{}); },
      });
      (void)m_menus.start();
    }

    void addPollSources(std::vector<PollSource*>& sources) override {
      sources.push_back(m_launcher.files);
      sources.push_back(&m_menus);
    }

    void compositorSettings(const SettingsControl& settings) override {
      m_launcher.settings->onCompositorSettings(settings.lastFailure());
    }
    void clipboardChanged() override { m_launcher.clipboard->warmThumbnails(); }
    void pluginsChanged() override;
    void stop() override { m_menus.setLauncher({}); }

  private:
    void readMenus();
    [[nodiscard]] std::string runResult(const std::string& args);

    void paste(bool isImage) {
      m_paste.start(std::chrono::milliseconds(150), [this, isImage] {
        // The copied text is for the window, not for the field of a panel that opened over it.
        if (!m_panels.isOpen() || m_panels.isClosing()) {
          (void)clipboard_paste::pasteEntry(
              isImage, ClipboardAutoPasteMode::Auto, m_services.get<VirtualKeyboardService>()
          );
        }
      });
    }

    ShellServices& m_services;
    ConfigService& m_config;
    PanelManager& m_panels;
    LauncherFeature m_launcher;  // its providers; the panel itself went to the panel manager
    Launcher* m_panel = nullptr; // the panel manager owns it
    DmenuIpcService m_menus;
    Timer m_paste;
  };

  void LauncherShellFeature::pluginsChanged() {
    m_panel->clearDynamicProviders();
    const auto& pluginSettings = m_config.config().features.get<settings::PluginSettings>().byPlugin;
    static const std::unordered_map<std::string, WidgetSettingValue> kNoOverrides;

    for (const auto& resolved :
         scripting::PluginRegistry::instance().entriesOfKind(scripting::PluginEntryKind::LauncherProvider)) {
      if (resolved.entry == nullptr || resolved.manifest == nullptr) {
        continue;
      }
      // Launcher providers have no per-instance config, only plugin-level settings.
      auto seeded = scripting::seedEntrySettings(*resolved.entry, kNoOverrides);
      const auto own = pluginSettings.find(resolved.manifest->id);
      scripting::mergePluginSettings(
          *resolved.manifest, own != pluginSettings.end() ? own->second : kNoOverrides, seeded
      );

      std::vector<LauncherCategory> categories;
      categories.reserve(resolved.entry->launcherCategories.size());
      for (const auto& category : resolved.entry->launcherCategories) {
        categories.push_back(LauncherCategory{.label = category.label, .glyphName = category.glyph});
      }

      m_panel->addProvider(
          std::make_unique<PluginLauncherProvider>(
              scripting::PluginRuntimeContext{
                  .entryId = resolved.fullId(),
                  .sourcePath = resolved.sourcePath,
                  .pluginDir = resolved.pluginDir,
                  .settings = std::move(seeded),
                  .scriptApi = m_services.get<scripting::ScriptApiContext>(),
                  .fileWatcher = &m_services.get<FileWatcher>(),
                  .httpClient = &m_services.get<HttpClient>(),
                  .clipboard = &m_services.get<ClipboardService>(),
              },
              PluginLauncherProviderOptions{
                  .displayName = resolved.manifest->name,
                  .prefix = resolved.entry->launcherPrefix,
                  .glyph = resolved.entry->launcherGlyph,
                  .globalSearch = resolved.entry->launcherGlobalSearch,
                  .debounceMs = resolved.entry->launcherDebounceMs,
                  .categories = std::move(categories),
              }
          )
      );
    }
  }

  void LauncherShellFeature::readMenus() {
    m_panel->clearProvidersWithIdPrefix("dmenu.");
    for (const auto& entry : launcherSettings(m_config.config()).dmenu.entries) {
      if (entry.command.empty() && !entry.freeform) {
        kLog.warn("[{}] missing command, skipping", entry.id);
        continue;
      }
      if (entry.prefix.value_or("").empty() && !entry.global) {
        kLog.warn("[{}] no prefix and global=false; unreachable until configured", entry.id);
      }
      m_panel->addProvider(std::make_unique<DmenuProvider>(entry, &m_services.get<ClipboardService>()));
    }
  }

  std::string LauncherShellFeature::runResult(const std::string& args) {
    const std::string text = StringUtils::trim(args);
    const std::size_t space = text.find(' ');
    if (space == std::string::npos) {
      return "error: launcher-run needs a provider and an id\n";
    }
    if (!m_panel->runResult(text.substr(0, space), StringUtils::trim(std::string_view(text).substr(space + 1)))) {
      return std::format("error: no launcher result \"{}\"\n", text);
    }
    return "ok\n";
  }

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> launcher(ShellServices& services) {
    return std::make_unique<LauncherShellFeature>(services);
  }

} // namespace shell_features
