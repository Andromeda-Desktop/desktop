#include "alerts/battery_settings.h"
#include "bar/bar_widget_config.h"
#include "shell/bar/widget_factory.h"
#include "widgets/plugin_setting_specs.h"

#include "compositors/compositor_platform.h"
#include "config/accessibility_settings.h"
#include "clipboard/clipboard_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/output_selector.h"
#include "core/log.h"
#include "dock/dock_settings.h"
#include "shell/osk/osk_settings.h"
#include "shell/bar/widgets/active_window_widget.h"
#include "shell/bar/widgets/active_window_widget_definition.h"
#include "shell/bar/widgets/battery_widget.h"
#include "shell/bar/widgets/battery_widget_definition.h"
#include "shell/bar/widgets/bluetooth_widget.h"
#include "shell/bar/widgets/bluetooth_widget_definition.h"
#include "shell/bar/widgets/brightness_widget.h"
#include "shell/bar/widgets/brightness_widget_definition.h"
#include "shell/bar/widgets/clipboard_widget.h"
#include "shell/bar/widgets/clipboard_widget_definition.h"
#include "shell/bar/widgets/clock_widget.h"
#include "shell/bar/widgets/clock_widget_definition.h"
#include "shell/bar/widgets/control_center_widget.h"
#include "shell/bar/widgets/control_center_widget_definition.h"
#include "shell/bar/widgets/phone_widget.h"
#ifndef NDEBUG
#include "shell/bar/widgets/debug_indicator_widget.h"
#endif
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_registry.h"
#include "shell/bar/widgets/keyboard_layout_widget.h"
#include "shell/bar/widgets/keyboard_layout_widget_definition.h"
#include "shell/bar/widgets/launcher_widget.h"
#include "shell/bar/widgets/launcher_widget_definition.h"
#include "shell/bar/widgets/live_pill_widget.h"
#include "shell/bar/widgets/stats_widget_definition.h"
#include "shell/bar/widgets/live_pill_widget_definition.h"
#include "shell/bar/widgets/live_places_widget_definition.h"
#include "shell/bar/widgets/lock_keys_widget.h"
#include "shell/bar/widgets/lock_keys_widget_definition.h"
#include "shell/bar/widgets/media_widget.h"
#include "shell/bar/widgets/media_widget_definition.h"
#include "shell/bar/widgets/network_widget.h"
#include "shell/bar/widgets/network_widget_definition.h"
#include "shell/bar/widgets/nightlight_widget.h"
#include "shell/bar/widgets/notification_widget.h"
#include "shell/bar/widgets/notification_widget_definition.h"
#include "shell/bar/widgets/on_screen_keyboard_widget.h"
#include "shell/bar/widgets/on_screen_keyboard_widget_definition.h"
#include "shell/bar/widgets/plugin_widget.h"
#include "shell/bar/widgets/power_profile_widget.h"
#include "shell/bar/widgets/privacy_widget.h"
#include "shell/bar/widgets/privacy_widget_definition.h"
#include "shell/bar/widgets/safe_mode_widget.h"
#include "shell/bar/widgets/screenshot_widget.h"
#include "shell/bar/widgets/window_menu_widget.h"
#include "shell/bar/widgets/screenshot_widget_definition.h"
#include "shell/bar/widgets/session_widget.h"
#include "shell/bar/widgets/session_widget_definition.h"
#include "shell/bar/widgets/settings_widget.h"
#include "shell/bar/widgets/settings_widget_definition.h"
#include "shell/bar/widgets/shelf_widget.h"
#include "shell/bar/widgets/dock_trash_widget.h"
#include "shell/bar/widgets/shelf_widget_definition.h"
#include "shell/bar/widgets/spacer_widget.h"
#include "shell/bar/widgets/show_desktop_widget_definition.h"
#include "shell/bar/widgets/spacer_widget_definition.h"
#include "shell/bar/widgets/taskbar_widget.h"
#include "shell/bar/widgets/taskbar_widget_definition.h"
#include "shell/bar/widgets/tray_widget.h"
#include "shell/bar/widgets/tray_widget_definition.h"
#include "shell/bar/widgets/volume_widget.h"
#include "shell/bar/widgets/volume_widget_definition.h"
#include "shell/bar/widgets/weather_widget.h"
#include "shell/bar/widgets/weather_widget_definition.h"
#include "shell/bar/widgets/workspaces_widget.h"
#include "shell/bar/widgets/workspaces_widget_definition.h"
#include "time/time_format.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"
#include "tokens/bar.h"
#include "tokens/island.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace {

  // Workspace dots (user, 2026-11-02): the current workspace is a 20 wide capsule.
  constexpr float kIslandDot = 7.0F;
  constexpr float kIslandDotActiveWidth = 20.0F;
  constexpr float kAppIslandMax = 200.0F;
  constexpr Logger kLog("shell");

  template <typename T, typename... Args> std::unique_ptr<Widget> createWidget(float contentScale, Args&&... args) {
    auto widget = std::make_unique<T>(std::forward<Args>(args)...);
    widget->setContentScale(contentScale);
    return widget;
  }

  // The dock's pill: icons of 22 in places of 32.
  constexpr float kDockIcon = 22.0F;
  constexpr std::int32_t kDockCell = 32;

  // The dock as set for one display, and where a change made in its pill is saved.
  struct DockHere {
    DockSettings config;
    std::string table; // the display's own table, if it has one
    bool pinnedHere = false;
    bool trashHere = false;

    [[nodiscard]] std::vector<std::string> path(const char* key, bool own) const {
      return own ? std::vector<std::string>{"dock", "monitor", table, key} : std::vector<std::string>{"dock", key};
    }
  };

  DockHere dockHere(const Config& config, const WaylandOutput* output) {
    const DockSettings& dock = dockSettings(config);
    DockHere here{.config = dock};
    if (output == nullptr) {
      return here;
    }
    here.config = dockForOutput(dock, *output, accessibilitySettings(config).uiScale);
    for (const auto& override : dock.monitorOverrides) {
      if (!override.tableName.empty() && outputMatchesSelector(override.match, *output)) {
        here.table = override.tableName;
        here.pinnedHere = override.pinned.has_value();
        here.trashHere = override.showTrash.has_value();
        break;
      }
    }
    return here;
  }

} // namespace

