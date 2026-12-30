#include "app/greeter_sync.h"

#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "lockscreen/lockscreen_settings.h"
#include "notification/notifications.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/greeter/greeter_sync_settings.h"
#include "shell/osk/osk_settings.h"
#include "theme/theme_service.h"
#include "time/time_format.h"
#include "util/string_utils.h"

#include <chrono>
#include <utility>

namespace {
  constexpr Logger kLog("greeter-sync");
}

GreeterSync::GreeterSync(
    ConfigService& config, noctalia::theme::ThemeService& theme, CompositorPlatform& platform, Hooks hooks
)
    : m_config(config), m_theme(theme), m_platform(platform), m_hooks(std::move(hooks)) {}

GreeterSync::~GreeterSync() { greeter::setLockWallpaperBakeReady({}); }

void GreeterSync::start() {
  m_lockscreen = lockscreenSettings(m_config.config());
  m_keyboard = onScreenKeyboardSettings(m_config.config());
  m_clock24h = formatIs24Hour(localeSettings(m_config.config()).timeFormat);
  m_language = i18n::Service::instance().language();
  m_uiScale = accessibilitySettings(m_config.config()).uiScale;
  greeter::setLockWallpaperBakeReady([this] { scheduleAuto(); });
}

void GreeterSync::onConfigReload() {
  const bool clock24h = formatIs24Hour(localeSettings(m_config.config()).timeFormat);
  const std::string_view language = i18n::Service::instance().language();
  const OnScreenKeyboardConfig& keyboard = onScreenKeyboardSettings(m_config.config());
  const float uiScale = accessibilitySettings(m_config.config()).uiScale;
  if (lockscreenSettings(m_config.config()) != m_lockscreen
      || keyboard != m_keyboard
      || clock24h != m_clock24h
      || uiScale != m_uiScale
      || language != m_language) {
    m_uiScale = uiScale;
    m_lockscreen = lockscreenSettings(m_config.config());
    m_keyboard = keyboard;
    m_clock24h = clock24h;
    m_language = language;
    scheduleAuto();
  }
}

void GreeterSync::onDepthMasksChanged() {
  // Only the Picture layout has something stand in front of the clock.
  const LockscreenConfig& lock = lockscreenSettings(m_config.config());
  if (lock.theme != "ryoku" && lock.layout == "picture") {
    scheduleAuto();
  }
}

void GreeterSync::reportFailure(bool quiet) {
  if (quiet) {
    notify::error(
        kShellNotificationAppName, i18n::tr("notifications.internal.greeter-sync"),
        i18n::tr("settings.errors.sync-greeter"), NoticeTarget::SettingsPage{"lock-screen"}
    );
  } else {
    m_hooks.settingsError(i18n::tr("settings.errors.sync-greeter"));
  }
}

void GreeterSync::sync(bool quiet) {
  if (!greeter::appearanceSyncAvailable(greeterSyncSettings(m_config.config()))) {
    return;
  }
  if (!greeter::sessionOwnsDisplays(&m_platform)) {
    if (!quiet) {
      m_hooks.settingsError(i18n::tr("settings.errors.sync-greeter-physical-only"));
    }
    return;
  }

  const std::uint64_t generation = m_generation + 1;

  const auto complete = [this, generation, quiet](bool success) {
    DeferredCall::callLaterIfAlive(m_alive, [this, generation, quiet, success] {
      if (generation != m_generation) {
        return;
      }
      m_timeoutTimer.stop();
      if (success) {
        if (!quiet) {
          notify::info(
              kShellNotificationAppName, i18n::tr("notifications.internal.greeter-sync"),
              i18n::tr("notifications.internal.greeter-sync-success"), NoticeTarget::Nothing{}
          );
        }
        return;
      }
      reportFailure(quiet);
    });
  };

  const auto launched = [this, generation, quiet](greeter::GreeterSyncLaunch launch) {
    if (generation == m_generation) {
      onLaunched(generation, quiet, launch);
    }
  };
  if (!greeter::syncAppearanceToGreeterAsync(
          m_config, m_theme.resolvedShellMode(), launched, complete, &m_platform, m_hooks.logindOnSystemBus()
      )) {
    // A change (or a finished wallpaper bake) during a running sync syncs again after it, or the greeter keeps the
    // older look until an unrelated sync. The helper's deadline bounds the retries.
    if (quiet) {
      scheduleAuto();
    } else {
      notify::info(
          kShellNotificationAppName, i18n::tr("notifications.internal.greeter-sync"),
          i18n::tr("notifications.internal.greeter-sync-pending"), NoticeTarget::Nothing{}
      );
    }
    return;
  }

  m_generation = generation;
  m_timeoutTimer.stop();
}

