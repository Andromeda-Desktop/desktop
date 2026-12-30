#pragma once

#include "shell/desktop/cards/system_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <array>
#include <string>

class Box;
class Label;
class SystemMonitorService;

namespace desktop_cards {

  // The "System" card: processor, memory and disk as rows, as dials, or as dials over the last minutes.
  class SystemCard final : public WidgetCard {
  public:
    SystemCard(desktop_widgets::WidgetSize size, SystemMonitorService& monitor);
    ~SystemCard() override;

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;
    void onShownChanged(bool shown) override;

  private:
    struct MeterNodes {
      Label* name = nullptr;
      Label* value = nullptr;
      Label* detail = nullptr;
      // The small card's bar; the dials are painted.
      Box* track = nullptr;
      Box* fill = nullptr;
    };

    [[nodiscard]] SystemInput facts() const;
    // Readings are taken only while the card is shown.
    void hold(bool on);

    SystemMonitorService& m_monitor;
    std::string m_disk;
    bool m_held = false;
    SystemCardData m_card;
    bool m_synced = false;
    std::array<MeterNodes, 3> m_meters{};
    Label* m_graphName = nullptr;
    Label* m_graphOther = nullptr;
    Label* m_down = nullptr;
    Label* m_up = nullptr;
  };

} // namespace desktop_cards
