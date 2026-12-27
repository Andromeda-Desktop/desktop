#pragma once

#include "render/core/color.h"
#include "shell/desktop/cards/focus_card_model.h"
#include "shell/desktop/cards/widget_card.h"

#include <array>
#include <chrono>
#include <memory>
#include <optional>

class Box;
class Image;
class Label;

namespace desktop_cards {

  // The Focus timer's round card: 60 ticks, the time and play or pause. The whole card is the button; a paused
  // timer also has Reset.
  class FocusCard : public WidgetCard {
  public:
    FocusCard(FocusTimer& timer, std::chrono::seconds length);
    ~FocusCard() override;

  protected:
    void build(Node& content) override;
    bool sync() override;
    void present(Renderer& renderer) override;
    [[nodiscard]] std::optional<std::chrono::milliseconds> nextChange() const override;
    [[nodiscard]] float cornerRadius() const override;

  private:
    void presentTicks();
    void presentGlow(Renderer& renderer);
    void presentSymbol(Renderer& renderer);
    // The amber that can lie behind a line of `size` text whose line box of `line` units starts at `y`.
    [[nodiscard]] Color glowUnder(const Label& text, float size, float y, float line) const;

    FocusTimer& m_timer;
    std::chrono::seconds m_length;
    Signal<>::ScopedConnection m_changed;

    FocusCardData m_card;
    bool m_synced = false;

    Image* m_glow = nullptr;
    std::array<Box*, kFocusTicks> m_ticks{};
    Label* m_time = nullptr;
    Label* m_word = nullptr;
    Image* m_symbol = nullptr;
    std::unique_ptr<Button> m_reset;
    Label* m_resetText = nullptr;

    // What the glow and the symbol were painted for.
    int m_glowTick = 0;
    std::optional<MediaGlyph> m_glyph;
    float m_glyphScale = 0.0F;
  };

} // namespace desktop_cards
