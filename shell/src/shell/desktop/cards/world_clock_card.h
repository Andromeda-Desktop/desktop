#pragma once

#include "shell/desktop/cards/widget_card.h"
#include "shell/desktop/cards/world_clock_model.h"

#include <array>
#include <string>
#include <vector>

class ConfigService;

namespace desktop_cards {

  // Clocks with hands: one place on the small card, three on the medium one.
  class WorldClockCard final : public WidgetCard {
  public:
    static constexpr std::size_t kFaces = 3;

    WorldClockCard(
        desktop_widgets::WidgetSize size, std::array<std::string, kFaces> zones, const ConfigService* config
    );

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    std::array<std::string, kFaces> m_zones;
    const ConfigService* m_config;
    std::vector<WorldClockFace> m_faces;
    std::array<Label*, kFaces> m_names{};
    std::array<Label*, kFaces> m_lines{};
  };

} // namespace desktop_cards
