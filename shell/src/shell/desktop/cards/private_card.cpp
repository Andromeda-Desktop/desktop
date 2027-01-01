#include "shell/desktop/cards/private_card.h"

#include "i18n/i18n.h"

#include <utility>

namespace desktop_cards {

  PrivateCard::PrivateCard(desktop_widgets::WidgetSize size, std::string name)
      : WidgetCard(size), m_name(std::move(name)) {}

  void PrivateCard::build(Node& /*content*/) {}

  bool PrivateCard::sync() { return !std::exchange(m_synced, true); }

  void PrivateCard::present(Renderer& renderer) {
    showNotice(
        renderer,
        {.symbol = "lock",
         // The small card has two lines for its title and none under it.
         .title = size() == desktop_widgets::WidgetSize::Small
             ? i18n::tr("desktop-widgets.cards.private.unlock-name", "name", m_name)
             : i18n::tr("desktop-widgets.cards.private.unlock"),
         .line = m_name,
         .button = {}},
        {}
    );
  }

} // namespace desktop_cards
