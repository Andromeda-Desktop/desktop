#include "app/speech_features.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "dbus/session_bus.h"
#include "dock/dock_settings.h"
#include "pipewire/pipewire_service.h"
#include "shell/dock/dock.h"
#include "shell/island/live_activity_island.h"
#include "shell/live_activity.h"
#include "shell/osd/osd_overlay.h"
#include "shell/panel/panel_manager.h"
#include "shell/settings/settings_window.h"

#include <optional>

namespace {

  // Without a session bus it offers nothing.
  class SpeechFeature final : public shell_features::Feature {
  public:
    explicit SpeechFeature(ShellServices& services) : m_services(services) {
      services.offer<SpeechFeatures>([this] { return m_speech.has_value() ? &*m_speech : nullptr; });
    }

    void start() override {
      SessionBus* bus = m_services.find<SessionBus>();
      if (bus == nullptr) {
        return;
      }
      auto& config = m_services.get<ConfigService>();
      auto& activities = m_services.get<LiveActivities>();
      m_speech.emplace(SpeechFeatures::Services{
          .bus = bus->connection(),
          .wayland = m_services.get<ShellWaylandConnection>(),
          .platform = m_services.get<CompositorPlatform>(),
          .config = config,
          .renderContext = m_services.get<RenderContext>(),
          .clipboard = m_services.get<ClipboardService>(),
          .osd = m_services.get<OsdOverlay>(),
          .pipewire = [this] { return m_services.find<PipeWireService>(); },
          .activityChanged = [&activities] { activities.refresh(); },
          .levels = [&island = m_services.get<LiveActivityIsland>()](const auto& levels) { island.setLevels(levels); },
          .dockReserves = [&config, &dock = m_services.get<Dock>()](wl_output* output) {
            const DockSettings& settings = dockSettings(config.config());
            return settings.enabled && settings.position == DockEdge::Bottom
                && settings.hide == shell::ChromeHiding::Never && dock.visibleOn(output);
          },
          .openSettings = [&panels = m_services.get<PanelManager>()](const std::string& page) {
            panels.openSettingsWindow(page, true);
          },
          .modelsChanged = [&settings = m_services.get<SettingsWindow>()] { settings.onModelsChanged(); },
      });
      activities.addOne(LiveRank::Speech, "speech", true, [this] {
        return m_speech.has_value() ? m_speech->activity() : std::nullopt;
      });
      m_speech->onConfigReload();
      config.addReloadCallback(
          // Live captions that could not start are tried again at the next reload.
          [&config](const ConfigChangeSet& change) {
            return change.changed<AccessibilityConfig>() || accessibilitySettings(config.config()).liveCaptions;
          },
          [this] { m_speech->onConfigReload(); }, "speech"
      );
    }

    void registerIpc(IpcService& ipc) override {
      if (m_speech.has_value()) {
        m_speech->registerIpc(ipc);
      }
    }

    bool pointer(const PointerEvent& event) override { return m_speech.has_value() && m_speech->pointer(event); }

    void setLocked(bool locked) override {
      if (m_speech.has_value()) {
        m_speech->setLocked(locked);
      }
    }

    void outputsChanged() override {
      if (m_speech.has_value()) {
        m_speech->onOutputsChanged();
      }
    }

    // Gives lowered volumes back and drops the captions while PipeWire and the renderer live.
    void stop() override { m_speech.reset(); }

  private:
    ShellServices& m_services;
    std::optional<SpeechFeatures> m_speech;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> speech(ShellServices& services) { return std::make_unique<SpeechFeature>(services); }

} // namespace shell_features
