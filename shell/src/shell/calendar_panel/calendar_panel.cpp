#include "shell/calendar_panel/calendar_panel.h"

#include "ui/controls/flex.h"
#include "ui/style.h"

#include <utility>

float CalendarPanel::preferredWidth() const { return scaled(Tokens::componentCalendarWidth); }

void CalendarPanel::create() {
  m_page.setContentScale(contentScale());
  m_page.setPanelCardOpacity(panelCardOpacity());
  setRoot(m_page.create());
  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }
}

void CalendarPanel::beforeOutputRetarget() { m_navigationAtRetarget = m_page.navigation(); }

void CalendarPanel::onOpen(std::string_view /*context*/) {
  const auto navigation = std::exchange(m_navigationAtRetarget, std::nullopt);
  m_page.setActive(true);
  if (continuingPage() && navigation.has_value()) {
    m_page.restoreNavigation(*navigation);
  }
}

void CalendarPanel::onClose() {
  m_page.setActive(false);
  m_page.onClose();
}
