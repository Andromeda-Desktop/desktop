#include "shell/shortcuts/shortcut_registry.h"
#include "widgets/plugin_setting_specs.h"

#include "shell/shortcuts/clock_time.h"

#include "compositors/compositor_platform.h"
#include "compositors/rotation_lock.h"
#include "clipboard/clipboard_settings.h"
#include "config/config_service.h"
#include "system/screen_time_settings.h"
#include "config/theme_settings.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_display.h"
#include "dbus/link/link_service.h"
#include "dbus/network/nm_hotspot.h"
#include "dbus/power/power_profiles_service.h"
#include "i18n/i18n.h"
#include "idle/idle_inhibitor.h"
#include "notification/notification_manager.h"
#include "pipewire/pipewire_service.h"
#include "scripting/plugin_manifest.h"
#include "scripting/plugin_registry.h"
#include "scripting/plugin_runtime_context.h"
#include "shell/shortcuts/plugin_shortcut.h"
#include "shell/shortcuts/recording_switch.h"
#include "shell/shortcuts/shortcut_services.h"
#include "shell/keyboard_layout_label.h"
#include "shell/panel/panel_manager.h"
#include "system/gamma_service.h"
#include "system/night_light_settings.h"
#include "system/weather_settings.h"
#include "system/rfkill_helper.h"
#include "system/weather_service.h"
#include "theme/theme_service.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <ranges>
#include <vector>

namespace {
  void openTab(std::string_view tab) {
    PanelManager::instance().togglePanel("control-center", PanelOpenRequest{.context = tab});
  }

  // ── Toggle shortcuts ────────────────────────────────────────────────────────

  // Why a Wi-Fi radio cannot be used now; empty when it can.
  std::string wifiRadioReason() {
    if (!hasRfkillRadio(RfkillDeviceType::Wlan)) {
      return i18n::tr("control-center.shortcuts.unavailable.no-wifi");
    }
    if (areAllRadiosSoftBlocked()) {
      return i18n::tr("control-center.shortcuts.unavailable.airplane");
    }
    return {};
  }

  class WifiShortcut final : public Shortcut {
  public:
    explicit WifiShortcut(INetworkService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "wifi"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.wifi"); }
    std::string displayLabel() const override {
      if (m_svc != nullptr) {
        const NetworkState& state = m_svc->state();
        if (state.kind == NetworkConnectivity::Wireless && state.connected && !state.ssid.empty()) {
          return state.ssid;
        }
      }
      return defaultLabel();
    }
    std::string_view iconOn() const override { return "wifi"; }
    std::string_view iconOff() const override { return "wifi-off"; }
    std::string displayIcon() const override {
      if (m_svc == nullptr || !m_svc->available()) {
        return "wifi-question";
      }
      return network_display::wifiGlyphForState(m_svc->state());
    }
    bool isToggle() const override { return true; }
    bool active() const override { return m_svc != nullptr && m_svc->wirelessWanted(); }
    std::string unavailableReason() const override {
      if (m_svc == nullptr || !m_svc->available()) {
        return i18n::tr("control-center.shortcuts.unavailable.no-network");
      }
      return wifiRadioReason();
    }
    void onClick() override {
      if (m_svc != nullptr) {
        m_svc->setWirelessEnabled(!m_svc->wirelessWanted());
      }
    }
    void onRightClick() override { openTab("detail-wifi"); }

  private:
    INetworkService* m_svc;
  };

  class AirplaneShortcut final : public Shortcut {
  public:
    std::string_view id() const override { return "airplane"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.airplane"); }
    std::string_view iconOn() const override { return "plane"; }
    std::string_view iconOff() const override { return "plane"; }
    bool isToggle() const override { return true; }
    bool active() const override { return areAllRadiosSoftBlocked(); }
    void onClick() override { (void)setAllRadiosSoftBlocked(!areAllRadiosSoftBlocked()); }
  };

  class HotspotShortcut final : public Shortcut {
  public:
    explicit HotspotShortcut(NmHotspot* hotspot) : m_hotspot(hotspot) {}
    std::string_view id() const override { return "hotspot"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.hotspot"); }
    std::string_view iconOn() const override { return "access-point"; }
    std::string_view iconOff() const override { return "access-point-off"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_hotspot != nullptr && m_hotspot->active(); }
    std::string unavailableReason() const override {
      return m_hotspot == nullptr ? i18n::tr("control-center.shortcuts.unavailable.no-network") : wifiRadioReason();
    }
    void onClick() override {
      if (m_hotspot != nullptr) {
        m_hotspot->setEnabled(!m_hotspot->active());
      }
    }

  private:
    NmHotspot* m_hotspot;
  };

