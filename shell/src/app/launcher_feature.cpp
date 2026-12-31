#include "app/launcher_feature.h"

#include "app/launcher_hooks.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "compositors/compositor_link_settings.h"
#include "config/locale_settings.h"
#include "calculator/calculator_service.h"
#include "clipboard/clipboard_service.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "compositors/settings_control.h"
#include "compositors/settings_writes.h"
#include "compositors/shell_wayland_connection.h"
#include "compositors/shortcut_actions.h"
#include "config/theme_settings.h"
#include "core/deferred_call.h"
#include "core/process/process.h"
#include "countdown/countdown_service.h"
#include "dbus/andromeda/people_service.h"
#include "dbus/andromeda/store_service.h"
#include "dbus/appmenu/app_menu_registrar.h"
#include "dbus/desktop_file_ops.h"
#include "dbus/link/link_service.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "launcher/app_provider.h"
#include "launcher/clipboard_provider.h"
#include "launcher/command_provider.h"
#include "launcher/emoji_provider.h"
#include "launcher/files_provider.h"
#include "launcher/focus_provider.h"
#include "launcher/launcher_settings.h"
#include "launcher/math_provider.h"
#include "launcher/menu_provider.h"
#include "launcher/panel_provider.h"
#include "launcher/people_provider.h"
#include "launcher/quicklink_provider.h"
#include "launcher/script_provider.h"
#include "launcher/session_provider.h"
#include "launcher/snippet_provider.h"
#include "launcher/sticker_provider.h"
#include "launcher/store_provider.h"
#include "launcher/symbol_provider.h"
#include "launcher/timer_provider.h"
#include "launcher/wallpaper_provider.h"
#include "launcher/web_search_provider.h"
#include "launcher/window_provider.h"
#include "net/http_client.h"
#include "net/url_open.h"
#include "notification/notification_manager.h"
#include "notification/notifications.h"
#include "pipewire/audio_settings.h"
#include "pipewire/pipewire_service.h"
#include "shell/auth/person_avatar.h"
#include "shell/bar/widgets/app_menu_source.h"
#include "shell/desktop_layer/desktop_icons.h"
#include "shell/launcher/launcher.h"
#include "shell/osd/toast_overlay.h"
#include "shell/settings/settings_provider.h"
#include "shell/settings/settings_window.h"
#include "system/brightness_service.h"
#include "theme/live_appearance_sync.h"
#include "theme/theme_service.h"
#include "time/time_format.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  bool overviewCloseOnLaunchEnabled(const ConfigService& configService) {
    if (compositors::isAndromeda()) {
      return compositorLinkSettings(configService.config()).overviewClosesOnLaunch;
    }
    return false;
  }

  CommandProvider::Hooks commandHooks(const LauncherServices& services) {
    auto& config = services.config;
    auto& platform = services.platform;
    auto& ipc = services.ipc;
    auto& appearance = services.liveAppearance;
    auto& toast = services.toast;
    return {
        .run =
            [&ipc, &platform](const std::string& action) {
              if (const auto command = settings::shellCommand(action)) {
                return !ipc.execute(*command).starts_with("error");
              }
              return platform.andromedaRuntime().requestAction(action);
            },
        .level = [&config, &platform, brightnessOf = services.brightness,
                  pipewire = services.pipewire](std::string_view level) -> std::optional<CommandProvider::Level> {
          if (level == "brightness") {
            const BrightnessService* brightness = brightnessOf();
            const auto* display =
                brightness != nullptr ? brightness->findByOutput(platform.preferredInteractiveOutput()) : nullptr;
            return display != nullptr && display->controllable
                ? std::optional(CommandProvider::Level{.value = display->brightness * 100.0}) : std::nullopt;
          }
          const bool volume = level == "volume";
          const PipeWireService* audio = pipewire();
          const AudioNode* node = audio == nullptr ? nullptr
              : volume ? audio->defaultSink() : audio->defaultSource();
          if (node == nullptr) {
            return std::nullopt;
          }
          return CommandProvider::Level{
              .value = node->volume * 100.0,
              .max = std::round(maxAudioVolume(audioSettings(config.config())) * 100.0F)
          };
        },
        .compositor = [&appearance]() -> const SettingsControl* { return appearance.settingsControl(); },
        .failed =
            [&toast](const std::string& title) {
              toast.showProblem(i18n::tr("launcher.commands.failed", "name", title));
            },
    };
  }

  SettingsProvider::Hooks settingsHooks(const LauncherServices& services) {
    auto& config = services.config;
    auto& window = services.settingsWindow;
    auto& appearance = services.liveAppearance;
    auto& toast = services.toast;
    return {
        .environment =
            [&window, &appearance] {
              auto environment = window.buildRegistryEnvironment(/*triggerWallpaperAccent=*/false);
              // The window knows the compositor's settings only while it is open.
              const SettingsControl* compositor = appearance.settingsControl();
              if (environment.compositorSettings == nullptr && compositor != nullptr && compositor->ready()) {
                environment.compositorSettings = compositor;
              }
              return environment;
            },
        .write =
            [&config, &appearance](settings::SettingWrite write) {
              const auto compositorWrites = settings::takeCompositorWrites(write, config);
              bool changed = false;
              if ((!write.values.empty() || !write.clears.empty() || !write.stashes.empty())
                  && !config.mutateOverrides(write.values, write.clears, &changed, write.stashes)) {
                return false;
              }
              SettingsControl* compositor = appearance.settingsControl();
              if (compositorWrites.empty()) {
                return true;
              }
              if (compositor == nullptr || !compositor->ready()) {
                return false;
              }
              settings::commitCompositorWrites(*compositor, config, compositorWrites);
              return true;
            },
        .failed =
            [&toast](const std::string& title) {
              toast.showProblem(i18n::tr("launcher.actions.setting-failed", "name", title));
            },
    };
  }

  std::unique_ptr<PeopleProvider> makePeopleProvider(const LauncherServices& services) {
    return std::make_unique<PeopleProvider>(
        [peopleOf = services.people] {
          std::vector<PeopleProvider::Person> people;
          for (const AuthPerson& person : authPeople(peopleOf())) {
            people.push_back({
                .login = person.login,
                .name = person.name,
                .picture = person.picture,
                .initial = personInitial(person.name),
                .color = personColorHex(person.login),
                .loggedIn = person.loggedIn,
            });
          }
          return people;
        },
        services.switchUser
    );
  }

  std::function<void(const std::filesystem::path&)> pathOpener(PanelManager& panels) {
    return [&panels](const std::filesystem::path& path) {
      panels.requestActivationToken("launcher", [path = path.string()](const std::string& token) {
        (void)net::openFile(path, token);
      });
    };
  }

  std::function<void(const std::filesystem::path&)> pathTrasher(DesktopIcons& icons, ToastOverlay& toast) {
    return [&icons, &toast](const std::filesystem::path& path) {
      const std::string name = path.filename().string();
      DesktopFileOps* ops = icons.fileOps();
      const bool started = ops != nullptr && ops->trash({path}, [&icons, &toast, name](bool done) {
        if (!done) {
          return; // the job's own error is shown by setOnError
        }
        toast.show(i18n::tr("launcher.actions.trashed", "name", name), [&icons] {
          if (DesktopFileOps* undo = icons.fileOps(); undo != nullptr) {
            (void)undo->undo();
          }
        });
      });
      if (!started) {
        toast.showProblem(i18n::tr("launcher.actions.trash-failed", "name", name));
      }
    };
  }

  ScriptProvider::Hooks scriptHooks(const LauncherServices& services) {
    auto& clipboard = services.clipboard;
    return {
        .run =
            [](std::vector<std::string> argv, std::function<void(ScriptProvider::Finished)> done) {
              constexpr std::size_t kMaxOutput = 1024UL * 1024;
              return process::runAsync(
                  argv,
                  process::RunCallbacks{.onExit =
                                            [done = std::move(done)](const process::RunResult& result) {
                                              DeferredCall::callLater([done, end = ScriptProvider::Finished{
                                                                                 .exitCode = result.exitCode,
                                                                                 .out = result.out,
                                                                                 .err = result.err}] { done(end); });
                                            }},
                  process::RunOptions{.maxOutputBytes = kMaxOutput}
              );
            },
        .notify =
            [](const std::string& title, const std::string& body, bool failed) {
              if (failed) {
                notify::error(i18n::tr("launcher.scripts.title"), title, body, NoticeTarget::Nothing{});
              } else {
                notify::info(i18n::tr("launcher.scripts.title"), title, body, NoticeTarget::Nothing{});
              }
            },
        .copy = [&clipboard](const std::string& text) { (void)clipboard.copyText(text); },
        .open = pathOpener(services.panels),
    };
  }

  SnippetProvider::Hooks snippetHooks(const LauncherServices& services) {
    auto& config = services.config;
    auto& clipboard = services.clipboard;
    auto& toast = services.toast;
    return {
        .copy =
            [&clipboard](const std::string& text, bool secret) {
              return secret ? clipboard.copySecretText(text) : clipboard.copyText(text);
            },
        .clipboard = [&clipboard] { return clipboard.clipboardText(); },
        .clock =
            [&config] {
              return launcher::SnippetValues{
                  .date = formatLocaleDate(),
                  .time = formatLocalTime(localeSettings(config.config()).timeFormat.c_str()),
                  .clipboard = std::nullopt,
              };
            },
        .open = pathOpener(services.panels),
        .trash = pathTrasher(services.desktopIcons, toast),
        .saved =
            [&toast](const std::string& name, bool ok) {
              const char* said = ok ? "launcher.snippets.saved" : "launcher.snippets.not-saved";
              toast.show(i18n::tr(said, "name", name));
            },
    };
  }

  // `apps` opens what the store installed.
  std::unique_ptr<StoreProvider> makeStoreProvider(const LauncherServices& services, AppProvider& apps) {
    auto& config = services.config;
    // Any entry with the app's id, also one from a package: then the app is here.
    const auto entryOf = [](const std::string& id) -> const DesktopEntry* {
      return StoreProvider::entryOf(windowDesktopEntries(), id);
    };
    const std::vector<std::string> answer{"shell", "launcher", "providers", "store", "global"};
    return std::make_unique<StoreProvider>(
        std::make_unique<StoreBusService>(*services.bus),
        StoreProvider::Hooks{
            .allowed = [&config]() -> std::optional<bool> {
              const auto& providers = launcherSettings(config.config()).providers;
              const auto it = std::ranges::find(providers, "store", &LauncherProviderConfig::name);
              return it != providers.end() ? it->global : std::nullopt;
            },
            .allow = [&config, answer](bool yes) { (void)config.setOverride(answer, yes); },
            .starts = [](const std::string& text) {
              return std::ranges::any_of(desktopEntries(), [&text](const DesktopEntry& e) {
                return StoreProvider::startsWord(StringUtils::foldForSearch(e.name), text);
              });
            },
            .installed = [entryOf](const std::string& id) { return entryOf(id) != nullptr; },
            .named = [](const std::string& name) { return std::ranges::contains(desktopEntries(), name, &DesktopEntry::name); },
            .open =
                [entryOf, &apps](const std::string& id) {
                  if (const DesktopEntry* entry = entryOf(id); entry != nullptr) {
                    apps.launchEntry(*entry, nullptr);
                  }
                },
            .hasWindow = [entryOf] { return entryOf("dev.andromeda.AppStore") != nullptr; },
            .show =
                [entryOf, &apps](const std::string& id) {
                  if (const DesktopEntry* store = entryOf("dev.andromeda.AppStore"); store != nullptr) {
                    // Activate carries no address: the command line does, and hands it to a store that runs already.
                    DesktopEntry page = *store;
                    page.dbusActivatable = false;
                    page.exec = "andromeda-app-store appstream:" + id;
                    apps.launchEntry(page, nullptr);
                  }
                },
            .ended =
                [](const StoreApp& app, const std::string& reason) {
                  if (reason.empty()) {
                    notify::info(
                        i18n::tr("launcher.providers.store.title"), i18n::tr("launcher.store.done-title", "name", app.name),
                        i18n::tr("launcher.store.done-body"), NoticeTarget::App{app.id}, StoreProvider::iconOf(app)
                    );
                  } else {
                    notify::error(
                        i18n::tr("launcher.providers.store.title"),
                        i18n::tr("launcher.store.failed-title", "name", app.name), StoreProvider::failureText(reason),
                        NoticeTarget::App{"dev.andromeda.AppStore"}
                    );
                  }
                },
            .progress = services.installProgress,
        }
    );
  }

  std::unique_ptr<FilesProvider>
  makeFilesProvider(const LauncherServices& services, const ActivationTokenRequest& activation) {
    auto files = std::make_unique<FilesProvider>(&services.clipboard, services.bus, activation);
    files->setHooks({
        .trash = pathTrasher(services.desktopIcons, services.toast),
        .phones =
            [linkOf = services.link] {
              std::vector<std::pair<std::string, std::string>> phones;
              if (const LinkService* link = linkOf(); link != nullptr) {
                for (const LinkDevice& device : link->devices()) {
                  if (device.connected) {
                    phones.emplace_back(device.id, device.name);
                  }
                }
              }
              return phones;
            },
        .send =
            [linkOf = services.link](const std::string& device, const std::filesystem::path& path) {
              if (LinkService* link = linkOf(); link != nullptr) {
                (void)link->sendFiles(device, {path.string()});
              }
            },
    });
    return files;
  }

  void connectApps(Launcher& panel, const LauncherServices& services) {
    auto& config = services.config;
    auto& platform = services.platform;
    panel.setWindowCounter([&platform](const std::string& entryPath) {
      std::size_t windows = 0;
      for (const auto& run : app_identity::resolveRunningApps(platform.runningAppIds(), windowDesktopEntries())) {
        if (run.entry.path == entryPath) {
          windows += platform.windowsForApp(run.runningLower, run.runningLower).size();
        }
      }
      return windows;
    });
    panel.setQuitAppCallback([&platform](const std::string& entryPath, bool force) {
      for (const auto& run : app_identity::resolveRunningApps(platform.runningAppIds(), windowDesktopEntries())) {
        if (run.entry.path != entryPath) {
          continue;
        }
        for (const ToplevelInfo& window : platform.windowsForApp(run.runningLower, run.runningLower)) {
          if (!force) {
            platform.closeToplevelInfo(window);
          } else if (window.exactIdentity) {
            (void)platform.commandWindow(window.identifier, CompositorPlatform::WindowCommand::Kill);
          }
        }
      }
    });
    panel.setOnAppLaunchCallback([&config, &platform] {
      if (!overviewCloseOnLaunchEnabled(config)) {
        return;
      }
      (void)platform.closeOverview();
    });
  }

} // namespace