WidgetFactory::WidgetFactory(const BarServices& services)
    : m_platform(services.platform), m_configService(services.config), m_config(services.config.config()),
      m_notifications(services.notifications), m_tray(services.tray), m_audio(services.audio),
      m_easyEffects(services.easyEffects), m_upower(services.upower), m_sysmon(services.sysmon), m_games(services.games),
      m_powerProfiles(services.powerProfiles), m_network(services.network), m_modem(services.modem),
      m_mpris(services.mpris),
      m_audioSpectrum(services.audioSpectrum), m_httpClient(services.httpClient), m_weather(services.weather),
      m_calendar(services.calendar), m_liveActivities(services.liveActivities),
      m_nightLight(services.nightLight), m_bluetooth(services.bluetooth),
      m_link(services.link), m_brightness(services.brightness), m_lockKeys(services.lockKeys),
      m_clipboard(services.clipboard), m_fileWatcher(services.fileWatcher), m_screenshots(services.screenshots),
      m_renderContext(services.renderContext), m_scriptApi(services.scriptApi), m_bus(services.bus),
      m_appMenuRegistrar(services.appMenuRegistrar), m_shelf(services.shelf), m_trash(services.trash), m_left(services.left),
      m_eyeFeed(services.eyeFeed) {
  scripting::PluginRegistry::instance().ensureScanned();
}

WidgetFactory::~WidgetFactory() = default;