  // The Link phone: a click rings it or stops the ring, a right click sends it the clipboard.
  class PhoneShortcut final : public Shortcut {
  public:
    explicit PhoneShortcut(LinkService* link) : m_link(link) {}
    std::string_view id() const override { return "phone"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.phone"); }
    std::string displayLabel() const override {
      const LinkDevice* phone = connected();
      if (phone == nullptr) {
        return defaultLabel();
      }
      return i18n::tr(m_link->phoneRinging(phone->id) ? "bar.widgets.phone.stop-ring" : "bar.widgets.phone.ring");
    }
    std::string_view iconOn() const override { return "bell-ringing"; }
    std::string_view iconOff() const override { return "device-mobile"; }
    bool isToggle() const override { return true; }
    bool enabled() const override { return connected() != nullptr; }
    std::string unavailableReason() const override {
      return enabled() ? std::string() : i18n::tr("control-center.shortcuts.unavailable.no-phone");
    }
    bool active() const override {
      const LinkDevice* phone = connected();
      return phone != nullptr && m_link->phoneRinging(phone->id);
    }
    void onClick() override {
      if (const LinkDevice* phone = connected(); phone != nullptr) {
        m_link->ring(phone->id, !m_link->phoneRinging(phone->id));
      }
    }
    void onRightClick() override {
      if (const LinkDevice* phone = connected(); phone != nullptr) {
        m_link->shareClipboard(phone->id);
      }
    }

  private:
    [[nodiscard]] const LinkDevice* connected() const {
      if (m_link == nullptr) {
        return nullptr;
      }
      const auto& devices = m_link->devices();
      const auto it = std::ranges::find_if(devices, &LinkDevice::connected);
      return it != devices.end() ? &*it : nullptr;
    }

    LinkService* m_link;
  };

  class ScreenRecordShortcut final : public Shortcut {
  public:
    explicit ScreenRecordShortcut(RecordingSwitch* recorder) : m_recorder(recorder) {}
    std::string_view id() const override { return "screen-record"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.screen-record"); }
    std::string_view iconOn() const override { return "player-record"; }
    std::string_view iconOff() const override { return "video"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_recorder != nullptr && m_recorder->active(); }
    std::string unavailableReason() const override {
      return m_recorder == nullptr ? i18n::tr("control-center.shortcuts.unavailable.not-supported") : std::string();
    }
    void onClick() override {
      if (m_recorder != nullptr) {
        m_recorder->press();
      }
    }

  private:
    RecordingSwitch* m_recorder;
  };

  class BluetoothShortcut final : public Shortcut {
  public:
    explicit BluetoothShortcut(BluetoothService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "bluetooth"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.bluetooth"); }
    std::string_view iconOn() const override { return "bluetooth"; }
    std::string_view iconOff() const override { return "bluetooth-off"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_svc != nullptr && m_svc->powerWanted(); }
    std::string unavailableReason() const override {
      if (m_svc == nullptr || !m_svc->state().adapterPresent) {
        return i18n::tr("control-center.shortcuts.unavailable.no-bluetooth");
      }
      return areAllRadiosSoftBlocked() ? i18n::tr("control-center.shortcuts.unavailable.airplane") : std::string();
    }
    void onClick() override {
      if (m_svc != nullptr) {
        m_svc->setPowered(!m_svc->powerWanted());
      }
    }
    void onRightClick() override { openTab("detail-bluetooth"); }

  private:
    BluetoothService* m_svc;
  };

