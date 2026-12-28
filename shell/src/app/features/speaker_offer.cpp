#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "config/config_service.h"
#include "core/log.h"
#include "core/timer_manager.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "shell/settings/speaker_sound.h"
#include "shell/settings/speaker_tuning.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace {

  constexpr Logger kLog("app");

  // Dual boot: once per user, offer the Windows speaker tuning while only our basic tuning plays.
  class SpeakerOfferFeature final : public shell_features::Feature {
  public:
    explicit SpeakerOfferFeature(ShellServices& services)
        : m_config(services.get<ConfigService>()), m_notifications(services.get<NotificationManager>()),
          m_tuning(services.get<settings::SpeakerTuning>()) {}

    void start() override {
      // After login settles: the notification island has no surface during startup and drops banners.
      m_timer.start(std::chrono::seconds(10), [this] { offer(); });
    }

    void stop() override {
      m_stopped = true;
      m_timer.stop();
    }

  private:
    void offer() {
      if (m_stopped || m_config.stateBool("sound", "windows_tuning_offered").value_or(false)) {
        return;
      }
      const NoticeCode use = [this](std::uint32_t, const std::string&) {
        if (m_stopped) {
          return;
        }
        m_tuning.importWindows([this](bool ok, const std::string& err) {
          if (m_stopped) {
            return;
          }
          m_notifications.addInternal(
              {.appName = i18n::tr("settings.sound.speaker-sound"),
               .summary =
                   i18n::tr(ok ? "notifications.internal.speaker-tuning-done" : settings::speakerImportErrorKey(err)),
               .target = NoticeTarget::SettingsPage{"sound"}}
          );
        });
      };
      m_tuning.read([this, use](const std::optional<settings::SpeakerStatus>& status) {
        if (m_stopped || !status || !status->speakers || !status->windows || !status->basic()) {
          return;
        }
        (void)m_config.setStateBool("sound", "windows_tuning_offered", true);
        const std::uint32_t id = m_notifications.addInternal(
            {.appName = i18n::tr("settings.sound.speaker-sound"),
             .summary = i18n::tr("notifications.internal.speaker-tuning-title"),
             .body = i18n::tr("notifications.internal.speaker-tuning-body"),
             .target = NoticeTarget::SettingsPage{"sound"},
             .buttons =
                 {
                     {"use", i18n::tr("settings.sound.use-tuning"), use},
                     {"later", i18n::tr("notifications.internal.speaker-tuning-later"),
                      NoticeCode([](std::uint32_t, const std::string&) {})},
                 },
             .timeout = 0,
             .persistInHistory = true}
        );
        kLog.info("offered the Windows speaker tuning (notification #{})", id);
      });
    }

    ConfigService& m_config;
    NotificationManager& m_notifications;
    settings::SpeakerTuning& m_tuning;
    Timer m_timer;
    bool m_stopped = false;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<Feature> speaker_offer(ShellServices& services) {
    return std::make_unique<SpeakerOfferFeature>(services);
  }

} // namespace shell_features
