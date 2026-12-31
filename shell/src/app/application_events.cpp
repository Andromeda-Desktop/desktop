#include "i18n/i18n.h"
#include "alerts/battery_settings.h"
#include "application.h"
#include "application_internal.h"
#include "app/modules/hooks_module.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_display.h"
#include "dbus/upower/upower_service.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/auth_status_source.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/palette.h"
#include "pipewire/sound_player.h"
#include "render/backend/render_backend.h"
#include "render/core/icon_color_scheme.h"
#include "system/icon_resolver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <exception>

namespace {
  constexpr Logger kLog("app");

  std::string_view powerProfileOriginName(PowerProfilesChangeOrigin origin) {
    switch (origin) {
    case PowerProfilesChangeOrigin::Noctalia:
      return "andromeda";
    case PowerProfilesChangeOrigin::External:
      return "external";
    }
    return "external";
  }
} // namespace

void Application::updateIconColorScheme() {
  std::vector<std::string> roots = IconResolver::colorSchemeThemeRoots();
  std::string stylesheet = roots.empty() ? std::string() : iconColorSchemeStylesheet(palette);
  std::string key = stylesheet;
  for (const auto& root : roots) {
    key += root;
    key += '\n';
  }
  if (key == m_iconColorScheme) {
    return;
  }
  const bool hadScheme = !m_iconColorScheme.empty();
  m_iconColorScheme = std::move(key);
  icon_color_scheme::set(std::move(roots), std::move(stylesheet));
  if (hadScheme || !m_iconColorScheme.empty()) {
    m_asyncTextureCache.reloadResidentTextures();
    m_sharedTextureCache.reloadResidentTextures();
    requestAllSurfacesRedraw();
  }
}

void Application::onIconThemeChanged() {
  kLog.info("system icons changed; refreshing icon consumers");
  updateIconColorScheme();
  m_asyncTextureCache.retryFailed();
  m_sharedTextureCache.retryFailed();
  m_bar.reload();
  m_dock.reload();
  m_panelManager.onIconThemeChanged();
}

void Application::onGraphicsReset(RenderGraphicsResetStatus status) {
  (void)status;
  m_graphicsRecovery.onReset();
}

void Application::recoverGraphicsAfterReset() {
  try {
    // A robust-context reset invalidates the whole share group. Tear down every
    // child before replacing the root, and do it outside the render callback.
    m_lockScreen.prepareForGraphicsReset();
    m_thumbnailService.abandonGpuResources();
    m_sharedTextureCache.abandonGpuResources();
    m_asyncTextureCache.abandonGpuResources();
    m_renderContext.prepareForGraphicsReset();

    m_glShared.recreateRootContext();
    m_renderContext.restoreAfterGraphicsReset(m_glShared);

    m_sharedTextureCache.reloadResidentTextures();
    m_asyncTextureCache.reloadResidentTextures();
    m_renderContext.finishGraphicsResetRecovery();
    m_thumbnailService.invalidateGpuResources(m_renderContext.backend().textureManager());
    m_wallpaper.onGpuResourcesInvalidated();
    m_lockScreen.onGpuResourcesInvalidated();
    ContextMenuPopup::relayoutOpen();
    m_settingsWindow.requestRedraw();
    for (const auto& window : m_agentDesktops) {
      window->onGraphicsReset();
    }
    requestAllSurfacesRedraw();
    m_graphicsRecovery.succeeded();
    kLog.info("graphics context recovery completed");
  } catch (const std::exception& e) {
    const auto delay = m_graphicsRecovery.failed();
    if (!delay) {
      kLog.error(
          "graphics context recovery failed after {} attempts; rendering stays disabled: {}",
          m_graphicsRecovery.failedAttempts(), e.what()
      );
      return;
    }
    kLog.warn(
        "graphics context recovery failed (attempt {}); retrying in {}ms: {}", m_graphicsRecovery.failedAttempts(),
        delay->count(), e.what()
    );
  }
}

void Application::requestAllSurfacesRedraw() {
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_bar.requestRedraw();
    m_dock.requestRedraw();
    m_desktopWidgetsController.requestRedraw();
    m_panelManager.requestRedraw();
    m_lockScreen.requestLayout();
    m_colorPickerDialogPopup.requestRedraw();
    m_glyphPickerDialogPopup.requestRedraw();
    m_fileDialogPopup.requestRedraw();
    m_searchPickerDialogPopup.requestRedraw();
  });
}