LauncherFeature makeLauncher(const LauncherServices& services, const ShortcutServices& shortcuts) {
  auto& config = services.config;
  auto& platform = services.platform;
  auto& clipboard = services.clipboard;
  LauncherFeature feature{.panel = createLauncher(&config, services.accounts, &services.textures)};
  Launcher& panel = *feature.panel;
  const ActivationTokenRequest activation = launcherActivationOf(services.panels);

  auto apps = std::make_unique<AppProvider>(&config, &platform, launcherSurfaceOf(services.panels));
  AppProvider& appProvider = *apps;
  panel.addProvider(std::move(apps));
  panel.addProvider(std::make_unique<WallpaperProvider>(
      &config, &services.wayland, [&config, &theme = services.theme] {
        const ThemeMode mode =
            wallpaper::effectiveThemeMode(shellThemeMode(themeSettings(config.config())), theme.isLightMode());
        return wallpaper::resolveGlobalWallpaperDirectory(wallpaperSettings(config.config()), mode);
      }
  ));
  panel.addProvider(std::make_unique<WindowProvider>(&platform));
  panel.addProvider(std::make_unique<MenuProvider>(
      [&platform, bus = services.bus,
       menus = services.appMenus](std::function<void()> onChanged) -> std::shared_ptr<AppMenuSource> {
        const auto address = focusedAppMenuAddress(platform, menus());
        if (appMenuKey(address, bus != nullptr).empty()) {
          return nullptr;
        }
        return openAppMenu(*address, platform, bus, std::move(onChanged));
      }
  ));
  panel.addProvider(std::make_unique<PanelProvider>(panelHooksOf(services.panels, config, shortcuts)));
  panel.addProvider(std::make_unique<CommandProvider>(commandHooks(services)));
  auto settings = std::make_unique<SettingsProvider>(services.panels, config, settingsHooks(services));
  feature.settings = settings.get();
  panel.addProvider(std::move(settings));
  panel.addProvider(std::make_unique<SessionProvider>(&config, sessionHooksOf(services.session)));
  if (services.people() != nullptr) {
    panel.addProvider(makePeopleProvider(services));
  }
  panel.addProvider(std::make_unique<WebSearchProvider>(activation, &platform, &clipboard));
  panel.addProvider(std::make_unique<QuicklinkProvider>(&config, activation, &platform, &clipboard));
  const std::filesystem::path configDir = FileUtils::configDir();
  panel.addProvider(std::make_unique<ScriptProvider>(configDir / "scripts", scriptHooks(services)));
  panel.addProvider(std::make_unique<SnippetProvider>(configDir / "snippets", snippetHooks(services)));
  panel.addProvider(std::make_unique<FocusProvider>(&services.notifications));
  panel.addProvider(std::make_unique<TimerProvider>(services.timers, config));
  panel.addProvider(std::make_unique<MathProvider>(&clipboard, services.calculator));
  panel.addProvider(std::make_unique<EmojiProvider>(&clipboard, &config));
  auto history = std::make_unique<ClipboardProvider>(&clipboard, services.bus, activation);
  feature.clipboard = history.get();
  history->warmThumbnails();
  panel.addProvider(std::move(history));
  panel.addProvider(std::make_unique<StickerProvider>(&services.http, &clipboard));
  panel.addProvider(std::make_unique<SymbolProvider>(&clipboard));
  if (services.bus != nullptr) {
    auto store = makeStoreProvider(services, appProvider);
    feature.store = store.get();
    panel.addProvider(std::move(store));
  }
  auto files = makeFilesProvider(services, activation);
  feature.files = files.get();
  panel.addProvider(std::move(files));

  panel.setCopiedActivationCallback(services.pasteCopied);
  panel.setThumbnails(services.thumbnails);
  panel.setCompositorKeys([&appearance = services.liveAppearance]() -> SettingsControl* {
    SettingsControl* compositor = appearance.settingsControl();
    return compositor != nullptr && compositor->ready() ? compositor : nullptr;
  });
  panel.setAddToDesktopCallback([&icons = services.desktopIcons](const std::filesystem::path& entry) {
    icons.addShortcut(entry);
  });
  connectApps(panel, services);
  return feature;
}