  class NightlightShortcut final : public Shortcut {
  public:
    NightlightShortcut(GammaService* svc, CompositorPlatform* platform) : m_svc(svc), m_platform(platform) {}
    std::string_view id() const override { return "nightlight"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.nightlight"); }
    bool enabled() const override { return m_platform != nullptr && m_platform->hasGammaControl(); }
    std::string unavailableReason() const override {
      return enabled() ? std::string() : i18n::tr("control-center.shortcuts.unavailable.no-gamma");
    }
    std::string displayLabel() const override {
      if (m_svc == nullptr) {
        return defaultLabel();
      }
      if (m_svc->forceEnabled()) {
        return i18n::tr("control-center.shortcuts.nightlight-states.forced");
      }
      if (!m_svc->enabled()) {
        return i18n::tr("control-center.shortcuts.nightlight-states.off");
      }
      if (const auto at = m_svc->nextSwitch(); at.has_value()) {
        return i18n::tr(m_svc->active() ? "control-center.quick.until" : "control-center.quick.from", "time",
                        control_center::clockTime(*at));
      }
      // Scheduled and currently warming the screen.
      if (m_svc->active()) {
        return i18n::tr("control-center.shortcuts.nightlight-states.scheduled-night");
      }
      // Scheduled but in the day phase: surface that the click "took" even
      // though the service is in day phase.
      return i18n::tr("control-center.shortcuts.nightlight-states.scheduled-day");
    }
    std::string_view iconOn() const override {
      return m_svc != nullptr && m_svc->forceEnabled() ? "nightlight-forced" : "nightlight-on";
    }
    std::string_view iconOff() const override { return "nightlight-on"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_svc != nullptr && m_svc->enabled(); }
    void onClick() override {
      if (!enabled() || m_svc == nullptr) {
        return;
      }
      m_svc->toggleEnabled();
    }
    void onRightClick() override {
      if (enabled() && m_svc != nullptr) {
        m_svc->toggleForceEnabled();
      }
    }

  private:
    GammaService* m_svc;
    CompositorPlatform* m_platform;
  };

  class NotificationShortcut final : public Shortcut {
  public:
    explicit NotificationShortcut(NotificationManager* svc) : m_svc(svc) {}
    std::string_view id() const override { return "notification"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.notification"); }
    std::string_view iconOn() const override { return "bell-off"; }
    std::string_view iconOff() const override { return "bell"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_svc != nullptr && m_svc->doNotDisturb(); }
    // The symbol of the Focus that is on, else Do Not Disturb's moon.
    std::string displayIcon() const override {
      if (m_svc != nullptr) {
        const auto& active = m_svc->focus().active();
        const focus::Focus* on = active.has_value() ? m_svc->focus().find(active->focusId) : nullptr;
        if (on != nullptr && !on->glyph.empty()) {
          return on->glyph;
        }
      }
      return "moon";
    }
    void onClick() override {
      if (m_svc != nullptr) {
        (void)m_svc->toggleFocus();
      }
    }
    void onRightClick() override { PanelManager::instance().togglePanel("notification-center"); }

  private:
    NotificationManager* m_svc;
  };

  // nightlight.adaptive: the white point follows the room light.
  class RoomLightShortcut final : public Shortcut {
  public:
    explicit RoomLightShortcut(ConfigService* config) : m_config(config) {}
    std::string_view id() const override { return "room_light"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.room-light"); }
    std::string_view iconOn() const override { return "room-light"; }
    std::string_view iconOff() const override { return "room-light"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_config != nullptr && nightLightSettings(m_config->config()).adaptive; }
    void onClick() override {
      if (m_config != nullptr) {
        m_config->setOverride({"nightlight", "adaptive"}, !nightLightSettings(m_config->config()).adaptive);
      }
    }

  private:
    ConfigService* m_config;
  };

  class DarkModeShortcut final : public Shortcut {
  public:
    explicit DarkModeShortcut(noctalia::theme::ThemeService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "dark_mode"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.dark-mode.dark"); }
    std::string displayLabel() const override {
      if (m_svc == nullptr) {
        return defaultLabel();
      }
      switch (m_svc->configuredMode()) {
      case ThemeMode::Dark:
        return i18n::tr("control-center.shortcuts.dark-mode.dark");
      case ThemeMode::Light:
        return i18n::tr("control-center.shortcuts.dark-mode.light");
      case ThemeMode::Auto:
        return i18n::tr("control-center.shortcuts.dark-mode.auto");
      }
      return defaultLabel();
    }
    std::string_view iconOn() const override { return "theme-mode"; }
    std::string_view iconOff() const override { return "theme-mode"; }
    bool isToggle() const override { return true; }
    // On = the resolved look is dark, so "auto" reads On only at night; a click picks the opposite explicit mode.
    bool active() const override { return m_svc != nullptr && m_svc->resolvedMode() == "dark"; }
    void onClick() override {
      if (m_svc != nullptr) {
        m_svc->toggleLightDark();
      }
    }

  private:
    noctalia::theme::ThemeService* m_svc;
  };