void GreeterSync::onLaunched(std::uint64_t generation, bool quiet, greeter::GreeterSyncLaunch launch) {
  if (launch == greeter::GreeterSyncLaunch::Failed) {
    reportFailure(quiet);
    return;
  }
  if (launch == greeter::GreeterSyncLaunch::StagedOnly) {
    if (quiet) {
      reportFailure(quiet);
    } else {
      notify::info(
          kShellNotificationAppName, i18n::tr("notifications.internal.greeter-sync"),
          i18n::tr("notifications.internal.greeter-sync-pending-manual"), NoticeTarget::Nothing{}
      );
    }
    return;
  }
  if (quiet) {
    return;
  }
  const bool legacySync = launch == greeter::GreeterSyncLaunch::LaunchedLegacy;
  const bool customPrivilege = !StringUtils::trim(greeterSyncSettings(m_config.config()).privilegeCommand).empty();
  const bool polkitAgentActive = m_hooks.polkitAgentActive();
  const bool inSessionPolkit = m_hooks.inSessionPolkit();
  const char* pendingBodyKey =
      legacySync ? "notifications.internal.greeter-sync-pending-legacy" : "notifications.internal.greeter-sync-pending";
  if (!legacySync && !customPrivilege && !polkitAgentActive && !inSessionPolkit) {
    pendingBodyKey = "notifications.internal.greeter-sync-pending-manual-pkexec";
  } else if (!legacySync && !customPrivilege && !polkitAgentActive) {
    pendingBodyKey = "notifications.internal.greeter-sync-pending-console";
  }
  notify::info(
      kShellNotificationAppName, i18n::tr("notifications.internal.greeter-sync"), i18n::tr(pendingBodyKey),
      NoticeTarget::Nothing{}
  );

  m_timeoutTimer.start(std::chrono::seconds(90), [this, generation, inSessionPolkit, legacySync] {
    if (generation != m_generation) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this, generation, inSessionPolkit, legacySync] {
      if (generation != m_generation) {
        return;
      }
      notify::error(
          kShellNotificationAppName, i18n::tr("notifications.internal.greeter-sync"),
          i18n::tr(
              inSessionPolkit  ? "notifications.internal.greeter-sync-timeout"
                  : legacySync ? "notifications.internal.greeter-sync-timeout-manual"
                               : "notifications.internal.greeter-sync-timeout-manual-pkexec"
          ),
          NoticeTarget::SettingsPage{"lock-screen"}
      );
      m_hooks.settingsError(
          i18n::tr(
              inSessionPolkit  ? "settings.errors.sync-greeter-timeout"
                  : legacySync ? "settings.errors.sync-greeter-timeout-manual"
                               : "settings.errors.sync-greeter-timeout-manual-pkexec"
          )
      );
    });
  });
}

void GreeterSync::scheduleAuto() {
  if (!greeterSyncSettings(m_config.config()).autoSync
      || !greeter::appearanceSyncAvailable(greeterSyncSettings(m_config.config()))) {
    return;
  }
  if (!greeter::sessionOwnsDisplays(&m_platform)) {
    if (!m_skipLogged) {
      m_skipLogged = true;
      kLog.info("greeter auto sync is off: this session is not on the physical displays");
    }
    return;
  }
  m_autoTimer.stop();
  m_autoTimer.start(std::chrono::milliseconds(1000), [this] { sync(true); });
}
