#pragma once

#include "ui/controls/button.h"
#include "ui/palette.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace settings {

  // Every size of the Settings frame (first screen, rows, cards, page) in unscaled design units; layout code
  // multiplies by the ui scale. A restyle edits this header only.
  namespace metrics {
    // The first screen: five columns, 40 apart while the window gives them that, then closer together as long as a
    // name fits beside its symbol, then one list (logical px of window width).
    enum class HomeLayout : std::uint8_t { Columns, NarrowColumns, List };
    inline constexpr float kHomeColumnsBreak = 1040.0F;
    inline constexpr float kHomeListBreak = 960.0F;
    inline constexpr const float& kHomeColumnGap = Tokens::spaceP40;
    inline constexpr const float& kHomeColumnGapNarrow = Tokens::spaceP24;
    inline constexpr const float& kHomeMargin = Tokens::spaceP32;
    inline constexpr float kHomeMaxWidth = 1240.0F;
    inline constexpr float kHomeListMaxWidth = 560.0F;
    inline constexpr float kHomeRowHeight = 62.0F;
    inline constexpr const float& kHomeRowPaddingH = Tokens::spaceP8;
    inline constexpr const float& kHomeTitleGapAbove = Tokens::spaceP20;
    inline constexpr const float& kHomeTitleGapBelow = Tokens::spaceP8;
    // Every page's name beside the page, while the page keeps at least 540 of the window.
    inline constexpr float kSidebarWidth = 320.0F;
    inline constexpr const float& kSidebarPadding = Tokens::spaceP16;
    inline constexpr const float& kSidebarGroupGap = Tokens::spaceP8;
    inline constexpr float kSidebarBreak = 912.0F;
    inline constexpr float kSidebarSearchHeight = 40.0F;
    inline constexpr float kSidebarProfileHeight = 56.0F;
    inline constexpr const float& kSidebarProfileGapAbove = Tokens::spaceP8;
    inline constexpr float kSidebarProfileGapBelow = 6.0F;
    inline constexpr float kSidebarAvatar = 44.0F;
    inline constexpr float kSidebarRowHeight = 34.0F;
    inline constexpr float kSidebarRowPaddingH = 14.0F;
    inline constexpr float kSidebarRowGap = 14.0F;
    inline constexpr float kSidebarRowRadius = 10.0F;
    inline constexpr float kSidebarProfilePaddingH = 10.0F;
    // A group of rows on a page, and the sidebar's user.
    inline constexpr float kGroupRadius = 14.0F;
    inline constexpr const float& kGroupPaddingH = Tokens::spaceP16;
    inline constexpr float kGroupRowHeight = 52.0F;
    inline constexpr float kGroupNameGap = 6.0F;
    inline constexpr const float& kPageGroupGap = Tokens::spaceP24;
    inline constexpr float kSidebarRuleWidth = 0.5F;
    // The battery card: the level large, a tile for each power mode and the figures under the meter.
    inline constexpr float kBatteryLevelSize = 48.0F;
    inline constexpr float kModeTileWidth = 96.0F;
    inline constexpr float kModeTileHeight = 56.0F;
    inline constexpr float kModeRingWidth = 2.0F;
    inline constexpr float kFigureRuleHeight = 40.0F;
    // Narrower than this the modes stand under the level and the figures wrap.
    inline constexpr float kBatteryNarrow = 640.0F;
    // What stands over and under the list of names.
    [[nodiscard]] inline float sidebarChromeHeight() {
      return 2.0F * kSidebarPadding + kSidebarSearchHeight + kSidebarProfileGapAbove + kSidebarProfileHeight
          + kSidebarProfileGapBelow;
    }
    // Below this window width a page's search field is only its symbol.
    inline constexpr float kPageFieldBreak = 560.0F;
    inline constexpr float kPageTitleBarHeight = 60.0F;
    // A row of a list of places beside its content (the keys on Keyboard).
    inline constexpr const float& kNavRowHeight = Tokens::sizeRowCompact;
    // The least height of a sidebar row, in a window too short for all names at their full height.
    inline constexpr const float& kNavRowTight = Tokens::spaceP24;
    inline constexpr const float& kNavRowPaddingH = Tokens::spaceP8;
    inline constexpr const float& kNavRowGap = Tokens::spaceP8;
    inline constexpr float kSearchFieldHeight = 32.0F;
    inline constexpr float kSearchFieldWidth = 360.0F;
    inline constexpr float kPageSearchFieldWidth = 220.0F;
    inline constexpr float kResultTile = 28.0F;
    inline constexpr float kEmptyStateMinHeight = 160.0F;
    inline constexpr const float& kTitleBarHeight = Tokens::sizeRowTwo;
    inline constexpr const float& kPagePadding = Tokens::componentPagePadding;
    inline constexpr float kCardBorderWidth = 0.5F;
    inline constexpr float kCardFillOpacity = 0.4F;
    inline constexpr float kRowSeparatorThickness = 1.0F;
    // A page is one column that follows the window up to kContentMaxWidth, so a row's control stays near its label.
    inline constexpr float kContentMaxWidth = 840.0F;
    [[nodiscard]] inline HomeLayout homeLayoutFor(float windowWidth) {
      return windowWidth >= kHomeColumnsBreak ? HomeLayout::Columns
          : windowWidth >= kHomeListBreak     ? HomeLayout::NarrowColumns
                                              : HomeLayout::List;
    }
    // The first screen's columns together, between the window's margins.
    [[nodiscard]] inline float homeWidthFor(float windowWidth) {
      const float room = std::max(0.0F, windowWidth - 2.0F * kHomeMargin);
      return std::min(room, homeLayoutFor(windowWidth) == HomeLayout::List ? kHomeListMaxWidth : kHomeMaxWidth);
    }
    // A window taller than the first screen gives it air instead of an empty foot: rows first, then the gaps around the
    // pictures, each up to a limit.
    struct HomeAir {
      float row = 0.0F;
      float gap = 0.0F;
    };
    [[nodiscard]] inline HomeAir homeAirFor(float room, float picture, std::size_t rows) {
      const auto count = static_cast<float>(rows);
      const float used = kPagePadding * 2.0F
          + picture
          + kHomeTitleGapAbove
          + Tokens::typeTitle2.line
          + kHomeTitleGapBelow
          + count * kHomeRowHeight;
      const float spare = std::max(0.0F, room - used);
      const float row = std::min(std::floor(spare / count), 20.0F);
      return {.row = row, .gap = std::min(std::floor((spare - row * count) / 3.0F), Tokens::spaceP16)};
    }
    // The width of a page's column in a window this wide, in logical px.
    [[nodiscard]] inline float pageColumnFor(float windowWidth, bool sidebar) {
      const float room = windowWidth - (sidebar ? kSidebarWidth : 0.0F) - 2.0F * kPagePadding;
      return std::clamp(room, 0.0F, kContentMaxWidth);
    }
    // The column the current pages were built for; set by the Settings window before a build.
    inline float& livePageColumn() {
      static float column = kContentMaxWidth;
      return column;
    }
    [[nodiscard]] inline float liveContentWidth() { return livePageColumn(); }
    [[nodiscard]] inline float livePageWidth() { return livePageColumn(); }
    inline constexpr float kRowHeight = 40.0F;
    inline constexpr float kRowHeightTwoLine = 56.0F;
    inline constexpr float kSelectWidth = 192.0F;
    inline constexpr float kPickerTileWidth = 96.0F;
    inline constexpr float kPickerTileHeight = 64.0F;
    inline constexpr float kPickerGap = 8.0F;
    inline constexpr float kThumbHeight = 56.0F;
    inline constexpr float kKeycapHeight = 20.0F;
    inline constexpr float kSwatchSize = 20.0F;
    inline constexpr float kSelectionBadgeSize = 20.0F;
    inline constexpr float kPickerRadius = 12.0F;
  } // namespace metrics

  // The one place that decides how a selected item looks in Settings: the open bar row and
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

  // Colours of the unselected frame parts.
  struct FrameColors {
    ColorSpec tileFill;
    ColorSpec tileGlyph;
    ColorSpec cardFill;
    ColorSpec cardBorder;
    ColorSpec avatarFill;
    ColorSpec avatarInitial;
  };

  // True while the Settings window draws as glass; grouped cards then become glass panes.
  inline bool g_glassWindow = false;
  // True while the page stands in its box: grouped cards are then grey pieces on the box.
  inline bool g_pageBox = false;

  [[nodiscard]] inline FrameColors frameColors() {
    if (g_pageBox) {
      return FrameColors{
          .tileFill = clearColorSpec(),
          .tileGlyph = colorSpecFromRole(ColorRole::Label2),
          .cardFill = colorSpecFromRole(ColorRole::Fill1),
          .cardBorder = clearColorSpec(),
          .avatarFill = colorSpecFromRole(ColorRole::Accent),
          .avatarInitial = colorSpecFromRole(ColorRole::OnAccent),
      };
    }
    if (g_glassWindow) {
      return FrameColors{
          .tileFill = clearColorSpec(),
          .tileGlyph = colorSpecFromRole(ColorRole::Label2),
          // A light lift, not a second veil: the window tint already sets the glass density.
          .cardFill = colorSpecFromRole(ColorRole::Fill2),
          .cardBorder = colorSpecFromRole(ColorRole::LensEdge),
          .avatarFill = colorSpecFromRole(ColorRole::Accent),
          .avatarInitial = colorSpecFromRole(ColorRole::OnAccent),
      };
    }
    return FrameColors{
        .tileFill = clearColorSpec(),
        .tileGlyph = colorSpecFromRole(ColorRole::Label2),
        // The resolved scheme's card (white in light): grouped cards read white on the window plane.
        .cardFill = fixedColorSpec(colorForRole(ColorRole::Card, isResolvedLightTheme() ? PaletteTone::Light : PaletteTone::Dark)),
        .cardBorder = colorSpecFromRole(ColorRole::Stroke),
        .avatarFill = colorSpecFromRole(ColorRole::Accent),
        .avatarInitial = colorSpecFromRole(ColorRole::OnAccent),
    };
  }

  // A button palette that keeps the selected look in every pointer state.
  [[nodiscard]] inline Button::ButtonPalette selectedRowPalette(const ColorSpec& fill, const ColorSpec& label) {
    const Button::ButtonStateColors state{.bg = fill, .border = clearColorSpec(), .label = label};
    return Button::ButtonPalette{.normal = state, .hover = state, .pressed = state, .disabled = state};
  }

  // A row that is clear until the keyboard stands on it: then it wears the sidebar's selection.
  [[nodiscard]] inline Button::ButtonPalette rovingRowPalette() {
    const auto state = [](const ColorSpec& fill) {
      return Button::ButtonStateColors{
          .bg = fill, .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label1)
      };
    };
    return Button::ButtonPalette{
        .normal = state(clearColorSpec()),
        .hover = state(colorSpecFromRole(ColorRole::Fill1)),
        .pressed = state(colorSpecFromRole(ColorRole::Fill2)),
        .disabled = state(clearColorSpec()),
        .keyboard = state(selectionStyle().rowFill),
    };
  }

} // namespace settings
