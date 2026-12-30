#pragma once

#include "shell/desktop/cards/widget_card.h"

#include <string>

class Box;

namespace desktop_cards {

  struct ButtonCardOptions {
    std::string glyph;
    std::string label;
    // Run by the user's shell.
    std::string command;
  };

  // A button of the user's own: a circle on the smallest size, else its symbol over or beside its name.
  class ButtonCard final : public WidgetCard {
  public:
    ButtonCard(desktop_widgets::WidgetSize size, ButtonCardOptions options);

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] float cornerRadius() const override;

  private:
    ButtonCardOptions m_options;
    bool m_synced = false;
    Box* m_disc = nullptr;
    Glyph* m_symbol = nullptr;
    Label* m_label = nullptr;
  };

} // namespace desktop_cards
