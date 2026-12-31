#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "dbus/mpris/mpris_service.h"
#include "dbus/tray/tray_service.h"
#include "pipewire/audio_settings.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/sound_player.h"
#include "shell/osd/audio_osd.h"
#include "shell/osd/brightness_osd.h"
#include "shell/osd/keyboard_backlight_osd.h"
#include "shell/osd/keyboard_layout_osd.h"
#include "shell/osd/lock_keys_osd.h"
#include "shell/osd/media_osd.h"
#include "shell/osd/osd_ipc.h"
#include "shell/osd/osd_overlay.h"
#include "shell/osd/privacy_osd.h"
#include "system/brightness_service.h"
#include "system/keyboard_backlight_service.h"
#include "system/lock_keys_service.h"

#include <chrono>
#include <cstdint>
#include <memory>

namespace {

  class LevelDisplaysFeature final : public shell_features::Feature {
  public:
    explicit LevelDisplaysFeature(ShellServices& services)
        : m_services(services), m_config(services.get<ConfigService>()), m_platform(services.get<CompositorPlatform>()),
          m_overlay(services.get<OsdOverlay>()) {}

    void start() override {
      m_audioOsd.bindOverlay(m_overlay);
      m_audioOsd.setSoundPlayer(m_services.find<SoundPlayer>());
      if (const PipeWireService* pipewire = m_services.find<PipeWireService>(); pipewire != nullptr) {
        m_audioOsd.onAudioStateChanged(*pipewire);
      }
      m_brightnessOsd.bindOverlay(m_overlay);
      if (const BrightnessService* brightness = m_services.find<BrightnessService>(); brightness != nullptr) {
        m_brightnessOsd.primeFromService(*brightness);
      }
      m_keyboardBacklightOsd.bindOverlay(m_overlay);
      if (const LockKeysService* lockKeys = m_services.find<LockKeysService>(); lockKeys != nullptr) {
        m_lockKeysOsd.bindOverlay(m_overlay);
        m_lockKeysOsd.primeFromService(*lockKeys);
      }
      m_keyboardLayoutOsd.bindOverlay(m_overlay);
      m_keyboardLayoutOsd.prime(m_platform);
      m_mediaOsd.bindOverlay(m_overlay);
      m_privacyOsd.bindOverlay(m_overlay);
    }

    void registerIpc(IpcService& ipc) override {
      registerLevelOsdIpc(
          ipc, m_audioOsd, m_brightnessOsd, m_keyboardBacklightOsd,
          {
              .service = [this] { return m_stopped ? nullptr : m_services.find<PipeWireService>(); },
              .maxVolume = [this] { return maxAudioVolume(audioSettings(m_config.config())); },
          }
      );
    }

    void audioChanged() override {
      if (m_stopped) {
        return;
      }
      if (const PipeWireService* pipewire = m_services.find<PipeWireService>(); pipewire != nullptr) {
        m_audioOsd.onAudioStateChanged(*pipewire);
        m_privacyOsd.onPrivacyStateChanged(*pipewire);
      }
    }

    void volumePreview(bool isInput, std::uint32_t id, float volume, bool muted) override {
      if (m_stopped) {
        return;
      }
      if (isInput) {
        m_audioOsd.showInput(id, volume, muted);
      } else {
        m_audioOsd.showOutput(id, volume, muted);
      }
    }

    void brightnessChanged() override {
      if (m_stopped) {
        return;
      }
      if (const BrightnessService* brightness = m_services.find<BrightnessService>(); brightness != nullptr) {
        m_brightnessOsd.onBrightnessChanged(*brightness);
      }
    }

    void holdBrightnessDisplay(std::chrono::milliseconds duration) override {
      if (!m_stopped) {
        m_brightnessOsd.suppressFor(duration);
      }
    }

    void brightnessBatch(bool begin) override {
      if (m_stopped) {
        return;
      }
      if (begin) {
        m_brightnessOsd.beginBatch();
      } else {
        m_brightnessOsd.endBatch();
      }
    }

    void keyboardBacklightChanged() override {
      if (m_stopped) {
        return;
      }
      if (const KeyboardBacklightService* backlight = m_services.find<KeyboardBacklightService>();
          backlight != nullptr) {
        m_keyboardBacklightOsd.onBrightnessChanged(*backlight);
      }
    }

    void lockKeysChanged(const LockKeysState& previous, const LockKeysState& current) override {
      if (!m_stopped && m_services.find<LockKeysService>() != nullptr) {
        m_lockKeysOsd.onLockKeysChanged(previous, current);
      }
    }

    void keyboardLayoutChanged() override {
      if (!m_stopped) {
        m_keyboardLayoutOsd.onLayoutChanged(m_platform, m_config.config());
      }
    }

    void trayChanged() override {
      if (m_stopped) {
        return;
      }
      if (const TrayService* tray = m_services.find<TrayService>(); tray != nullptr) {
        m_keyboardLayoutOsd.onTrayChanged(*tray, m_config.config(), true);
      }
    }

    void mediaChanged() override {
      if (m_stopped) {
        return;
      }
      if (const MprisService* mpris = m_services.find<MprisService>(); mpris != nullptr) {
        m_mediaOsd.onMprisChanged(*mpris);
      }
    }

    void stop() override {
      m_stopped = true;
      m_audioOsd.setSoundPlayer(nullptr);
    }

  private:
    ShellServices& m_services;
    ConfigService& m_config;
    CompositorPlatform& m_platform;
    OsdOverlay& m_overlay;
    AudioOsd m_audioOsd;
    BrightnessOsd m_brightnessOsd;
    KeyboardBacklightOsd m_keyboardBacklightOsd;
    MediaOsd m_mediaOsd;
    LockKeysOsd m_lockKeysOsd;
    KeyboardLayoutOsd m_keyboardLayoutOsd;
    PrivacyOsd m_privacyOsd;
    bool m_stopped = false;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> level_displays(ShellServices& services) {
    return std::make_unique<LevelDisplaysFeature>(services);
  }

} // namespace shell_features