  class IdleInhibitorShortcut final : public Shortcut {
  public:
    explicit IdleInhibitorShortcut(IdleInhibitor* svc) : m_svc(svc) {}
    std::string_view id() const override { return "caffeine"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.caffeine"); }
    std::string displayLabel() const override {
      if (const auto end = m_svc != nullptr ? m_svc->end() : std::nullopt; end.has_value()) {
        return i18n::tr("control-center.quick.until", "time", control_center::clockTime(*end));
      }
      return defaultLabel();
    }
    std::string_view iconOn() const override { return "caffeine-on"; }
    std::string_view iconOff() const override { return "caffeine-on"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_svc != nullptr && m_svc->enabled(); }
    // The same gate as the caffeine IPC: without a Wayland or logind backend the toggle would hold nothing.
    bool enabled() const override { return m_svc != nullptr && m_svc->available(); }
    void onClick() override {
      if (enabled()) {
        m_svc->toggle();
      }
    }

  private:
    IdleInhibitor* m_svc;
  };

  class LidKeepAwakeShortcut final : public Shortcut {
  public:
    explicit LidKeepAwakeShortcut(IdleInhibitor* svc) : m_svc(svc) {}
    std::string_view id() const override { return "lid_keep_awake"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.lid-keep-awake"); }
    std::string_view iconOn() const override { return "device-laptop"; }
    std::string_view iconOff() const override { return "device-laptop"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_svc != nullptr && m_svc->lidKeepAwake(); }
    bool enabled() const override { return m_svc != nullptr && m_svc->lidAvailable(); }
    std::string unavailableReason() const override {
      return enabled() ? std::string() : i18n::tr("control-center.shortcuts.unavailable.no-lid");
    }
    void onClick() override {
      if (enabled()) {
        m_svc->toggleLidKeepAwake();
      }
    }

  private:
    IdleInhibitor* m_svc;
  };

  class RotationLockShortcut final : public Shortcut {
  public:
    explicit RotationLockShortcut(RotationLock* lock) : m_lock(lock) {}
    std::string_view id() const override { return "rotation_lock"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.rotation-lock"); }
    std::string_view iconOn() const override { return "andromeda-rotation-lock"; }
    std::string_view iconOff() const override { return "andromeda-rotation-lock"; }
    bool isToggle() const override { return true; }
    bool active() const override { return m_lock != nullptr && m_lock->locked(); }
    bool enabled() const override { return m_lock != nullptr && m_lock->available(); }
    void onClick() override {
      if (enabled()) {
        m_lock->toggle();
      }
    }

  private:
    RotationLock* m_lock;
  };

  class AudioShortcut final : public Shortcut {
  public:
    explicit AudioShortcut(PipeWireService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "audio"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.audio"); }
    std::string_view iconOn() const override { return "volume-x"; }
    std::string_view iconOff() const override { return "volume-high"; }
    bool isToggle() const override { return true; }
    bool active() const override {
      if (m_svc == nullptr) {
        return false;
      }
      const AudioNode* sink = m_svc->defaultSink();
      return sink != nullptr && sink->muted;
    }
    std::string unavailableReason() const override {
      return m_svc != nullptr && m_svc->defaultSink() != nullptr
          ? std::string()
          : i18n::tr("control-center.shortcuts.unavailable.no-sound-output");
    }
    void onClick() override {
      if (m_svc != nullptr) {
        if (const AudioNode* sink = m_svc->defaultSink(); sink != nullptr) {
          m_svc->setMuted(!sink->muted);
        }
      }
    }
    void onRightClick() override { openTab("detail-sound"); }

  private:
    PipeWireService* m_svc;
  };

  class MicMuteShortcut final : public Shortcut {
  public:
    explicit MicMuteShortcut(PipeWireService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "mic_mute"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.mic-mute"); }
    std::string_view iconOn() const override { return "microphone-mute"; }
    std::string_view iconOff() const override { return "microphone"; }
    bool isToggle() const override { return true; }
    bool active() const override {
      if (m_svc == nullptr) {
        return false;
      }
      const AudioNode* source = m_svc->defaultSource();
      return source != nullptr && source->muted;
    }
    std::string unavailableReason() const override {
      return m_svc != nullptr && m_svc->defaultSource() != nullptr
          ? std::string()
          : i18n::tr("control-center.shortcuts.unavailable.no-microphone");
    }
    void onClick() override {
      if (m_svc != nullptr) {
        if (const AudioNode* source = m_svc->defaultSource(); source != nullptr) {
          m_svc->setMicMuted(!source->muted);
        }
      }
    }
    void onRightClick() override { openTab("detail-sound"); }

  private:
    PipeWireService* m_svc;
  };

