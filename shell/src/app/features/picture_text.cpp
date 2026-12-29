#include "app/picture_text_features.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "app/speech_features.h"
#include "capture/screenshot_service.h"
#include "dbus/picture_text/dbus_picture_text_client.h"
#include "dbus/session_bus.h"
#include "shell/live_activity.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_window.h"

#include <optional>

namespace {

  // Without a session bus it offers nothing.
  class PictureTextFeature final : public shell_features::Feature {
  public:
    explicit PictureTextFeature(ShellServices& services) : m_services(services) {
      services.offer<PictureTextFeatures>([this] { return m_text.has_value() ? &*m_text : nullptr; });
    }

    void start() override {
      SessionBus* bus = m_services.find<SessionBus>();
      if (bus == nullptr) {
        return;
      }
      auto& activities = m_services.get<LiveActivities>();
      std::function<void(const std::string&)> readAloud;
      if (SpeechFeatures* speech = m_services.find<SpeechFeatures>(); speech != nullptr) {
        readAloud = [speech](const std::string& text) { speech->readAloud(text); };
      }
      m_text.emplace(
          std::make_unique<picture_text::DbusClient>(bus->connection()),
          PictureTextFeatures::Services{
              .clipboard = m_services.get<ClipboardService>(),
              .readAloud = std::move(readAloud),
              .openSettings = [&panels = m_services.get<PanelManager>()] {
                panels.openSettingsWindow("text-in-pictures", true);
              },
              .activityChanged = [&activities] { activities.refresh(); },
              .modelsChanged = [&settings = m_services.get<SettingsWindow>()] { settings.onModelsChanged(); },
          }
      );
      activities.addOne(LiveRank::CopiedText, "picture-text", true, [this] {
        return m_text.has_value() ? m_text->notice() : std::nullopt;
      });
      activities.addOne(LiveRank::TextDownload, "picture-text-download", false, [this] {
        return m_text.has_value() ? m_text->download() : std::nullopt;
      });
      m_services.get<ScreenshotService>().setTextReader(m_text->client(), [this](PictureTextRead read) {
        m_text->copyTextResult(std::move(read));
      });
    }

    void stop() override { m_text.reset(); }

  private:
    ShellServices& m_services;
    std::optional<PictureTextFeatures> m_text;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> picture_text(ShellServices& services) {
    return std::make_unique<PictureTextFeature>(services);
  }

} // namespace shell_features