void Application::refreshLockStatus() {
  AuthColumn::Status status;
  if (upower() != nullptr && upower()->state().isPresent) {
    const auto& battery = upower()->state();
    fillBatteryStatus(status, battery, batterySettings(m_configService.config()).warningThreshold);
    if (battery.state == BatteryState::Charging) {
      const std::int64_t minutes = battery.timeToFull / 60;
      status.chargingText = minutes <= 0 ? i18n::tr("lockscreen.cards.charging", "percent", std::lround(battery.percentage))
          : minutes < 60
          ? i18n::tr("lockscreen.cards.charging-full-in", "time", std::format("{} min", minutes))
          : i18n::tr("lockscreen.cards.charging-full-in", "time", std::format("{} h {} min", minutes / 60, minutes % 60));
    }
  }
  if (network() != nullptr && network()->hasStateSnapshot()) {
    status.networkGlyph = network_display::glyphForState(network()->state());
  }
  m_lockScreen.setStatus(std::move(status));
}

void Application::onUpowerStateChangedForHooks() {
  refreshLockStatus();
  if (upower() == nullptr) {
    return;
  }
  const auto& state = upower()->state();
  const auto plugged = state.isPresent ? std::optional(state.pluggedIn()) : std::nullopt;
  if (plugged.has_value()) {
    if (m_prevBatteryPluggedForEvents.has_value()
        && *m_prevBatteryPluggedForEvents != *plugged
        && m_soundPlayer != nullptr) {
      m_soundPlayer->play(*plugged ? SoundPlayer::kEventPowerPlug : SoundPlayer::kEventPowerUnplug);
    }
    m_prevBatteryPluggedForEvents = plugged;
  } else if (!state.isPresent) {
    m_prevBatteryPluggedForEvents.reset();
  }
  for (const auto& event : m_batteryHookState.update(state)) {
    if (event.env.empty()) {
      m_hooksModule->service().fire(event.kind);
    } else {
      m_hooksModule->service().fire(event.kind, event.env);
    }
  }
}

void Application::onNetworkStateChangedForEvents(const NetworkState& state, NetworkChangeOrigin origin) {
  refreshLockStatus();
  if (!m_prevWirelessEnabledForEvents.has_value()) {
    m_prevWirelessEnabledForEvents = state.wirelessEnabled;
    return;
  }
  const bool prev = *m_prevWirelessEnabledForEvents;
  if (prev != state.wirelessEnabled) {
    if (origin != NetworkChangeOrigin::Noctalia) {
      m_osdOverlay.show(wifiOsdContent(state.wirelessEnabled));
    }
    if (state.wirelessEnabled) {
      m_hooksModule->service().fire(HookKind::WifiEnabled);
    } else {
      m_hooksModule->service().fire(HookKind::WifiDisabled);
    }
  }
  m_prevWirelessEnabledForEvents = state.wirelessEnabled;
}

void Application::onBluetoothStateChangedForEvents(const BluetoothState& state, BluetoothStateChangeOrigin origin) {
  if (!m_prevBluetoothPoweredForEvents.has_value()) {
    m_prevBluetoothPoweredForEvents = state.powered;
    return;
  }
  const bool prev = *m_prevBluetoothPoweredForEvents;
  if (prev != state.powered) {
    if (origin != BluetoothStateChangeOrigin::Noctalia) {
      m_osdOverlay.show(bluetoothOsdContent(state.powered));
    }
    if (state.powered) {
      m_hooksModule->service().fire(HookKind::BluetoothEnabled);
    } else {
      m_hooksModule->service().fire(HookKind::BluetoothDisabled);
    }
  }
  m_prevBluetoothPoweredForEvents = state.powered;
}

void Application::onPowerProfileChangedForEvents(const PowerProfilesState& state, PowerProfilesChangeOrigin origin) {
  if (state.activeProfile.empty()) {
    return;
  }
  if (!m_prevPowerProfileActiveForEvents.has_value()) {
    m_prevPowerProfileActiveForEvents = state.activeProfile;
    return;
  }
  const std::string prev = *m_prevPowerProfileActiveForEvents;
  if (prev != state.activeProfile) {
    if (origin != PowerProfilesChangeOrigin::Noctalia) {
      m_osdOverlay.show(powerProfileOsdContent(state.activeProfile));
    }
    m_hooksModule->service().fire(
        HookKind::PowerProfileChanged,
        {{"ANDROMEDA_POWER_PROFILE", state.activeProfile},
         {"ANDROMEDA_POWER_PROFILE_PREVIOUS", prev},
         {"ANDROMEDA_POWER_PROFILE_ORIGIN", std::string(powerProfileOriginName(origin))}}
    );
  }
  m_prevPowerProfileActiveForEvents = state.activeProfile;
}
