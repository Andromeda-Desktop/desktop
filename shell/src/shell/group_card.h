#pragma once

#include "ui/controls/button.h"
#include "ui/palette.h"

#include <string_view>

class Flex;

// The cards of rows in a window (Settings, Activity) and how a selected row looks.
namespace group_card {

  inline constexpr float kBorderWidth = 0.5F;
  inline constexpr float kRowSeparatorThickness = 1.0F;

  struct Look {
    ColorSpec fill;
    ColorSpec border;
  };

  // A card in a window that draws as glass, or in a plain one.
  [[nodiscard]] inline Look windowLook(bool glass) {
    if (glass) {
      // A light lift, not a second veil: the window tint already sets the glass density.
      return Look{.fill = colorSpecFromRole(ColorRole::Fill2), .border = colorSpecFromRole(ColorRole::LensEdge)};
    }
    // The resolved scheme's card (white in light): grouped cards read white on the window plane.
    return Look{
        .fill = fixedColorSpec(colorForRole(ColorRole::Card, isResolvedLightTheme() ? PaletteTone::Light : PaletteTone::Dark)),
        .border = colorSpecFromRole(ColorRole::Stroke),
    };
  }

  // A caption above a card; the returned body takes the rows. Empty caption: card only.
  [[nodiscard]] Flex* add(Flex& parent, std::string_view caption, const Look& look, float scale);
  // Hairline between the shown rows of a card body.
  void addRowSeparators(Flex& body, float scale);

  // The one place that decides how a selected item looks: the open bar row and
  // a search-result highlight. Switching the selection language is a change to this function only.
  struct SelectionStyle {
    ColorSpec navFill;
    ColorSpec rowFill;
    ColorSpec rowLabel;
    ColorSpec tileFill;
    ColorSpec tileGlyph;
    ColorSpec childFill;
    ColorSpec highlightFill;
  };

  [[nodiscard]] inline SelectionStyle selectionStyle() {
    return SelectionStyle{
        .navFill = colorSpecFromRole(ColorRole::Fill3),
        .rowFill = colorSpecFromRole(ColorRole::Accent, isResolvedLightTheme() ? 0.32F : 0.24F),
        .rowLabel = colorSpecFromRole(ColorRole::Label1),
        .tileFill = clearColorSpec(),
        .tileGlyph = colorSpecFromRole(ColorRole::Label1),
        .childFill = colorSpecFromRole(ColorRole::Fill3),
        .highlightFill = colorSpecFromRole(ColorRole::Accent, 0.14F),
    };
  }

  // A button palette that keeps the selected look in every pointer state.
  [[nodiscard]] inline Button::ButtonPalette selectedRowPalette(const ColorSpec& fill, const ColorSpec& label) {
    const Button::ButtonStateColors state{.bg = fill, .border = clearColorSpec(), .label = label};
    return Button::ButtonPalette{.normal = state, .hover = state, .pressed = state, .disabled = state};
  }

} // namespace group_card
