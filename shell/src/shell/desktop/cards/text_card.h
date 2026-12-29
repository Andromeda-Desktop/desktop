#pragma once

#include "shell/desktop/cards/widget_card.h"

#include <string>

namespace desktop_cards {

  struct TextCardOptions {
    std::string title;
    std::string text;
  };

  // The user's own words: a title and a few lines under it.
  class TextCard final : public WidgetCard {
  public:
    TextCard(desktop_widgets::WidgetSize size, TextCardOptions options);

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;

  private:
    TextCardOptions m_options;
    bool m_synced = false;
    Label* m_title = nullptr;
    Label* m_text = nullptr;
  };

} // namespace desktop_cards