  class PowerProfileShortcut final : public Shortcut {
  public:
    explicit PowerProfileShortcut(PowerProfilesService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "power_profile"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.power-profile"); }
    std::string displayLabel() const override {
      if (m_svc != nullptr && !m_svc->activeProfile().empty()) {
        return profileLabel(m_svc->activeProfile());
      }
      return defaultLabel();
    }
    std::string_view iconOn() const override {
      return profileGlyphName(m_svc != nullptr ? m_svc->activeProfile() : "");
    }
    std::string_view iconOff() const override { return "balanced"; }
    bool isToggle() const override { return true; }
    bool active() const override {
      return m_svc != nullptr && !m_svc->activeProfile().empty() && m_svc->activeProfile() != "balanced";
    }
    std::string unavailableReason() const override {
      return m_svc != nullptr && !m_svc->activeProfile().empty()
          ? std::string()
          : i18n::tr("control-center.shortcuts.unavailable.no-power-profiles");
    }
    void onClick() override { cycle(1); }
    void onRightClick() override { cycle(-1); }
    void onScroll(int direction) override { cycle(direction); }

  private:
    void cycle(int direction) {
      if (m_svc != nullptr) {
        (void)m_svc->cycleActiveProfile(direction);
      }
    }

    PowerProfilesService* m_svc;
  };

  class WeatherShortcut final : public Shortcut {
  public:
    explicit WeatherShortcut(WeatherService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "weather"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.weather"); }
    std::string displayLabel() const override {
      if (m_svc != nullptr && m_svc->enabled() && m_svc->hasData()) {
        const auto& snapshot = m_svc->snapshot();
        const int temp = static_cast<int>(std::lround(m_svc->displayTemperature(snapshot.current.temperatureC)));
        return std::format("{}{}", temp, m_svc->displayTemperatureUnit());
      }
      return defaultLabel();
    }
    std::string displayIcon() const override {
      if (m_svc == nullptr || !m_svc->enabled()) {
        return "weather-cloud-off";
      }
      if (m_svc->hasData()) {
        const auto& snapshot = m_svc->snapshot();
        return std::string(WeatherService::glyphForCode(snapshot.current.weatherCode, snapshot.current.isDay));
      }
      return "weather-cloud";
    }
    std::string_view iconOn() const override { return "weather-cloud-sun"; }
    std::string_view iconOff() const override { return "weather-cloud-sun"; }
    void onClick() override { openTab("weather"); }
    void onRightClick() override { openTab("weather"); }

  private:
    WeatherService* m_svc;
  };

  class KeyboardLayoutShortcut final : public Shortcut {
  public:
    KeyboardLayoutShortcut(CompositorPlatform* platform, ConfigService* config)
        : m_platform(platform), m_config(config) {}
    std::string_view id() const override { return "keyboard_layout"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.keyboard-layout"); }
    std::string displayLabel() const override {
      const std::string layoutName = resolvedLayoutName();
      return formatKeyboardLayoutLabel(layoutName, KeyboardLayoutDisplayMode::Short);
    }
    std::string_view iconOn() const override { return "keyboard"; }
    std::string_view iconOff() const override { return "keyboard"; }
    void onClick() override {
      if (m_platform != nullptr) {
        (void)m_platform->cycleKeyboardLayout();
      }
      PanelManager::instance().refresh();
    }

  private:
    [[nodiscard]] std::string resolvedLayoutName() const {
      const auto state = m_platform != nullptr ? m_platform->keyboardLayoutState() : std::nullopt;
      if (state.has_value()
          && state->currentIndex >= 0
          && state->currentIndex < static_cast<int>(state->names.size())) {
        return state->names[static_cast<std::size_t>(state->currentIndex)];
      }

      if (m_platform != nullptr) {
        return m_platform->currentKeyboardLayoutName();
      }

      return {};
    }

    CompositorPlatform* m_platform = nullptr;
    ConfigService* m_config = nullptr;
  };

  // ── Action-only shortcuts ────��──────────────────────────────────────────────

  class MediaShortcut final : public Shortcut {
  public:
    explicit MediaShortcut(MprisService* svc) : m_svc(svc) {}
    std::string_view id() const override { return "media"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.media"); }
    std::string_view iconOn() const override { return "media-pause"; }
    std::string_view iconOff() const override { return "media-play"; }
    bool isToggle() const override { return true; }
    bool active() const override {
      if (m_svc == nullptr) {
        return false;
      }
      const auto active = m_svc->activePlayer();
      return active.has_value() && active->playbackStatus == PlaybackStatus::Playing;
    }
    std::string unavailableReason() const override {
      return m_svc != nullptr && m_svc->activePlayer().has_value()
          ? std::string()
          : i18n::tr("control-center.shortcuts.unavailable.nothing-playing");
    }
    void onClick() override {
      if (m_svc != nullptr) {
        (void)m_svc->playPauseActive();
      }
    }
    void onRightClick() override { openTab("detail-media"); }

  private:
    MprisService* m_svc;
  };

