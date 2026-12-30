#include "shell/shelf/shelf.h"

#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "capture/screenshot_settings.h"
#include "config/config_service.h"
#include "dbus/session_bus.h"
#include "render/render_context.h"
#include "shelf/shelf_settings.h"
#include "shell/bar/bar.h"
#include "shell/dock/dock.h"
#include "shell/osd/toast_overlay.h"
#include "shell/panel/panel_manager.h"
#include "shell/shelf/shelf_panel.h"

namespace {

  shelf::DockHooks dockHooks(Dock& dock) {
    return {
        .setShelf = [&dock](shelf::Store* store, std::function<void()> changed) {
          dock.setShelf(store, std::move(changed));
        },
        .shelfChanged = [&dock] { dock.shelfChanged(); },
        .visibleOn = [&dock](wl_output* output) { return dock.visibleOn(output); },
    };
  }

  class ShelfFeature final : public shell_features::Feature {
  public:
    explicit ShelfFeature(ShellServices& services)
        : m_services(services),
          m_shelf(
              services.get<ShellWaylandConnection>(), services.get<ConfigService>(), services.get<RenderContext>(),
              dockHooks(services.get<Dock>()), services.get<ToastOverlay>()
          ) {
      services.offer(m_shelf.store());
    }

    void registerPanels(PanelManager& panels) override {
      panels.registerPanel("shelf", [this] {
        auto panel = std::make_unique<shelf::ShelfPanel>(
            m_shelf, m_services.get<ShellWaylandConnection>(), m_services.get<ThumbnailService>(),
            m_services.find<SessionBus>(), m_services.get<DirectoryWatcher>(),
            [&config = m_services.get<ConfigService>()] { return screenshotSettings(config.config()).directory; },
            [&config = m_services.get<ConfigService>()] {
              return shelfSettings(config.config()).design == ShelfDesign::Glass;
            }
        );
        m_panel = panel.get();
        return panel;
      });
    }

    void start() override {
      m_shelf.setChangedCallback([&bar = m_services.get<Bar>()] { bar.refresh(); });
      m_shelf.start(m_services.get<DirectoryWatcher>());
    }

    bool pointer(const PointerEvent& event) override { return m_shelf.pointer(event); }
    void setLocked(bool locked) override { m_shelf.lock(locked); }
    void stop() override { m_shelf.stop(); }

    void addPollSources(std::vector<PollSource*>& sources) override {
      if (m_panel != nullptr) {
        sources.push_back(&m_panel->indexPollSource());
      }
    }

  private:
    ShellServices& m_services;
    shelf::Shelf m_shelf;
    shelf::ShelfPanel* m_panel = nullptr; // the panel manager owns it; null until first opened
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> shelf(ShellServices& services) { return std::make_unique<ShelfFeature>(services); }

} // namespace shell_features
