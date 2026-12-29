#pragma once

#include "shell/desktop/cards/quick_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <memory>
#include <string>

class ConfigService;
class Shortcut;

namespace desktop_cards {

  // One Quick Settings button on the desktop: a 72 circle.
  class QuickCard final : public WidgetCard {
  public:
    // `shortcut` is null for an id that names no button, or one whose feature is turned off.
    QuickCard(std::string action, std::unique_ptr<Shortcut> shortcut, const ConfigService* config);
    ~QuickCard() override;

    [[nodiscard]] std::optional<MenuAction> menuAction() override;

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] float cornerRadius() const override;

  private:
    [[nodiscard]] std::string name() const;
    void press();

    std::string m_action;
    std::unique_ptr<Shortcut> m_shortcut;
    const ConfigService* m_config = nullptr;
    QuickFace m_face;
    bool m_synced = false;
    Box* m_fill = nullptr;
    Glyph* m_symbol = nullptr;
  };

} // namespace desktop_cards
