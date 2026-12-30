#pragma once

#include "shell/calendar/calendar_page.h"
#include "shell/panel/panel.h"
#include "tokens/calendar.h"

#include <optional>

// Concept C calendar (proto overlays.js renderCal): the month card, today's events and the timers as glass pieces in a 320
// column under the island; the clock and the island's date open it.
class CalendarPanel final : public Panel {
public:
  CalendarPanel(ConfigService* config, CalendarService* calendar, CompositorPlatform* platform, CountdownService* timers)
      : m_page(config, calendar, nullptr, platform, CalendarPage::Layout::Pieces, timers) {}

  void create() override;
  [[nodiscard]] OutputPolicy outputPolicy() const override { return OutputPolicy::FollowTrigger; }
  void beforeOutputRetarget() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override {
    return m_page.handleKey(sym, modifiers, pressed, preedit);
  }

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override { return scaled(4096.0F); }
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] bool padsContent() const noexcept override { return false; }
  [[nodiscard]] bool usesGlassPieces() const override { return true; }
  [[nodiscard]] glass::Role glassRole() const override { return glass::Role::Module; }
  // proto: the pieces grow out of their source (M.grow); a source without an output rect pours them from above.
  [[nodiscard]] PiecePour piecePour() const override { return {.xShare = 0.0F, .yShare = Tokens::componentCalendarPourYShare, .motion = PourMotion::Grow}; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override {
    return m_page.measureHeight(renderer, contentWidth);
  }
  [[nodiscard]] std::string panelScreenPosition() const override { return "auto"; }

protected:
  void doLayout(Renderer& renderer, float width, float height) override { m_page.layout(renderer, width, height); }
  void doUpdate(Renderer& renderer) override { m_page.update(renderer); }

private:
  CalendarPage m_page;
  std::optional<CalendarPage::Navigation> m_navigationAtRetarget;
};
