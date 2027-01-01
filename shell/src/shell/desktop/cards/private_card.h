#pragma once

#include "shell/desktop/cards/widget_card.h"

#include <string>

namespace desktop_cards {

  // In place of a widget that may show something private, on a lock screen that the user has not allowed it on: its
  // name, and nothing that it knows.
  class PrivateCard final : public WidgetCard {
  public:
    PrivateCard(desktop_widgets::WidgetSize size, std::string name);

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;

  private:
    std::string m_name;
    bool m_synced = false;
  };

} // namespace desktop_cards