std::unique_ptr<Widget> WidgetFactory::create(
    const std::string& name, wl_output* output, float contentScale, const std::string& barPosition,
    const std::string& barName, float widgetSpacing, bool enableScroll
) const {
  // Resolve: if name matches a [widget.<name>] entry, use its type + settings.
  // Otherwise treat the name itself as the widget type with default settings.
  const WidgetConfig* wc = nullptr;
  std::string type = name;

  const std::string baseName = islandBaseWidgetName(name);
  auto it = m_config.features.get<BarWidgets>().byName.find(baseName);
  if (it != m_config.features.get<BarWidgets>().byName.end()) {
    wc = &it->second;
    if (baseName == name) {
      type = it->second.type;
    }
  }

  // Config path prefix used when a widget definition reports a bad setting value.
  const std::string settingContext = std::format("widget.{}", baseName);

  struct BuiltinWidgetContext {
    const std::string& name;
    const WidgetConfig* config;
    wl_output* output;
    float contentScale;
    const std::string& settingContext;
    const std::string& barPosition;
    const std::string& barName;
    float widgetSpacing;
    bool verticalBar;
  };

  // Narrower screens show the mark of safe mode without its words.
  static constexpr int kSafeModeWordsWidth = 1400;

  static constexpr auto liveServices = [](const WidgetFactory& f) {
    return LiveFaces::Services{
        .activities = f.m_liveActivities,
        .left = f.m_left,
        .mpris = f.m_mpris,
        .weather = f.m_weather,
        .calendar = f.m_calendar,
        .notifications = f.m_notifications,
        .clipboard = f.m_clipboard,
    };
  };
  static constexpr auto createLivePill = [](const WidgetFactory& f, const BuiltinWidgetContext& context, LivePillWidget::Side side) {
    const auto& definition = side == LivePillWidget::Side::Left ? liveLeftWidgetDefinition() : liveAheadWidgetDefinition();
    LivePillWidget::Options options = definition.resolve(context.config, context.settingContext);
    if (side == LivePillWidget::Side::Ahead) {
      // What the user left moved here from `live_left`: what was turned off there stays off.
      const auto& widgets = f.m_configService.config().features.get<BarWidgets>().byName;
      if (const auto left = widgets.find("live_left"); left != widgets.end()) {
        const auto keep = [&](const char* key, bool& on) {
          if (context.config == nullptr || context.config->findSetting(key) == nullptr) {
            on = on && left->second.getBool(key, true);
          }
        };
        keep("show_codes", options.codes);
        keep("show_downloads", options.downloads);
        keep("show_song", options.song);
        keep("show_files", options.files);
      }
    }
    return createWidget<LivePillWidget>(
        context.contentScale, side, liveServices(f), f.m_configService, context.output, std::move(options)
    );
  };
  static constexpr auto createLivePlaces = [](const WidgetFactory& f, const BuiltinWidgetContext& context, LivePlacesWidget::Look look) {
    const auto options = look == LivePlacesWidget::Look::Capsules
        ? liveCapsulesWidgetDefinition().resolve(context.config, context.settingContext)
        : LivePlacesWidget::Options{};
    return createWidget<LivePlacesWidget>(
        context.contentScale, look, liveServices(f), f.m_configService, context.output, options
    );
  };

  // A clock without its own format follows the Date & Time settings. One with its own format and
  // follow_time_format (the layout presets' clocks) keeps its layout but takes the 24-Hour Time switch.
  static constexpr auto clockOptions = [](const LocaleSettings& locale, const BuiltinWidgetContext& context) {
    auto options = clockWidgetDefinition().resolve(context.config, context.settingContext);
    if (options.format.empty()) {
      options.format = options.shows == ClockWidget::Shows::Date ? locale.dateFormat : locale.timeFormat;
    } else if (options.followTimeFormat) {
      const bool hour24 = formatIs24Hour(locale.timeFormat);
      options.format = formatWithHourCycle(std::move(options.format), hour24);
      if (!options.verticalFormat.empty()) {
        options.verticalFormat = formatWithHourCycle(std::move(options.verticalFormat), hour24);
      }
    }
    return options;
  };

  using BuiltinWidgetCreator =
      std::unique_ptr<Widget> (*)(const WidgetFactory& factory, const BuiltinWidgetContext& context);
  struct BuiltinWidget {
    std::string_view type;
    BuiltinWidgetCreator create;
  };

  static constexpr auto kBuiltinWidgets = std::to_array<BuiltinWidget>({
      {"active_window", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<ActiveWindowWidget>(
                context.contentScale, f.m_configService, f.m_platform,
                activeWindowWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"island_app", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = activeWindowWidgetDefinition().resolve(context.config, context.settingContext);
            options.iconSize = static_cast<int>(Tokens::componentBarIcon);
            options.minWidth = 0;
            // The app's island ends at 200: beside the longest one the live pill left of the clock still has its room.
            options.maxWidth = std::min(options.maxWidth, static_cast<int>(kAppIslandMax - 2.0F * Tokens::componentIslandEndInset));
            options.appName = true;
            options.morphs = true;
            options.iconGap = Tokens::componentIslandGap * context.contentScale;
            if (f.m_renderContext != nullptr) {
              return createWidget<WindowMenuWidget>(
                  context.contentScale, context.output, f.m_configService, f.m_platform, *f.m_renderContext,
                  context.barPosition, f.m_bus, f.m_appMenuRegistrar, options
              );
            }
            return createWidget<ActiveWindowWidget>(context.contentScale, f.m_configService, f.m_platform, options);
          }},
      // Desktop Layouts, macOS: the focused app's name, text only (board desktop-layouts.html section 7).
      {"app_name", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = activeWindowWidgetDefinition().resolve(context.config, context.settingContext);
            options.appName = true;
            options.displayMode = ActiveWindowDisplayMode::TextOnly;
            options.minWidth = 0;
            return createWidget<ActiveWindowWidget>(context.contentScale, f.m_configService, f.m_platform, options);
          }},
      // Desktop Layouts, macOS: bold app name + the compositor-owned Window menu (board desktop-menus.html A3).
      {"window_menu", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            if (f.m_renderContext == nullptr) {
              return std::unique_ptr<Widget>{};
            }
            return createWidget<WindowMenuWidget>(
                context.contentScale, context.output, f.m_configService, f.m_platform, *f.m_renderContext,
                context.barPosition, f.m_bus, f.m_appMenuRegistrar
            );
          }},
      {"dock_apps", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            const DockHere dock = dockHere(f.m_config, f.m_platform.findOutputByWl(context.output));
            TaskbarWidgetOptions options;
            options.showAllOutputs = !dock.config.activeMonitorOnly;
            options.showRunning = dock.config.showRunning;
            options.pinned = dock.config.pinned;
            options.pinnedOpacity = 1.0F;
            options.combineApps = TaskbarCombine::Always;
            options.iconScale = kDockIcon / Style::baseGlyphSize;
            options.cellSize = kDockCell;
            options.itemSpacing = 0;
            options.runningBar = true;
            options.windowPreviews = true;
            options.dock = true;
            options.dockMagnification = dock.config.magnification ? dock.config.magnificationScale : 1.0F;
            return createWidget<TaskbarWidget>(
                context.contentScale, f.m_platform, f.m_configService, context.output, std::move(options),
                TaskbarWidgetContext{
                    .barPosition = context.barPosition,
                    .barName = context.barName,
                    .widgetName = context.name,
                    .activities = f.m_liveActivities,
                    .pinnedPath = dock.path("pinned", dock.pinnedHere),
                    .notifications = f.m_notifications,
                }
            );
          }},
      {"dock_trash", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            if (f.m_trash == nullptr || f.m_renderContext == nullptr) {
              return std::unique_ptr<Widget>{};
            }
            const DockHere dock = dockHere(f.m_config, f.m_platform.findOutputByWl(context.output));
            return createWidget<DockTrashWidget>(
                context.contentScale, f.m_platform, f.m_configService, *f.m_renderContext, context.output, *f.m_trash,
                context.barPosition, dock.path("show_trash", dock.trashHere)
            );
          }},
      {"island_battery", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = batteryWidgetDefinition().resolve(
                context.config, context.settingContext,
                BatteryWidgetDefinitionContext{.batteryConfig = &batterySettings(f.m_config), .upower = f.m_upower}
            );
            // Concept C: the status island shows the battery as its percent only, without a symbol.
            options.displayMode = BatteryDisplayMode::None;
            options.labelContent = BatteryLabelContent::Percent;
            options.showLabel = true;
            return createWidget<BatteryWidget>(context.contentScale, f.m_upower, f.m_powerProfiles, options);
          }},
      {"island_bluetooth", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = bluetoothWidgetDefinition().resolve(context.config, context.settingContext);
            options.showLabel = false;
            return createWidget<BluetoothWidget>(context.contentScale, f.m_bluetooth, context.output, options);
          }},
      {"island_clock", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<ClockWidget>(
                context.contentScale, context.output, clockOptions(localeSettings(f.m_config), context)
            );
          }},
      {"island_network", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = networkWidgetDefinition().resolve(context.config, context.settingContext);
            options.showLabel = false;
            return createWidget<NetworkWidget>(
                context.contentScale, f.m_network, f.m_sysmon, f.m_modem, context.output, options
            );
          }},
      {"island_volume", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = volumeWidgetDefinition().resolve(context.config, context.settingContext);
            options.showLabel = false;
            return createWidget<VolumeWidget>(context.contentScale, f.m_audio, f.m_easyEffects, options);
          }},
      {"island_spacer", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<SpacerWidget>(
                context.contentScale, context.verticalBar,
                SpacerWidget::Options{.length = static_cast<int>(Tokens::componentIslandGroupGap)}
            );
          }},
      {"island_break", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<SpacerWidget>(
                context.contentScale, context.verticalBar, SpacerWidget::Options{.length = 0, .islandBreak = true}
            );
          }},
      {"clock_room", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<SpacerWidget>(
                context.contentScale, context.verticalBar, SpacerWidget::Options{.length = 0, .clockRoom = true}
            );
          }},
      {"island_divider", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<SpacerWidget>(
                context.contentScale, context.verticalBar,
                SpacerWidget::Options{
                    .length = 1, .line = true, .lead = std::max(0.0F, Tokens::componentIslandGroupGap - context.widgetSpacing)
                }
            );
          }},
      {"island_workspaces", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = workspacesWidgetDefinition().resolve(context.config, context.settingContext);
            options.islandDots = true;
            options.showLabels = false;
            options.pillScale = kIslandDot / Style::baseGlyphSize;
            options.inactivePillSize = 1.0F;
            options.activePillSize = kIslandDotActiveWidth / kIslandDot;
            options.focusedColor = colorSpecFromRole(ColorRole::Label1);
            options.occupiedColor = colorSpecFromRole(ColorRole::Label3);
            options.emptyColor = colorSpecFromRole(ColorRole::Label3);
            return createWidget<WorkspacesWidget>(
                context.contentScale, f.m_platform, f.m_configService, context.output, options
            );
          }},
      {"battery", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = batteryWidgetDefinition().resolve(
                context.config, context.settingContext,
                BatteryWidgetDefinitionContext{
                    .batteryConfig = &batterySettings(f.m_config),
                    .upower = f.m_upower,
                }
            );
            return createWidget<BatteryWidget>(context.contentScale, f.m_upower, f.m_powerProfiles, options);
          }},
      {"bluetooth", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<BluetoothWidget>(
                context.contentScale, f.m_bluetooth, context.output,
                bluetoothWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"brightness", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<BrightnessWidget>(
                context.contentScale, f.m_brightness, context.output,
                brightnessWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"clipboard", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            if (!clipboardSettings(f.m_config).enabled) {
              return std::unique_ptr<Widget>{};
            }
            return createWidget<ClipboardWidget>(
                context.contentScale, f.m_clipboard, f.m_liveActivities,
                clipboardWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"clock", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<ClockWidget>(
                context.contentScale, context.output, clockOptions(localeSettings(f.m_config), context)
            );
          }},
      {"control-center", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<ControlCenterWidget>(
                context.contentScale, context.output,
                controlCenterWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
#ifndef NDEBUG
      {"debug_indicator", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<DebugIndicatorWidget>(context.contentScale);
          }},
#endif
      {"keyboard_layout", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<KeyboardLayoutWidget>(
                context.contentScale, context.output, f.m_configService, f.m_platform, f.m_renderContext, f.m_tray,
                context.barPosition,
                keyboardLayoutWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"launcher", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto target = LauncherWidget::Target::Launcher;
            if (context.config != nullptr) {
              if (const auto actions = context.config->tables.find("actions"); actions != context.config->tables.end()) {
                const auto left = actions->second.find("left");
                if (left != actions->second.end() && left->second.starts_with("overview-")) {
                  target = LauncherWidget::Target::Overview;
                }
              }
            }
            return createWidget<LauncherWidget>(
                context.contentScale, f.m_platform, target,
                launcherWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"live_ahead", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createLivePill(f, context, LivePillWidget::Side::Ahead);
          }},
      {"live_capsules", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createLivePlaces(f, context, LivePlacesWidget::Look::Capsules);
          }},
      {"live_left", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createLivePill(f, context, LivePillWidget::Side::Left);
          }},
      {"live_places", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createLivePlaces(f, context, LivePlacesWidget::Look::Places);
          }},
      {"lock_keys", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            if (f.m_lockKeys == nullptr) {
              return std::unique_ptr<Widget>{};
            }
            return createWidget<LockKeysWidget>(
                context.contentScale, f.m_lockKeys,
                lockKeysWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"media", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<MediaWidget>(
                context.contentScale, f.m_mpris, f.m_httpClient, context.output,
                mediaWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"network", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<NetworkWidget>(
                context.contentScale, f.m_network, f.m_sysmon, f.m_modem, context.output,
                networkWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"nightlight", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<NightLightWidget>(context.contentScale, f.m_nightLight);
          }},
      {"notifications", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<NotificationWidget>(
                context.contentScale, f.m_notifications, context.output,
                notificationWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"phone", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<PhoneWidget>(context.contentScale, f.m_link);
          }},
      {"power_profile", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<PowerProfileWidget>(context.contentScale, f.m_powerProfiles);
          }},
      {"privacy", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<PrivacyWidget>(
                context.contentScale, f.m_audio, &f.m_configService,
                privacyWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"safe_mode", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            const auto& bars = ::bars(f.m_configService.config());
            const auto bar = std::ranges::find(bars, context.barName, &BarConfig::name);
            using Form = SafeModeWidget::Form;
            const WaylandOutput* output = f.m_platform.findOutputByWl(context.output);
            return createWidget<SafeModeWidget>(
                context.contentScale,
                bar == bars.end() || bar->islands                              ? Form::Pill
                    : static_cast<float>(bar->thickness) >= Tokens::sizeControlL ? Form::Place
                                                                                 : Form::Capsule,
                output != nullptr && output->logicalWidth > 0 && output->logicalWidth < kSafeModeWordsWidth
            );
          }},
      {"screenshot", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            if (f.m_screenshots == nullptr || f.m_renderContext == nullptr
                || !f.m_screenshots->available()) {
              return std::unique_ptr<Widget>{};
            }
            return createWidget<ScreenshotWidget>(
                context.contentScale, context.output, *f.m_screenshots, f.m_configService,
                f.m_platform, *f.m_renderContext, context.barPosition,
                screenshotWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"shelf", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            if (f.m_shelf == nullptr) {
              return std::unique_ptr<Widget>{};
            }
            return createWidget<ShelfWidget>(
                context.contentScale, f.m_shelf, shelfWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"session", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<SessionWidget>(
                context.contentScale, context.output,
                sessionWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"on_screen_keyboard", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            const auto state = [&config = f.m_config, &platform = f.m_platform] {
              return OnScreenKeyboardWidget::State{
                  .enabled = onScreenKeyboardSettings(config).enabled, .touchScreen = platform.hasTouchScreen()
              };
            };
            return createWidget<OnScreenKeyboardWidget>(
                context.contentScale, state,
                onScreenKeyboardWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"settings", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<SettingsWidget>(
                context.contentScale, context.output,
                settingsWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"show_desktop", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<ShowDesktopWidget>(
                context.contentScale, context.barPosition, f.m_eyeFeed,
                showDesktopWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"spacer", [](const WidgetFactory&, const BuiltinWidgetContext& context) {
            return createWidget<SpacerWidget>(
                context.contentScale, context.verticalBar,
                spacerWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"stats", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            if (f.m_sysmon == nullptr || context.verticalBar) {
              return std::unique_ptr<Widget>{};
            }
            const auto& bars = ::bars(f.m_configService.config());
            const auto bar = std::ranges::find(bars, context.barName, &BarConfig::name);
            const StatsWidget::Form form = bar == bars.end() || bar->islands ? StatsWidget::Form::Pill
                : static_cast<float>(bar->thickness) >= Tokens::sizeControlL ? StatsWidget::Form::Place
                                                                             : StatsWidget::Form::Capsule;
            return createWidget<StatsWidget>(
                context.contentScale, form,
                StatsWidget::Services{
                    .monitor = f.m_sysmon,
                    .upower = f.m_upower,
                    .config = f.m_configService,
                    .platform = f.m_platform,
                    .renderContext = f.m_renderContext,
                    .games = f.m_games,
                },
                context.output, context.barPosition,
                statsWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"taskbar", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<TaskbarWidget>(
                context.contentScale, f.m_platform, f.m_configService, context.output,
                taskbarWidgetDefinition().resolve(context.config, context.settingContext),
                TaskbarWidgetContext{
                    .barPosition = context.barPosition,
                    .barName = context.barName,
                    .widgetName = context.name,
                    .activities = f.m_liveActivities,
                }
            );
          }},
      {"tray", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<TrayWidget>(
                context.contentScale, f.m_configService, f.m_tray,
                trayWidgetDefinition().resolve(
                    context.config, context.settingContext,
                    TrayWidgetDefinitionContext{
                        .barPosition = context.barPosition,
                        .inlineEntryGap = context.widgetSpacing,
                    }
                )
            );
          }},
      {"volume", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<VolumeWidget>(
                context.contentScale, f.m_audio, f.m_easyEffects,
                volumeWidgetDefinition().resolve(context.config, context.settingContext)
            );
          }},
      {"weather", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            return createWidget<WeatherWidget>(
                context.contentScale, f.m_weather, context.output,
                weatherWidgetDefinition().resolve(context.config, context.settingContext),
                localeSettings(f.m_configService.config()).timeFormat
            );
          }},
      {"workspaces", [](const WidgetFactory& f, const BuiltinWidgetContext& context) {
            auto options = workspacesWidgetDefinition().resolve(context.config, context.settingContext);
            return createWidget<WorkspacesWidget>(
                context.contentScale, f.m_platform, f.m_configService, context.output, options
            );
          }},
  });

  const BuiltinWidgetContext context{
      .name = name,
      .config = wc,
      .output = output,
      .contentScale = contentScale,
      .settingContext = settingContext,
      .barPosition = barPosition,
      .barName = barName,
      .widgetSpacing = widgetSpacing,
      .verticalBar = barPosition == "left" || barPosition == "right",
  };
  if (const auto* builtin = std::ranges::find(kBuiltinWidgets, type, &BuiltinWidget::type);
      builtin != kBuiltinWidgets.end()) {
    return builtin->create(*this, context);
  }

  if (auto pluginEntry = scripting::PluginRegistry::instance().resolve(type);
      pluginEntry.has_value() && pluginEntry->entry->kind == scripting::PluginEntryKind::Widget) {
    if (m_scriptApi == nullptr) {
      return nullptr;
    }
    const auto* outputInfo = m_platform.findOutputByWl(output);
    const std::string outputName = outputInfo != nullptr ? outputInfo->connectorName : std::string{};
    std::unordered_map<std::string, WidgetSettingValue> overrides;
    if (wc != nullptr) {
      overrides = wc->settings;
      for (const auto& field : pluginEntry->entry->settings) {
        if (field.type != scripting::ManifestFieldType::StringMap) {
          continue;
        }
        if (const auto tableIt = wc->tables.find(field.key); tableIt != wc->tables.end()) {
          overrides.insert_or_assign(field.key, tableIt->second);
        }
      }
    }
    auto seeded = scripting::seedEntrySettings(*pluginEntry->entry, overrides);
    const auto& pluginSettings = m_config.features.get<settings::PluginSettings>().byPlugin;
    const auto psIt = pluginSettings.find(pluginEntry->manifest->id);
    static const std::unordered_map<std::string, WidgetSettingValue> kNoPluginOverrides;
    scripting::mergePluginSettings(
        *pluginEntry->manifest, psIt != pluginSettings.end() ? psIt->second : kNoPluginOverrides, seeded
    );
    auto widget = std::make_unique<PluginWidget>(
        scripting::PluginRuntimeContext{
            .entryId = pluginEntry->fullId(),
            .sourcePath = pluginEntry->sourcePath,
            .pluginDir = pluginEntry->pluginDir,
            .settings = std::move(seeded),
            .scriptApi = *m_scriptApi,
            .fileWatcher = m_fileWatcher,
            .httpClient = m_httpClient,
            .clipboard = m_clipboard,
            .platform = &m_platform,
            .audioSpectrum = m_audioSpectrum,
            .mpris = m_mpris,
        },
        barName, outputName, context.verticalBar, enableScroll
    );
    widget->setContentScale(contentScale);
    widget->setBarHoverTint(pluginEntry->entry->widgetHoverHighlight);
    return widget;
  }

  kLog.warn("widget factory: unknown widget \"{}\"", name);
  return nullptr;
}
