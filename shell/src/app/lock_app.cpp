#include "app/lock_app.h"
#include "scripting/plugins_config.h"
#include "widgets/placed_widgets.h"
#include "widgets/plugin_setting_specs.h"

#include "a11y/atspi_bridge.h"
#include "a11y/atspi_poll_source.h"
#include "app/application.h"
#include "app/application_internal.h"
#include "app/deferred_call_poll_source.h"
#include "dbus/reply_log.h"
#include "protocols/bus_names.h"
#include "protocols/crash_capture.h"
#include "protocols/heap.h"
#include "protocols/run_record.h"
#include "app/main_loop.h"
#include "app/session_lock.h"
#include "core/build_info.h"
#include "app/timer_poll_source.h"
#include "compositors/compositor_platform.h"
#include "compositors/event_stream_poll_source.h"
#include "compositors/keyboard_layout_poll_source.h"
#include "compositors/shell_wayland_connection.h"
#include "core/files/directory_watcher.h"
#include "core/files/file_watcher.h"
#include "alerts/battery_settings.h"
#include "capture/screenshot_settings.h"
#include "config/accessibility_settings.h"
#include "auth/sign_in_settings.h"
#include "config/config_service.h"
#include "config/graphics_settings.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "net/offline_settings.h"
#include "config/legacy_home_move.h"
#include "config/theme_settings.h"
#include "core/deferred_call.h"
#include "core/graphics_recovery.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/timer_manager.h"
#include "dbus/andromeda/lock_calendar_client.h"
#include "dbus/andromeda/lock_notice_client.h"
#include "dbus/andromeda/session_activity_watch.h"
#include "dbus/andromeda/lock_service.h"
#include "dbus/andromeda/people_service.h"
#include "dbus/link/link_lock_client.h"
#include "dbus/logind/logind_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/network/network_lock_client.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/session_bus.h"
#include "dbus/session_bus_poll_source.h"
#include "dbus/system_bus.h"
#include "dbus/system_bus_poll_source.h"
#include "dbus/upower/upower_service.h"
#include "render/animation/motion_service.h"
#include "i18n/i18n.h"
#include "i18n/i18n_service.h"
#include "idle/away_watch.h"
#include "ipc/pixel_stream_service.h"
#include "lockscreen/lockscreen_settings.h"
#include "net/http_client.h"
#include "notes/notes_service.h"
#include "notes/store.h"
#include "render/core/shared_texture_cache.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugin_registry.h"
#include "scripting/script_api_context.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/lockscreen/lock_surface.h"
#include "shell/lockscreen/lockscreen_widgets_controller.h"
#include "shell/lockscreen/lockscreen_widgets_host.h"
#include "session/session_action_runner.h"
#include "system/lock_keys_poll_source.h"
#include "system/lock_keys_service.h"
#include "system/system_font.h"
#include "system/system_monitor_service.h"
#include "system/weather_service.h"
#include "theme/desktop_theme.h"
#include "theme/live_appearance_sync.h"
#include "theme/theme_service.h"
#include "shell/auth/auth_status_source.h"
#include "shell/lockscreen/lock_recovery.h"
#include "shell/auth/auth_column.h"
#include "ui/controls/input.h"
#include "ui/style.h"
#include "platform/key_repeat_poll_source.h"