  class SystemShortcut final : public Shortcut {
  public:
    std::string_view id() const override { return "system"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.system"); }
    std::string_view iconOn() const override { return "activity"; }
    std::string_view iconOff() const override { return "activity"; }
    void onClick() override { openTab("detail-system"); }
    void onRightClick() override { openTab("detail-system"); }
  };

  class ScreenTimeShortcut final : public Shortcut {
  public:
    std::string_view id() const override { return "screen_time"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.screen-time"); }
    std::string_view iconOn() const override { return "hourglass"; }
    std::string_view iconOff() const override { return "hourglass"; }
    void onClick() override { openTab("detail-screen-time"); }
    void onRightClick() override { openTab("detail-screen-time"); }
  };

  class WallpaperShortcut final : public Shortcut {
  public:
    std::string_view id() const override { return "wallpaper"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.wallpaper"); }
    std::string_view iconOn() const override { return "wallpaper-selector"; }
    std::string_view iconOff() const override { return "wallpaper-selector"; }
    void onClick() override { PanelManager::instance().togglePanel("wallpaper", PanelOpenRequest{.userInput = true}); }
  };

  class SessionShortcut final : public Shortcut {
  public:
    std::string_view id() const override { return "session"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.session"); }
    std::string_view iconOn() const override { return "shutdown"; }
    std::string_view iconOff() const override { return "shutdown"; }
    void onClick() override { openTab("session"); }
  };

  class ClipboardShortcut final : public Shortcut {
  public:
    std::string_view id() const override { return "clipboard"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.clipboard"); }
    std::string_view iconOn() const override { return "clipboard"; }
    std::string_view iconOff() const override { return "clipboard"; }
    void onClick() override { PanelManager::instance().togglePanel("clipboard"); }
  };

  // One press turns the last used VPN on, or every running one off. Its page has a switch for each.
  class VpnShortcut final : public Shortcut {
  public:
    VpnShortcut(INetworkService* svc, ConfigService* config) : m_svc(svc), m_config(config) {}
    std::string_view id() const override { return "vpn"; }
    std::string defaultLabel() const override { return i18n::tr("control-center.shortcuts.vpn"); }
    std::string displayLabel() const override {
      if (m_svc == nullptr) {
        return defaultLabel();
      }
      if (m_svc->state().vpn == VpnState::Activating) {
        return i18n::tr("control-center.detail.vpn.connecting");
      }
      if (m_svc->state().vpn == VpnState::Dropped) {
        return i18n::tr("control-center.detail.vpn.dropped");
      }
      std::string first;
      int more = 0;
      for (const VpnConnectionInfo& vpn : m_svc->vpnConnections()) {
        if (vpn.active) {
          first.empty() ? (void)(first = vpn.name) : (void)++more;
        }
      }
      return first.empty() ? defaultLabel() : more == 0 ? first : std::format("{} +{}", first, more);
    }
    std::string_view iconOn() const override { return "shield-check"; }
    std::string_view iconOff() const override { return "shield"; }
    bool isToggle() const override { return true; }
    bool enabled() const override { return m_svc != nullptr && !m_svc->vpnConnections().empty(); }
    std::string unavailableReason() const override {
      return enabled() ? std::string() : i18n::tr("control-center.shortcuts.unavailable.no-vpn");
    }
    bool active() const override {
      return m_svc != nullptr && std::ranges::any_of(m_svc->vpnConnections(), [this](const VpnConnectionInfo& vpn) {
        return m_svc->vpnWanted(vpn);
      });
    }
    void onClick() override {
      if (!enabled()) {
        return;
      }
      // The list changes with each reply, so walk a copy.
      const std::vector<VpnConnectionInfo> all = m_svc->vpnConnections();
      if (active()) {
        for (const VpnConnectionInfo& vpn : all) {
          if (m_svc->vpnWanted(vpn)) {
            (void)m_svc->deactivateVpnConnection(vpn);
          }
        }
        return;
      }
      const std::string last = m_config != nullptr ? m_config->stateString("control_center", "last_vpn").value_or("") : std::string{};
      const auto it = std::ranges::find(all, last, &VpnConnectionInfo::name);
      (void)m_svc->activateVpnConnection(it != all.end() ? *it : all.front());
    }
    void onRightClick() override { openTab("detail-vpn"); }

