#pragma once

#include "dbus/upower/upower_service.h"
#include "shell/desktop/cards/battery_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class ConfigService;
class Glyph;
class Label;
class LinkPhoneState;

namespace desktop_cards {

  // The "Batteries" card: the computer with its day curve or its bar, then the devices that report a battery.
  class BatteryCard : public WidgetCard {
  public:
    struct Services {
      UPowerService* upower = nullptr;
      // The connected phone, which reports its battery through Link.
      const LinkPhoneState* link = nullptr;
      const ConfigService* config = nullptr;
    };

    BatteryCard(desktop_widgets::WidgetSize size, Services services);

  protected:
    void build(Node& parent) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;

  private:
    struct RowNodes {
      Glyph* symbol = nullptr;
      Label* name = nullptr;
      Glyph* bolt = nullptr;
      Box* track = nullptr;
      Box* fill = nullptr;
      Label* percent = nullptr;
    };

    // How one device row is laid out, in units.
    struct RowPlace {
      float symbol = 16.0F;
      float symbolX = 16.0F;
      float y = 0.0F;
      float nameX = 40.0F;
      float right = 144.0F;
      float barX = 16.0F;
      float barY = 0.0F;
      float barWidth = 128.0F;
      float bar = 2.0F;
    };

    [[nodiscard]] BatteryInput facts() const;
    void fetchHistory();
    void updateGround();
    void presentComputer(Renderer& renderer);
    void presentRows(Renderer& renderer);
    void presentRow(Renderer& renderer, RowNodes& nodes, const BatteryRow& row, const RowPlace& place);
    void presentBar(Box& track, Box& fill, float x, float y, float width, float height, float level, bool low);

    Services m_services;
    std::vector<UPowerHistoryPoint> m_history;
    std::optional<std::chrono::system_clock::time_point> m_historyAt;
    // What the history was last asked for.
    std::string m_historyKey;
    std::shared_ptr<void> m_alive = std::make_shared<int>(0);

    BatteryCardData m_card;
    bool m_synced = false;
    BatteryCurve m_painted;
    float m_paintedHeight = 0.0F;

    // Everything but the notice.
    Node* m_content = nullptr;
    Label* m_caption = nullptr;
    Glyph* m_bolt = nullptr;
    Label* m_percent = nullptr;
    Label* m_time = nullptr;
    Label* m_until = nullptr;
    Box* m_track = nullptr;
    Box* m_fill = nullptr;
    Box* m_rule = nullptr;
    std::array<Label*, 4> m_hours{};
    // The computer's row on the small card, then the devices.
    std::array<RowNodes, 8> m_rows{};
    Label* m_more = nullptr;
  };

} // namespace desktop_cards
