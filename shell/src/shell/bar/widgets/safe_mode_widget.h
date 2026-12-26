#pragma once

#include "shell/bar/widget.h"

class Box;
class Glyph;
class InputArea;
class Label;

// The mark of safe mode (app/safe_mode.h): it stays in the bar until the user leaves, and a press opens the card.
class SafeModeWidget final : public Widget {
public:
  // Pill: an island of its own. Capsule: a smaller one with a soft fill in a menu bar. Place: a cell of the taskbar.
  enum class Form : std::uint8_t { Pill, Capsule, Place };

  // `compact`: the symbol alone, where the words would run into the clock.
  SafeModeWidget(Form form, bool compact) : m_form(form), m_compact(compact) {}

  void create() override;
  [[nodiscard]] bool isWholeIsland() const noexcept override { return m_form == Form::Pill; }
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  [[nodiscard]] const Node* panelSource(std::string_view panelId) const override;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void setHovered(bool hovered);

  Form m_form;
  bool m_compact;
  InputArea* m_area = nullptr;
  Box* m_plate = nullptr;
  Box* m_wash = nullptr;
  Glyph* m_glyph = nullptr;
  Label* m_label = nullptr;
  float m_washShown = 0.0F;
};
