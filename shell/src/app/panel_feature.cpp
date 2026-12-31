#include "app/panel_feature.h"

#include "shell/panel/panel_manager.h"

#include <utility>

namespace {

  class PanelFeature final : public shell_features::Feature {
  public:
    PanelFeature(std::string id, std::function<std::unique_ptr<Panel>()> make)
        : m_id(std::move(id)), m_make(std::move(make)) {}

    void registerPanels(PanelManager& panels) override { panels.registerPanel(m_id, m_make); }

  private:
    std::string m_id;
    std::function<std::unique_ptr<Panel>()> m_make;
  };

} // namespace

std::unique_ptr<shell_features::Feature> panelFeature(std::string id, std::function<std::unique_ptr<Panel>()> make) {
  return std::make_unique<PanelFeature>(std::move(id), std::move(make));
}