#include <cmath>
#include <csignal>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

  constexpr Logger kLog("lock-mode");

  void onSignal(int signum) {
    if (signum == SIGTERM || signum == SIGINT) {
      Application::s_shutdownRequested = true;
    }
  }

  class LockApp {
  public:
    explicit LockApp(lock_recovery::Look look) : m_look(look) {}
    // The bridge holds a proxy on the session bus and reads the lock surfaces.
    ~LockApp() { AtspiBridge::instance().stop(); }

    [[nodiscard]] bool displayGone() const noexcept { return m_wayland.displayGone(); }

    int run() {
      std::signal(SIGTERM, onSignal);
      std::signal(SIGINT, onSignal);
      initLogLevelFromEnvironment();
      if (plain()) {
        kLog.warn(
            "lock process starting plain{}: it crashed {} times or more in the last minutes",
            m_look == lock_recovery::Look::Bare ? ", without the graphics driver" : "",
            m_look == lock_recovery::Look::Bare ? lock_recovery::kCrashesToBare : lock_recovery::kCrashesToPlain
        );
      } else {
        kLog.info("lock process starting");
      }
      m_lock.setPlain(plain());

      m_config.setTokenSource([this](const Config& config, const std::optional<std::string>& overridesText) {
        const ThemeConfig& theme = themeSettings(config);
        return m_desktopTheme.sync(theme.desktopTheme, theme.accentSource == AccentSource::Custom, overridesText);
      });
      m_desktopTheme.setChangeCallback([this] { m_config.reloadAllSections(); });
      applyStyle();
      i18n::Service::instance().init(localeSettings(m_config.config()).lang);
      m_theme.apply();
      // The lock screen and its widgets read settings from every section, and the system font no setting holds.
      m_config.addReloadCallback(kEverySetting, [this] {
        applyStyle();
        i18n::Service::instance().setLanguage(localeSettings(m_config.config()).lang);
        m_theme.onConfigReload();
        m_renderContext.setTextFontFamily(
            system_font::resolveFamily(system_font::themeFamily(), system_font::readFamily())
        );
        m_renderContext.setTextScale(accessibilitySettings(m_config.config()).textScale);
        if (m_logind != nullptr) {
          m_logind->setSessionLockIntegrationEnabled(isLockScreenEnabled(m_config.config()));
        }
        m_lock.onConfigChanged();
        if ((m_config.lastChange().features.changed<PluginsConfig>()
             || m_config.lastChange().features.changed<settings::PluginSettings>())
            && m_widgetsShown) {
          loadPlugins();
          m_widgetsHost.reloadPluginWidgets(m_lock);
        }
        syncWidgets();
      }, "lock");

      if (!m_wayland.connect()) {
        // The compositor is away, not a crash of the lock screen: the unit starts it again.
        kLog.error("cannot connect to the Wayland display");
        return Application::kDisplayLostExitCode;
      }
      m_platform.initialize();
      const bool sharedGl = graphicsSettings(m_config.config()).sharedGlContext;
      m_textures.initialize(sharedGl ? &m_glShared : nullptr);
      m_renderContext.initializeText();
      // EGL and Mesa load on the first GL use (a lock or a desktop capture), not at login.
      m_renderContext.attachGlLater([this, sharedGl] {
        m_glShared.initialize(reinterpret_cast<EGLNativeDisplayType>(m_wayland.display()), sharedGl);
        m_glShared.setGraphicsResetCallback([this](RenderGraphicsResetStatus /*status*/) {
          m_graphicsRecovery.onReset();
        });
        m_renderContext.attachGl(m_glShared);
      });
      m_renderContext.setTextFontFamily(
          system_font::resolveFamily(system_font::themeFamily(), system_font::readFamily())
      );
      m_renderContext.setTextScale(accessibilitySettings(m_config.config()).textScale);
      Style::setRtl(i18n::Service::instance().rtl());
      m_renderContext.setTextBaseDirection(i18n::Service::instance().rtl());
      bindKeybinds();

      initBuses();
      m_lock.initialize(m_wayland, &m_renderContext, &m_config, &m_textures, m_systemBus.get(), &m_platform);
      if (plain()) {
        m_lock.setLoginBoxServices(&m_sessionActions, nullptr, nullptr, nullptr);
      } else {
        m_lock.setLoginBoxServices(&m_sessionActions, m_mpris.get(), &m_weather, &m_http);
      }
      m_lock.setPhoneServices(m_link.get());
      m_lock.setPeople(m_people.get());
      // Nothing tells this process that a depth mask was made.
      m_lock.setFileWatcher(&m_files);
      m_lock.setNoSurfaceCallback([this] {
        kLog.error("no lock surface can be made; the lock process starts again");
        m_failed = true;
        Application::s_shutdownRequested = true;
      });
      if (m_notices != nullptr) {
        m_lock.setNoticeProvider([this] { return m_notices->groups(); });
        m_lock.setTimers(m_notices->timers());
      }
      initWidgets();
      initHooks();
      initInput();
      initLiveAppearance();
      refreshStatus();
      initControl();

      MainLoop loop(m_wayland, [this] { return pollSources(); });
      loop.run();
      kLog.info("lock process stopping");
      return Application::s_displayLost ? 75 : m_failed ? 1 : 0;
    }

  private:
    // After crashes: the password alone, without what comes from the user's files or from other programs.
    [[nodiscard]] bool plain() const noexcept { return m_look != lock_recovery::Look::Full; }

    void applyStyle() {
      const Config& config = m_config.config();
      const LookSettings& look = lookSettings(config);
      Style::setCornerRadiusScale(look.cornerRadiusScale);
      Style::setInputBordersEnabled(look.borders);
      Style::setButtonBordersEnabled(look.borders);
      Input::setPasswordMaskStyle(
          signInSettings(config).passwordMaskStyle == PasswordMaskStyle::RandomIcons
              ? Input::PasswordMaskStyle::RandomIcons
              : Input::PasswordMaskStyle::CircleFilled
      );
      m_http.setOfflineMode(offlineMode(config));
    }

    void bindKeybinds() {
      for (const KeybindAction action :
           {KeybindAction::Validate, KeybindAction::Cancel, KeybindAction::Left, KeybindAction::Right}) {
        KeybindMatcher::setMatcher(action, [this, action](std::uint32_t sym, std::uint32_t modifiers) {
          return m_config.matchesKeybind(action, sym, modifiers);
        });
      }
    }

    void initBuses() {
      try {
        m_systemBus = std::make_unique<SystemBus>();
        m_systemBusPoll = std::make_unique<SystemBusPollSource>(*m_systemBus);
        if (m_systemBus->nameHasOwner(LogindService::kBusName)) {
          m_logind = std::make_unique<LogindService>(*m_systemBus);
        }
        // pam_faillock in this process counts failures only in a tally file root made for the user; a session that
        // started without a password (autologin) has none.
        m_system1Login = sdbus::createProxy(
            m_systemBus->connection(), sdbus::ServiceName{busname::kSystem1},
            sdbus::ObjectPath{"/org/andromeda/System1/Login"}
        );
        m_system1Login->callMethodAsync("CreateFaillockTally")
            .onInterface("org.andromeda.System1.Login")
            .uponReplyInvoke(logReply(kLog, "CreateFaillockTally"));
        // Switch user: somebody else comes to the screen (system/crates/andromeda-system/src/people.rs).
        m_system1People = sdbus::createProxy(
            m_systemBus->connection(), sdbus::ServiceName{busname::kSystem1},
            sdbus::ObjectPath{"/org/andromeda/System1/People"}
        );
        m_system1People->uponSignal("Leaving")
            .onInterface("org.andromeda.System1.People")
            .call([this](std::uint32_t uid) {
              if (uid == ::getuid()) {
                (void)lock("switch");
              }
            });
        m_people = std::make_unique<PeopleService>(*m_systemBus);
        m_people->setChangeCallback([this] { m_lock.setPeople(m_people.get()); });
        // At once: before a login has come to the screen nothing is locked here.
        m_awayWatch = std::make_unique<AwayWatch>(
            *m_systemBus, [this](bool away) { m_lock.setAway(away); }, std::chrono::milliseconds::zero()
        );
        if (!plain()) {
          m_upower = std::make_unique<UPowerService>(*m_systemBus);
          m_upower->setChangeCallback([this](const auto& /*change*/) {
            refreshStatus();
            syncStreamPause();
          });
        }
      } catch (const std::exception& e) {
        kLog.warn("system bus: {}", e.what());
      }
      if (m_systemBus != nullptr && !plain()) {
        try {
          m_powerProfiles = std::make_unique<PowerProfilesService>(*m_systemBus);
          m_powerProfiles->setChangeCallback([this](const auto& /*state*/, auto /*origin*/) { syncStreamPause(); });
        } catch (const std::exception& e) {
          kLog.warn("power profiles: {}", e.what());
        }
        try {
          m_network = std::make_unique<NetworkLockClient>(*m_systemBus);
          m_network->setChangeCallback([this] { refreshStatus(); });
          m_network->setSignalGate([this] { return m_lock.isActive(); });
        } catch (const std::exception& e) {
          kLog.warn("network: {}", e.what());
        }
      }
      try {
        m_sessionBus = std::make_unique<SessionBus>();
        m_sessionBusPoll = std::make_unique<SessionBusPollSource>(*m_sessionBus);
        // Costs nothing until a screen reader runs; then it reads the lock screen as it reads the desktop.
        AtspiBridge::instance().start(m_sessionBus->connection(), "andromeda-lock");
        if (!plain()) {
          m_mpris = std::make_unique<MprisService>(*m_sessionBus, false);
        }
      } catch (const std::exception& e) {
        kLog.warn("session bus: {}", e.what());
      }
      if (m_sessionBus != nullptr && !plain()) {
        try {
          m_link = std::make_unique<LinkLockClient>(*m_sessionBus);
          m_link->setChangeCallback([this] {
            if (m_lock.isActive()) {
              m_lock.requestUpdate();
            }
          });
        } catch (const std::exception& e) {
          kLog.warn("link client: {}", e.what());
        }
        try {
          m_notices = std::make_unique<LockNoticeClient>(*m_sessionBus);
          m_notices->setChangeCallback([this] {
            if (m_lock.isActive()) {
              m_lock.requestUpdate();
            }
          });
        } catch (const std::exception& e) {
          kLog.warn("lock notices: {}", e.what());
        }
        try {
          m_calendar = std::make_unique<LockCalendarClient>(*m_sessionBus);
        } catch (const std::exception& e) {
          kLog.warn("lock calendar: {}", e.what());
        }
      }
      if (m_sessionBus != nullptr) {
        try {
          m_sessionActivity = std::make_unique<SessionActivityWatch>(*m_sessionBus);
          m_sessionActivity->addSleepListener([this](bool sleeping) { onSessionSleep(sleeping); });
        } catch (const std::exception& e) {
          kLog.warn("session activity: {}", e.what());
        }
      }
    }

    void initWidgets() {
      if (!plain()) {
        // It samples only while a widget on a lit screen shows it.
        m_sysmon = std::make_unique<SystemMonitorService>();
      }
      m_widgetsHost.initialize(DesktopWidgetServices{
          .wayland = m_wayland,
          .config = &m_config,
          .renderContext = &m_renderContext,
          .runtime =
              {
                  .lock = true,
                  .lockCalendar = m_calendar.get(),
                  .weather = &m_weather,
                  .mpris = m_mpris.get(),
                  .httpClient = &m_http,
                  .sysmon = m_sysmon.get(),
                  .upower = m_upower.get(),
                  .link = m_link.get(),
                  .dirWatcher = &m_dirWatcher,
                  .notes = &m_notes,
                  .screenshotFolder = [this] { return screenshotSettings(m_config.config()).directory; },
                  .scriptDeps = {.scriptApi = &m_scriptApi, .configService = &m_config},
              },
          .textureCache = &m_textures,
      });
      syncStreamPause();
    }

    void loadPlugins() {
      scripting::applyPluginSourcesToRegistry(
          scripting::PluginRegistry::instance(), m_config.config().features.get<PluginsConfig>()
      );
    }

    // As LockscreenWidgetsController::applyVisibility: the host and its lock helper run only while the session is
    // locked (never on the surfaces of a pending lock), and with widgets off the host still plays a video or shader
    // wallpaper. Only show() resets the helper restart cap, so a visible host is rebuilt, never shown again.
    void syncWidgets() {
      if (plain()) {
        return;
      }
      if (!m_sessionLocked) {
        m_widgetsTick.stop();
        m_widgetsHost.hide();
        m_widgetsShown = false;
        return;
      }
      m_scriptApi.setDarkMode(!m_theme.isLightMode());
      m_scriptApi.setTimeFormat(localeSettings(m_config.config()).timeFormat);
      m_scriptApi.setDateFormat(localeSettings(m_config.config()).dateFormat);
      auto snapshot = LockscreenWidgetsController::lockSnapshot(
          m_config.config().features.get<LockscreenWidgetsConfig>(), m_wayland
      );
      if (m_widgetsShown) {
        m_widgetsHost.rebuild(snapshot, m_lock);
      } else {
        loadPlugins();
        m_widgetsHost.show(snapshot, m_lock);
        m_widgetsShown = true;
      }
      scheduleWidgetsTick();
    }

    // The shell's TimeService tick: every second while a widget shows seconds, else on the minute.
    void scheduleWidgetsTick() {
      using namespace std::chrono;
      const milliseconds period = m_widgetsHost.wantsSecondTicks() ? milliseconds(seconds(1)) : minutes(1);
      const auto now = duration_cast<milliseconds>(system_clock::now().time_since_epoch());
      m_widgetsTick.start(period - now % period + milliseconds(5), [this] {
        m_widgetsHost.onSecondTick();
        scheduleWidgetsTick();
      });
    }

    void syncStreamPause() {
      const bool powerSaver = m_powerProfiles != nullptr && m_powerProfiles->powerSaverActive();
      setLockClockPowerSaver(powerSaver);
      if (m_sysmon != nullptr) {
        m_sysmon->setOnBattery(m_upower != nullptr && m_upower->state().onBattery);
      }
      m_widgetsHost.setStreamsPaused(powerSaver, m_platform.outputPowerStates());
      m_lock.setLiveConditions({
          .powerSaver = powerSaver,
          .onBattery = m_upower != nullptr && m_upower->state().onBattery,
          .reduceMotion = MotionService::instance().reduced(),
      });
    }

    void initHooks() {
      m_lock.setSessionHooks(
          [this] {
            if (m_logind != nullptr) {
              m_logind->setSessionLockedHint(true);
            }
            m_sessionLocked = true;
            if (m_people != nullptr) {
              m_people->refresh();
            }
            syncWidgets();
            emitState("locked");
          },
          [this] {
            m_sessionLocked = false;
            // The lock screen worked up to the unlock. A plain one keeps its count: the next start would crash again.
            if (!plain()) {
              lock_recovery::forgetCrashes();
            }
            syncWidgets();
            m_lockBeforeSleep.onLockEnded();
            if (m_logind != nullptr) {
              m_logind->setSessionLockedHint(false);
            }
            if (m_control != nullptr) {
              if (const auto rejected = m_lock.takeRejectedWhileLocked(); !rejected.empty()) {
                m_control->failedAttempts(rejected);
              }
            }
            emitState("unlocked");
            releaseWhenIdle();
          },
          [this] {
            m_sessionLocked = false;
            syncWidgets();
            m_lockBeforeSleep.onLockEnded();
            emitState("aborted");
            releaseWhenIdle();
          },
          [this] { m_lockBeforeSleep.onLockSettled(); }
      );
      m_platform.setOutputPowerChangeCallback([this] {
        m_lock.onOutputPowerChanged();
        syncStreamPause();
      });

      if (m_logind == nullptr) {
        return;
      }
      m_logind->setSessionLockIntegrationEnabled(isLockScreenEnabled(m_config.config()));
      m_logind->setLockCallback([this] { (void)lock("logind"); });
      m_logind->setUnlockCallback([this] {
        if (m_lock.isActive()) {
          m_lock.unlock();
        }
      });
    }

    void onSessionSleep(bool sleeping) {
      if (!sleeping) {
        m_lockBeforeSleep.onPrepareForSleep(false);
        m_lock.onSessionSleep(false);
        m_renderContext.invalidateGlyphTexturesNextFrame();
        if (m_lock.isActive()) {
          m_lock.forceRepaintAfterResume();
          m_lock.onSystemResumed();
        }
        m_weather.requestRefresh();
        return;
      }
      // A sleep-bound lock never offers the passwordless grace.
      m_lock.resetGracePeriod();
      m_lockBeforeSleep.onPrepareForSleep(true);
      m_lock.onSessionSleep(true);
    }

    // As the shell's own: a reset, or a sleep that cleared the video memory, ends the whole share group.
    void recoverGraphicsAfterReset() {
      try {
        m_lock.prepareForGraphicsReset();
        m_textures.abandonGpuResources();
        m_renderContext.prepareForGraphicsReset();
        m_glShared.recreateRootContext();
        m_renderContext.restoreAfterGraphicsReset(m_glShared);
        m_textures.reloadResidentTextures();
        m_renderContext.finishGraphicsResetRecovery();
        m_lock.onGpuResourcesInvalidated();
        m_graphicsRecovery.succeeded();
        kLog.info("graphics context recovery completed");
      } catch (const std::exception& e) {
        const auto delay = m_graphicsRecovery.failed();
        if (!delay) {
          // The compositor keeps the session locked and starts a new lock process.
          kLog.error("graphics context recovery failed; the lock process starts again: {}", e.what());
          m_failed = true;
          Application::s_shutdownRequested = true;
          return;
        }
        kLog.warn(
            "graphics context recovery failed (attempt {}); retrying in {}ms: {}", m_graphicsRecovery.failedAttempts(),
            delay->count(), e.what()
        );
      }
    }

    // The session hooks run before LockScreen destroys its surfaces, so the release waits for the next loop turn.
    void releaseWhenIdle() {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (m_lock.isActive()) {
          return;
        }
        m_renderContext.releaseUnusedCaches();
        m_renderContext.renewContext();
        trimAllocator();
      });
    }

    void initInput() {
      m_wayland.setPointerEventCallback([this](const PointerEvent& event) {
        if (m_lock.isActive()) {
          m_lock.onPointerEvent(event);
        }
      });
      m_wayland.setTouchEventCallback([this](const TouchEvent& event) {
        return m_lock.isActive() && m_lock.onTouchEvent(event);
      });
      m_wayland.setKeyboardEventCallback([this](const KeyboardEvent& event) {
        if (m_lock.isActive()) {
          m_lock.onKeyboardEvent(event);
        }
      });
      m_wayland.setLockKeysChangeCallback([this] {
        if (m_lock.isActive()) {
          m_lock.onLockKeysChanged();
        }
      });
      m_platform.setKeyboardLayoutChangeCallback([this] {
        if (m_lock.isActive()) {
          m_lock.onKeyboardLayoutChanged();
        }
      });
      m_wayland.setAccessibilityToggledCallback([this](std::uint32_t feature, bool enabled) {
        m_lock.onAccessibilityToggled(feature, enabled);
      });
      m_wayland.setOutputChangeCallback([this] {
        m_lock.onOutputChange();
        syncWidgets();
      });
      // The previous lock process died while locked, or the compositor restarted into the lock: lock at once.
      m_wayland.setRelockCallback([this] { (void)lock("relock"); });
    }

    void initLiveAppearance() {
      m_liveAppearance.initialize(m_wayland, [this](const LiveAppearance& appearance) {
        Style::setGlass(appearance.glass, appearance.blurEnabled);
        applyLiveMotion(appearance);
        syncStreamPause();
        m_theme.setLiveAppearance(appearance.accent, appearance.increaseContrast);
        m_lock.onThemeChanged();
      });
    }

    void refreshStatus() {
      AuthColumn::Status status = authStatusFrom(
          m_upower.get(), m_network.get(), batterySettings(m_config.config()).warningThreshold
      );
      if (m_upower != nullptr && m_upower->state().isPresent) {
        const auto& battery = m_upower->state();
        if (battery.state == BatteryState::Charging) {
          const std::int64_t minutes = battery.timeToFull / 60;
          status.chargingText = minutes <= 0
              ? i18n::tr("lockscreen.cards.charging", "percent", std::lround(battery.percentage))
              : minutes < 60
              ? i18n::tr("lockscreen.cards.charging-full-in", "time", std::format("{} min", minutes))
              : i18n::tr(
                    "lockscreen.cards.charging-full-in", "time", std::format("{} h {} min", minutes / 60, minutes % 60)
                );
        }
      }
      kLog.debug("network glyph {}", status.networkGlyph);
      m_lock.setStatus(std::move(status));
    }

    bool lock(const std::string& reason) {
      const bool relock = reason == "relock";
      // Somebody else gets the screen: locked even with the lock screen off in the config.
      const bool leaving = reason == "switch";
      if (!relock && !leaving && !isLockScreenEnabled(m_config.config()) && !m_lock.isLockHeldOrQueued()) {
        kLog.info("lock ({}) refused: the lock screen is off", reason);
        return false;
      }
      // These also reach a held or queued lock: they revoke grace (phone and lockdown: also face and fingerprint).
      const bool upgrade = reason == "phone" || reason == "lockdown" || reason == "sleep" || leaving;
      // A relock marks a held lock: the compositor had locked already, so nothing that fails here may open the session.
      if (!upgrade && !relock && m_lock.isLockHeldOrQueued()) {
        return true;
      }
      kLog.info("lock requested ({})", reason);
      if (m_network != nullptr) {
        m_network->refreshSignal();
      }
      if (reason == "phone") {
        return m_lock.lockFromPhone();
      }
      if (reason == "lockdown") {
        return m_lock.lockDown();
      }
      if (leaving) {
        return m_lock.lockForSwitch();
      }
      if (reason == "sleep") {
        return m_lock.lockForSleep();
      }
      return m_lock.lock(relock);
    }

    void initControl() {
      if (m_sessionBus == nullptr) {
        kLog.warn("no session bus: org.andromeda.Lock1 is not served");
        return;
      }
      try {
        m_control = std::make_unique<LockDBusService>(
            *m_sessionBus,
            LockDBusService::Handlers{
                .lock = [this](const std::string& reason) { return lock(reason); },
                .primeCapture = [this] { m_lock.primeDesktopCaptures(); },
                .clearCapture = [this] { m_lock.clearPrimedDesktopCaptures(); },
                .prepareOutputPowerOff =
                    [this](std::function<void(bool)> done) { m_lock.prepareForOutputPowerOff(std::move(done)); },
                .cancelOutputPowerOff = [this] { m_lock.cancelOutputPowerOff(); },
                .outputsWoke = [this] { m_lock.markOutputsWoke(); },
                .skipLockOnNextSleep = [this](bool skip) { m_lockBeforeSleep.setSkipNextLock(skip); },
                .plain = [this] { return plain(); },
                .leavePlain = [this] { return leavePlain(); },
                .active = [this] { return m_lock.isActive(); },
                .locked = [this] { return m_lock.isSessionLocked(); },
            }
        );
      } catch (const std::exception& e) {
        kLog.error("cannot serve org.andromeda.Lock1: {}", e.what());
      }
    }

    // The unit starts the process again after this clean end, and forgets the crashes (session/andromeda-lock.service).
    bool leavePlain() {
      if (!plain() || m_lock.isLockHeldOrQueued() || m_lock.isTearingDown()) {
        return false;
      }
      kLog.info("leaving the plain lock screen");
      lock_recovery::forgetCrashes();
      Application::s_shutdownRequested = true;
      return true;
    }

    void emitState(const std::string& state) {
      if (m_control != nullptr) {
        m_control->stateChanged(state);
      }
    }

    std::vector<PollSource*> pollSources() {
      std::vector<PollSource*> sources;
      if (m_sessionBusPoll != nullptr) {
        sources.push_back(m_sessionBusPoll.get());
      }
      if (m_systemBusPoll != nullptr) {
        sources.push_back(m_systemBusPoll.get());
      }
      sources.push_back(&m_deferredPoll);
      sources.push_back(&m_dirWatcher);
      sources.push_back(&m_timerPoll);
      sources.push_back(&m_keyRepeatPoll);
      sources.push_back(&m_eventStreamPoll);
      sources.push_back(&m_keyboardLayoutPoll);
      sources.push_back(&m_lockKeysPoll);
      sources.push_back(&m_pixelStreams);
      sources.push_back(&m_textures);
      sources.push_back(&m_atspiPoll);
      return sources;
    }

    lock_recovery::Look m_look;
    ShellWaylandConnection m_wayland;
    CompositorPlatform m_platform{m_wayland, CompositorPlatform::Role::Lock};
    DirectoryWatcher m_dirWatcher;
    FileWatcher m_files{m_dirWatcher};
    noctalia::theme::DesktopTheme m_desktopTheme{m_files};
    ConfigService m_config{&m_dirWatcher};
    HttpClient m_http;
    noctalia::theme::ThemeService m_theme{m_config, m_http, m_desktopTheme};
    LiveAppearanceSync m_liveAppearance;
    WeatherService m_weather{m_config, m_http};
    LockKeysService m_lockKeys{m_wayland};
    GlSharedContext m_glShared;
    SharedTextureCache m_textures;
    RenderContext m_renderContext;
    GraphicsRecovery m_graphicsRecovery{[this] { recoverGraphicsAfterReset(); }};
    // Polls the lock helper's frame sockets; its clients live in the lock surfaces, so it outlives m_lock.
    PixelStreamService m_pixelStreams;

    // The lock's authenticators and players hold proxies on these buses, so the buses outlive m_lock.
    std::unique_ptr<SystemBus> m_systemBus;
    std::unique_ptr<SystemBusPollSource> m_systemBusPoll;
    std::unique_ptr<LogindService> m_logind;
    std::unique_ptr<sdbus::IProxy> m_system1Login;
    std::unique_ptr<sdbus::IProxy> m_system1People;
    std::unique_ptr<PeopleService> m_people;
    std::unique_ptr<AwayWatch> m_awayWatch;
    std::unique_ptr<UPowerService> m_upower;
    std::unique_ptr<PowerProfilesService> m_powerProfiles;
    std::unique_ptr<SessionBus> m_sessionBus;
    std::unique_ptr<SessionBusPollSource> m_sessionBusPoll;
    std::unique_ptr<SessionActivityWatch> m_sessionActivity;
    std::unique_ptr<MprisService> m_mpris;
    std::unique_ptr<LinkLockClient> m_link;
    std::unique_ptr<LockNoticeClient> m_notices;
    std::unique_ptr<NetworkLockClient> m_network;
    // The widgets hold these three, so they outlive their host. Events and notes are read only while a widget may show them.
    std::unique_ptr<LockCalendarClient> m_calendar;
    std::unique_ptr<SystemMonitorService> m_sysmon;
    NotesService m_notes{desk::notes::defaultNotesFolder()};

    LockScreen m_lock;
    SessionActionRunner m_sessionActions{m_platform, sessionLockOf(m_lock)};
    scripting::ScriptApiContext m_scriptApi;
    // Declared after m_lock: hide() on destruction detaches its nodes from the live lock surfaces.
    LockscreenWidgetsHost m_widgetsHost;
    Timer m_widgetsTick;
    std::unique_ptr<LockDBusService> m_control;

    DeferredCallPollSource m_deferredPoll;
    TimerPollSource m_timerPoll;
    KeyRepeatPollSource m_keyRepeatPoll{m_wayland};
    EventStreamPollSource m_eventStreamPoll{m_platform};
    KeyboardLayoutPollSource m_keyboardLayoutPoll{m_platform};
    LockKeysPollSource m_lockKeysPoll{m_lockKeys};
    AtspiPollSource m_atspiPoll;

    bool m_failed = false;
    bool m_sessionLocked = false;
    bool m_widgetsShown = false;
    LockBeforeSleep m_lockBeforeSleep{{
        .enabled = [this] { return shouldLockBeforeSuspend(m_config.config()); },
        .lockReadyForSleep = [this] { return m_lock.isReadyForSleep(); },
        .lockHeldOrQueued = [this] { return m_lock.isLockHeldOrQueued(); },
        .lockTearingDown = [this] { return m_lock.isTearingDown(); },
        .lock = [this] { return m_lock.lockForSleep(); },
        .prepareLockForSleep = [this] { m_lock.prepareForSleep(); },
        .sleepReady = [this] { m_wayland.sendSleepReady(); },
    }};
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace

int runLockMode(int /*argc*/, char* /*argv*/[]) {
  heap::unmapLargeBlocks();
  const lock_recovery::Look look = lock_recovery::currentLook();
  // Its own file beside the shell's: with only the journal, a journal that rotated early (incident 2026-12-17) lost
  // every line of the process that held the lock.
  const andromeda::run_record::LogEnd lastLog = andromeda::run_record::logEnd("shell/lock.log");
  initLogFile("shell/lock.log");
  andromeda::crash::install("andromeda-shell-lock", noctalia::build_info::displayVersion());
  // Before the first thread. The log and the crash reports stay in the user's directories.
  if (look == lock_recovery::Look::Full) {
    andromeda::config::moveLegacyHomes();
  } else {
    lock_recovery::enterOwnSettings(look);
  }
  andromeda::run_record::RunRecord runRecord("andromeda-shell-lock", noctalia::build_info::displayVersion(), lastLog);
  MainLoop::watchStart();
  try {
    int code = 1;
    {
      LockApp app(look);
      try {
        code = app.run();
      } catch (const std::exception& e) {
        if (!app.displayGone()) {
          throw;
        }
        // The compositor ended or restarts: no crash of the lock screen.
        kLog.warn("the display went away while the lock process started: {}", e.what());
        code = Application::kDisplayLostExitCode;
      }
    }
    if (code == 0 || code == Application::kDisplayLostExitCode) {
      runRecord.endedCleanly();
    }
    return code;
  } catch (const std::exception& e) {
    kLog.error("lock process failed: {}", e.what());
    return 1;
  }
}
