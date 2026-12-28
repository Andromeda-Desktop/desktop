#include "app/modules/calendar_module.h"
#include "app/modules/clipboard_module.h"
#include "app/modules/hooks_module.h"
#include "app/modules/idle_module.h"
#include "app/modules/location_module.h"
#include "app/modules/screen_time_module.h"
#include "app/picture_text_features.h"
#include "app/speech_features.h"
#include "application.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/link/link_service.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"
#include "i18n/i18n.h"
#include "lockscreen/lockscreen_settings.h"
#include "notification/notifications.h"
#include "pipewire/sound_player.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/greeter/greeter_sync_settings.h"
#include "shell/launcher/launcher.h"
#include "system/easyeffects_service.h"
#include "ui/palette.h"
#include "util/string_utils.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

void Application::initSettingsWindow() {
  m_settingsWindow.initialize(
      m_wayland, &m_configService, &m_renderContext, &m_dependencyService, upower(), &m_compositorPlatform,
      m_accountsService.get()
  );
  giveSettingsWindowServices();
  giveSettingsWindowLooks();
  giveSettingsWindowActions();
  giveSettingsWindowResets();
}

void Application::giveSettingsWindowServices() {
  m_settingsWindow.setWallpaperSources(&m_thumbnailService, &m_themeService);
  m_settingsWindow.setSystemBus(m_systemBus.get());
  m_settingsWindow.setSessionBus(m_bus.get());
  m_settingsWindow.setConnectivityProviders([this] { return network(); }, [this] { return bluetooth(); });
  m_settingsWindow.setHotspotProvider([this] { return m_hotspot.get(); });
  m_settingsWindow.setBluetoothAgentProvider([this] { return bluetoothAgent(); });
  m_settingsWindow.setSoundExtras(
      [this] { return m_easyEffectsService.get(); },
      [this] {
        if (m_soundPlayer != nullptr) {
          (void)m_soundPlayer->playAlert(std::string(SoundPlayer::kEventNotification));
        }
      }
  );
  m_settingsWindow.setAudioProvider([this] { return pipewire(); });
  m_settingsWindow.setSpeakerTuning(&m_speakerTuning);
  m_settingsWindow.setBrightnessProvider([this] { return brightness(); });
  m_settingsWindow.setSpeechModels([this] {
    auto* speech = m_shellServices.find<SpeechFeatures>();
    return speech != nullptr ? &speech->models() : nullptr;
  });
  m_settingsWindow.setPictureTextModels([this] {
    auto* pictureText = m_shellServices.find<PictureTextFeatures>();
    return pictureText != nullptr ? &pictureText->models() : nullptr;
  });
  m_settingsWindow.setMprisProvider([this] { return mpris(); });
  m_settingsWindow.setLinkProvider([this] { return m_linkService.get(); });
  m_settingsWindow.setOneAlertSwitch([this](bool on) { m_notificationManager.setOneAlert(on); });
  m_settingsWindow.setPowerProfilesProvider([this] { return powerProfiles(); });
  m_settingsWindow.setPowerConfigProvider([this] { return powerConfig(); });
  m_settingsWindow.setIdleInhibitor(&idleInhibitor());
  m_settingsWindow.setSystemHealthProvider([this] { return m_systemHealthService.get(); });
  m_settingsWindow.setSoftwareUpdateSources(
      [this] { return softwareUpdateService(); },
      [this] {
        std::vector<std::pair<std::string, std::string>> failures;
        for (const auto& failure : m_hooksModule->service().dirHookFailures()) {
          failures.emplace_back(failure.event, failure.script);
        }
        return failures;
      },
      [this] { m_sessionActionRunner.requestReboot(); }
  );
  m_settingsWindow.setBatteryAppsSources(
      [this] { return ensureActivityMonitor(); }, &m_activityDetails, &m_screenTimeModule->service(),
      [this](const std::string& key) { openActivityWindow(key, true); }
  );
  m_settingsWindow.setFileWatcher(&m_fileWatcher);
  m_settingsWindow.setPluginManager(&m_pluginManager);
  m_settingsWindow.setIpcService(&m_ipcService);
  m_settingsWindow.setActivity(
      [this]() -> std::optional<std::size_t> {
        return m_backgroundActivityMonitor != nullptr ? m_backgroundActivityMonitor->flaggedCount() : std::nullopt;
      },
      [this] { openActivityWindow({}, true); }
  );
  m_settingsWindow.setAsyncTextureCache(&m_asyncTextureCache);
  m_settingsWindow.setCalendarService(&calendarService());
  calendarService().setCredentialChangeCallback([this] {
    m_settingsWindow.onExternalOptionsChanged();
    m_secretServiceWatch.consumerChanged();
  });
  m_settingsWindow.setClipboardService(&clipboardService());
  clipboardService().setPersistenceChangeCallback([this] { m_settingsWindow.onExternalOptionsChanged(); });
  m_settingsWindow.setNotificationManager(&m_notificationManager);
  m_settingsWindow.setLocationProvider([this] { return &locationService(); });
  locationService().addChangeCallback([this] { m_settingsWindow.onLocationChanged(); });
}