  private:
    INetworkService* m_svc;
    ConfigService* m_config;
  };

  using ShortcutCreator = std::unique_ptr<Shortcut> (*)(const ShortcutServices& services);
  using ShortcutAvailability = bool (*)(const Config& config);

  struct BuiltinShortcutDescriptor {
    std::string_view type;
    std::string_view labelKey;
    ShortcutAvailability isAvailable = nullptr;
    ShortcutCreator create = nullptr;
  };

  template <typename T, auto... ServiceMembers>
  constexpr BuiltinShortcutDescriptor builtinShortcut(BuiltinShortcutDescriptor descriptor) {
    descriptor.create = [](const ShortcutServices& services) -> std::unique_ptr<Shortcut> {
      return std::make_unique<T>((services.*ServiceMembers)...);
    };
    return descriptor;
  }

  constexpr auto kBuiltinShortcuts = std::to_array<BuiltinShortcutDescriptor>({
      builtinShortcut<WifiShortcut, &ShortcutServices::network>({
          .type = "wifi",
          .labelKey = "control-center.shortcuts.wifi",
      }),
      builtinShortcut<VpnShortcut, &ShortcutServices::network, &ShortcutServices::config>({
          .type = "vpn",
          .labelKey = "control-center.shortcuts.vpn",
      }),
      builtinShortcut<AirplaneShortcut>({
          .type = "airplane",
          .labelKey = "control-center.shortcuts.airplane",
      }),
      builtinShortcut<HotspotShortcut, &ShortcutServices::hotspot>({
          .type = "hotspot",
          .labelKey = "control-center.shortcuts.hotspot",
      }),
      builtinShortcut<PhoneShortcut, &ShortcutServices::link>({
          .type = "phone",
          .labelKey = "control-center.shortcuts.phone",
      }),
      builtinShortcut<ScreenRecordShortcut, &ShortcutServices::screenRecorder>({
          .type = "screen-record",
          .labelKey = "control-center.shortcuts.screen-record",
      }),
      builtinShortcut<BluetoothShortcut, &ShortcutServices::bluetooth>({
          .type = "bluetooth",
          .labelKey = "control-center.shortcuts.bluetooth",
      }),
      builtinShortcut<NightlightShortcut, &ShortcutServices::nightLight, &ShortcutServices::platform>({
          .type = "nightlight",
          .labelKey = "control-center.shortcuts.nightlight",
      }),
      builtinShortcut<RoomLightShortcut, &ShortcutServices::config>({
          .type = "room_light",
          .labelKey = "control-center.shortcuts.room-light",
      }),
      builtinShortcut<NotificationShortcut, &ShortcutServices::notifications>({
          .type = "notification",
          .labelKey = "control-center.shortcuts.notification",
      }),
      builtinShortcut<DarkModeShortcut, &ShortcutServices::theme>({
          .type = "dark_mode",
          .labelKey = "control-center.shortcuts.dark-mode.dark",
      }),
      builtinShortcut<IdleInhibitorShortcut, &ShortcutServices::idleInhibitor>({
          .type = "caffeine",
          .labelKey = "control-center.shortcuts.caffeine",
      }),
      builtinShortcut<LidKeepAwakeShortcut, &ShortcutServices::idleInhibitor>({
          .type = "lid_keep_awake",
          .labelKey = "control-center.shortcuts.lid-keep-awake",
      }),
      builtinShortcut<RotationLockShortcut, &ShortcutServices::rotationLock>({
          .type = "rotation_lock",
          .labelKey = "control-center.shortcuts.rotation-lock",
      }),
      builtinShortcut<AudioShortcut, &ShortcutServices::audio>({
          .type = "audio",
          .labelKey = "control-center.shortcuts.audio",
      }),
      builtinShortcut<MicMuteShortcut, &ShortcutServices::audio>({
          .type = "mic_mute",
          .labelKey = "control-center.shortcuts.mic-mute",
      }),
      builtinShortcut<PowerProfileShortcut, &ShortcutServices::powerProfiles>({
          .type = "power_profile",
          .labelKey = "control-center.shortcuts.power-profile",
      }),
      builtinShortcut<MediaShortcut, &ShortcutServices::mpris>({
          .type = "media",
          .labelKey = "control-center.shortcuts.media",
      }),
      builtinShortcut<WeatherShortcut, &ShortcutServices::weather>({
          .type = "weather",
          .labelKey = "control-center.shortcuts.weather",
          .isAvailable = [](const Config& config) { return weatherSettings(config).enabled; },
      }),
      builtinShortcut<SystemShortcut>({
          .type = "system",
          .labelKey = "control-center.shortcuts.system",
          .isAvailable = [](const Config&) { return true; },
      }),
      builtinShortcut<ScreenTimeShortcut>({
          .type = "screen_time",
          .labelKey = "control-center.shortcuts.screen-time",
          .isAvailable = [](const Config& config) { return screenTimeEnabled(config); },
      }),
      builtinShortcut<KeyboardLayoutShortcut, &ShortcutServices::platform, &ShortcutServices::config>({
          .type = "keyboard_layout",
          .labelKey = "control-center.shortcuts.keyboard-layout",
      }),
      builtinShortcut<WallpaperShortcut>({
          .type = "wallpaper",
          .labelKey = "control-center.shortcuts.wallpaper",
      }),
      builtinShortcut<SessionShortcut>({
          .type = "session",
          .labelKey = "control-center.shortcuts.session",
      }),
      builtinShortcut<ClipboardShortcut>({
          .type = "clipboard",
          .labelKey = "control-center.shortcuts.clipboard",
          .isAvailable = [](const Config& config) { return clipboardSettings(config).enabled; },
      }),
  });

