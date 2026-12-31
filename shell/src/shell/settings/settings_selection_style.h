#pragma once

#include "shell/group_card.h"
#include "tokens/page.h"
#include "tokens/settings.h"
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
    // The list of pages in a window with no sidebar (logical px of window width).
    inline constexpr float kHomeListBreak = 960.0F;
    inline constexpr const float& kHomeMargin = Tokens::spaceP32;
    inline constexpr float kHomeListMaxWidth = 560.0F;
    inline constexpr float kHomeRowHeight = 62.0F;
    inline constexpr const float& kHomeRowPaddingH = Tokens::spaceP8;
    inline constexpr const float& kHomeTitleGapBelow = Tokens::spaceP8;
    // Every page's name beside the page, while the page keeps at least 540 of the window.
    inline constexpr float kSidebarWidth = 320.0F;
    inline constexpr const float& kSidebarPadding = Tokens::spaceP16;
    inline constexpr const float& kSidebarGroupGap = Tokens::spaceP8;
    inline constexpr float kSidebarBreak = 912.0F;
    inline constexpr const float& kSidebarSearchHeight = Tokens::sizeControlL;
    inline constexpr const float& kSidebarProfileHeight = Tokens::sizeRowTwo;
    inline constexpr const float& kSidebarProfileGapAbove = Tokens::spaceP8;
    inline constexpr const float& kSidebarProfileGapBelow = Tokens::componentSettingsSidebarProfileGap;
    inline constexpr float kSidebarAvatar = 44.0F;
    inline constexpr const float& kSidebarRowHeight = Tokens::componentSettingsSidebarRow;
    inline constexpr const float& kSidebarRowPaddingH = Tokens::componentSettingsSidebarRowPadding;
    inline constexpr const float& kSidebarRowGap = Tokens::componentSettingsSidebarRowGap;
    inline constexpr const float& kSidebarRowRadius = Tokens::componentSettingsSidebarRowRadius;
    inline constexpr const float& kSidebarProfilePaddingH = Tokens::componentSettingsSidebarProfilePadding;
    // A group of rows on a page, and the sidebar's user.
    inline constexpr const float& kGroupRadius = Tokens::componentSettingsGroupRadius;
    inline constexpr const float& kGroupPaddingH = Tokens::spaceP16;
    inline constexpr const float& kGroupRowHeight = Tokens::componentSettingsGroupRow;
    inline constexpr const float& kGroupNameGap = Tokens::componentSettingsGroupNameGap;
    inline constexpr const float& kPageGroupGap = Tokens::spaceP24;
    inline constexpr float kSidebarRuleWidth = 0.5F;
    // The battery card: the level large, a tile for each power mode and the figures under the meter.
    inline constexpr const float& kBatteryLevelSize = Tokens::componentSettingsFigure;
    inline constexpr const float& kModeTileWidth = Tokens::componentSettingsTileWidth;
    inline constexpr const float& kModeTileHeight = Tokens::sizeRowTwo;
    inline constexpr const float& kModeRingWidth = Tokens::componentSettingsModeRing;
    inline constexpr const float& kFigureRuleHeight = Tokens::componentSettingsFigureRule;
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
    using group_card::kRowSeparatorThickness;
    inline constexpr float kCardBorderWidth = group_card::kBorderWidth;
    inline constexpr float kCardFillOpacity = 0.4F;
    // A page is one column that follows the window up to kContentMaxWidth, so a row's control stays near its label.
    inline constexpr float kContentMaxWidth = 840.0F;
    // The list of pages, between the window's margins.
    [[nodiscard]] inline float homeWidthFor(float windowWidth) {
      return std::clamp(windowWidth - 2.0F * kHomeMargin, 0.0F, kHomeListMaxWidth);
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

  using group_card::selectedRowPalette;
  using group_card::SelectionStyle;
  using group_card::selectionStyle;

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
    const group_card::Look card = group_card::windowLook(g_glassWindow);
    return FrameColors{
        .tileFill = clearColorSpec(),
        .tileGlyph = colorSpecFromRole(ColorRole::Label2),
        .cardFill = card.fill,
        .cardBorder = card.border,
        .avatarFill = colorSpecFromRole(ColorRole::Accent),
        .avatarInitial = colorSpecFromRole(ColorRole::OnAccent),
    };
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