void Application::giveSettingsWindowLooks() {
  m_settingsWindow.setSyncGreeterAppearance(
      [this] { m_greeterSync.sync(); },
      [this] { return greeter::appearanceSyncAvailable(greeterSyncSettings(m_configService.config())); }
  );
  m_settingsWindow.setWallpaperAccent([this] {
    refreshWallpaperAccent(true);
    return m_wallpaperAccent;
  });
  m_settingsWindow.setAccentChoices([this](bool light) {
    const auto custom = m_desktopTheme.userAccent(light);
    return SettingsWindow::AccentChoices{
        .theme = StringUtils::toLower(formatRgbHex(m_desktopTheme.themeAccent(light))),
        .custom = custom ? StringUtils::toLower(formatRgbHex(*custom)) : std::string{},
    };
  });
}

void Application::giveSettingsWindowActions() {
  m_settingsWindow.setOpenDesktopWidgetEditor([this] {
    if (m_lockscreenWidgetsController.isEditing()) {
      m_lockscreenWidgetsController.exitEdit();
    }
    const bool wasEditing = m_desktopWidgetsController.isEditing();
    m_desktopWidgetsController.toggleEdit();
    if (!wasEditing && m_desktopWidgetsController.isEditing()) {
      notify::info(
          kShellNotificationAppName, i18n::tr("notifications.internal.desktop-widgets-editor"),
          i18n::tr("notifications.internal.desktop-widgets-editor-enabled"), NoticeTarget::Nothing{}
      );
    }
  });
  m_settingsWindow.setOpenLockscreenWidgetEditor([this] {
    if (!isLockScreenEnabled(m_configService.config())) {
      return;
    }
    if (m_lockScreen.isActive()) {
      notify::info(
          kShellNotificationAppName, i18n::tr("notifications.internal.lockscreen-widgets-editor"),
          i18n::tr("notifications.internal.lockscreen-widgets-editor-blocked-locked"), NoticeTarget::Nothing{}
      );
      return;
    }
    if (m_desktopWidgetsController.isEditing()) {
      m_desktopWidgetsController.exitEdit();
    }
    m_lockscreenWidgetsController.toggleEdit();
  });
  m_settingsWindow.setOpenWallpaperPanel([this] {
    m_panelManager.openWindowFromInput(true, m_wallpaperAppWindow.isOpen(), [this](std::string token) {
      m_wallpaperAppWindow.open(token);
    });
  });
  m_settingsWindow.setOpenScreenTime([this] {
    m_panelManager.openPanel(
        "control-center",
        PanelOpenRequest{
            .output = m_compositorPlatform.preferredInteractiveOutput(), .context = "detail-screen-time"
        }
    );
  });
}

void Application::giveSettingsWindowResets() {
  m_settingsWindow.setResetEncryptedStorage([this] {
    clipboardService().clearEncryptedPersistenceForRecovery([this](bool clipboardCleared) {
      calendarService().clearEncryptedCacheForRecovery([this, clipboardCleared](bool calendarCleared) {
        const bool notificationsCleared = m_notificationManager.clearEncryptedHistoryForRecovery();
        if (!clipboardCleared || !calendarCleared || !notificationsCleared) {
          m_settingsWindow.showTransientStatus(i18n::tr("settings.storage-recovery.error-delete"), true);
          m_settingsWindow.onExternalOptionsChanged();
          return;
        }
        m_storageKeyProvider.resetAfterEncryptedDataCleared([this](bool success) {
          m_settingsWindow.showTransientStatus(
              i18n::tr(success ? "settings.storage-recovery.success" : "settings.storage-recovery.error-key"), !success
          );
          m_settingsWindow.onExternalOptionsChanged();
        });
      });
    });
  });
  m_settingsWindow.setResetLauncherUsage([this] {
    if (m_launcherPanel != nullptr) {
      m_launcherPanel->clearUsage();
    }
    notify::info(
        kShellNotificationAppName, i18n::tr("notifications.internal.launcher-usage-reset"),
        i18n::tr("notifications.internal.launcher-usage-reset-success"), NoticeTarget::Nothing{}
    );
  });
  m_settingsWindow.setResetScreenTime([this] {
    m_screenTimeModule->service().clearAll();
    notify::info(
        kShellNotificationAppName, i18n::tr("notifications.internal.screen-time-reset"),
        i18n::tr("notifications.internal.screen-time-reset-success"), NoticeTarget::Nothing{}
    );
  });
}