  const BuiltinShortcutDescriptor* findBuiltinShortcut(std::string_view type) {
    for (const auto& shortcut : kBuiltinShortcuts) {
      if (shortcut.type == type) {
        return &shortcut;
      }
    }
    return nullptr;
  }

} // namespace

std::vector<ShortcutRegistry::CatalogEntry> ShortcutRegistry::catalog() {
  // Built-in shortcuts plus every currently active plugin [[shortcut]] entry.
  auto result = kBuiltinShortcuts
      | std::views::transform([](const BuiltinShortcutDescriptor& shortcut) {
                  return CatalogEntry{.type = std::string(shortcut.type), .labelKey = std::string(shortcut.labelKey)};
                })
      | std::ranges::to<std::vector>();
  scripting::PluginRegistry::instance().ensureScanned();
  for (const auto& entry : scripting::PluginRegistry::instance().entriesOfKind(scripting::PluginEntryKind::Shortcut)) {
    std::string id = entry.fullId();
    std::string label = entry.manifest->name.empty() ? id : entry.manifest->name;
    result.push_back(CatalogEntry{.type = std::move(id), .labelKey = std::move(label), .literalLabel = true});
  }
  return result;
}

bool ShortcutRegistry::isAvailable(std::string_view type, const Config& config) {
  const auto* shortcut = findBuiltinShortcut(type);
  return shortcut == nullptr || shortcut->isAvailable == nullptr || shortcut->isAvailable(config);
}

std::unique_ptr<Shortcut> ShortcutRegistry::create(std::string_view type, const ShortcutServices& s) {
  if (auto entry = scripting::PluginRegistry::instance().resolve(type);
      entry.has_value() && entry->entry->kind == scripting::PluginEntryKind::Shortcut) {
    if (s.scriptApi == nullptr) {
      return nullptr;
    }
    auto seeded = scripting::seedEntrySettings(*entry->entry, {});
    static const std::unordered_map<std::string, WidgetSettingValue> kNoPluginOverrides;
    const auto* overrides = &kNoPluginOverrides;
    if (s.config != nullptr) {
      const auto& pluginSettings = s.config->config().features.get<settings::PluginSettings>().byPlugin;
      if (const auto psIt = pluginSettings.find(entry->manifest->id); psIt != pluginSettings.end()) {
        overrides = &psIt->second;
      }
    }
    scripting::mergePluginSettings(*entry->manifest, *overrides, seeded);
    return std::make_unique<PluginShortcut>(scripting::PluginRuntimeContext{
        .entryId = entry->fullId(),
        .sourcePath = entry->sourcePath,
        .pluginDir = entry->pluginDir,
        .settings = std::move(seeded),
        .scriptApi = *s.scriptApi,
        .fileWatcher = s.fileWatcher,
        .httpClient = s.httpClient,
        .clipboard = s.clipboard,
        .platform = s.platform,
    });
  }
  const auto* shortcut = findBuiltinShortcut(type);
  if (shortcut == nullptr || (s.config != nullptr && !isAvailable(type, s.config->config()))) {
    return nullptr;
  }
  return shortcut->create(s);
}
