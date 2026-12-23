#pragma once

#include <cstdint>

#include <algorithm>
#include <cmath>

#include "ui/controls/button.h"
#include "ui/palette.h"

namespace settings {

  // Every size of the Settings frame (sidebar, rows, cards, page) in unscaled design units; layout code
  // multiplies by the ui scale. A restyle edits this header only.
  namespace metrics {
    inline constexpr float kSidebarWidth = 240.0F;
    inline constexpr const float& kSidebarWideWidth = Tokens::componentSidebarWidthWide;
    inline constexpr float kSidebarPaddingV = 8.0F;
    inline constexpr float kSidebarPaddingH = 8.0F;
    inline constexpr float kSidebarGap = 0.0F;
    inline constexpr float kSidebarGroupGap = 16.0F;
    inline constexpr float kSidebarRowHeight = 32.0F;
    inline constexpr float kSidebarRowPaddingH = 8.0F;
    inline constexpr float kSidebarRowGap = 8.0F;
    inline constexpr float kSidebarTile = 16.0F; // rulebook 9.7: symbol 16, g 8, labels at 32
    inline constexpr float kSidebarTileGlyph = 16.0F;
    inline constexpr float kAccountAvatar = 24.0F;
    inline constexpr float kNewBarInputWidth = 120.0F;
    inline constexpr float kSearchFieldHeight = 32.0F;
    inline constexpr float kSearchFieldWidth = 200.0F;
    inline constexpr float kResultTile = 28.0F;
    inline constexpr float kEmptyStateMinHeight = 160.0F;
    inline constexpr float kTitleBarHeight = 40.0F;
    inline constexpr const float& kPagePadding = Tokens::componentPagePadding;
    inline constexpr float kCardBorderWidth = 0.5F;
    inline constexpr float kCardFillOpacity = 0.4F;
    inline constexpr float kRowSeparatorThickness = 1.0F;
    // A page column follows the window up to kContentMaxWidth, so a row's control stays near its label. A window with
    // room for two columns shows two; below that, pages that draw pictures or charts (settingsPageIsWide) grow on to
    // kContentWideMaxWidth.
    inline constexpr const float& kContentMaxWidth = Tokens::componentPageColumnSettings;
    inline constexpr const float& kContentWideMaxWidth = Tokens::componentPageColumnWide;
    inline constexpr const float& kPageColumnGap = Tokens::spaceP24;
    // Responsive sidebar (CLAUDE.md "grow then clamp"): full list, an icon rail under kRailBreak, a back-button stack
    // under kStackBreak (logical px of window width). RailExpanded: the user opened the full list in a rail-wide window.
    enum class SidebarMode : std::uint8_t { Full, RailExpanded, Rail, Stack };
    inline constexpr float kRailBreak = 900.0F;
    inline constexpr float kStackBreak = 600.0F;
    inline constexpr float kRailWidth = kSidebarTile + 2.0F * kSidebarRowPaddingH + 2.0F * kSidebarPaddingH;
    [[nodiscard]] inline SidebarMode sidebarModeFor(float windowWidth) {
      return windowWidth >= kRailBreak ? SidebarMode::Full
          : windowWidth >= kStackBreak ? SidebarMode::Rail
                                       : SidebarMode::Stack;
    }
    // The mode after a resize: the user's RailExpanded holds while the width still gives a rail.
    [[nodiscard]] inline SidebarMode sidebarModeAfterResize(SidebarMode current, float windowWidth) {
      const SidebarMode widthMode = sidebarModeFor(windowWidth);
      return current == SidebarMode::RailExpanded && widthMode == SidebarMode::Rail ? current : widthMode;
    }
    [[nodiscard]] inline bool sidebarShowsLabels(SidebarMode mode) {
      return mode == SidebarMode::Full || mode == SidebarMode::RailExpanded;
    }
    // How the window is divided, in logical px: spare width past the page's largest margin lies outside the sidebar and
    // the page (inset, on each side), so the sidebar always stands beside its page.
    struct PageLayout {
      bool twoColumns = false;
      float inset = 0.0F;
      float sidebar = kSidebarWidth;
      float sidebarRow = kSidebarRowHeight;
      float page = 0.0F;
      float column = 0.0F;
      float paneCentre = 0.0F;
      bool operator==(const PageLayout&) const = default;
    };
    [[nodiscard]] inline PageLayout pageLayoutFor(float windowWidth, float windowHeight, SidebarMode mode, bool widePage) {
      const auto onGrid = [](float width) { return std::floor(width / 8.0F) * 8.0F; };
      const float padding = 2.0F * kPagePadding;
      PageLayout out;
      out.twoColumns = mode == SidebarMode::Full
          && windowWidth >= kSidebarWideWidth + padding + 2.0F * Tokens::componentPageColumnPairMin + kPageColumnGap;
      out.sidebar = out.twoColumns         ? kSidebarWideWidth
          : sidebarShowsLabels(mode)       ? kSidebarWidth
          : mode == SidebarMode::Rail      ? kRailWidth
                                           : 0.0F;
      const float pane = std::max(0.0F, windowWidth - out.sidebar - padding);
      if (out.twoColumns) {
        out.column = onGrid(std::min((pane - kPageColumnGap) * 0.5F, kContentMaxWidth));
        out.page = 2.0F * out.column + kPageColumnGap;
        out.inset = std::max(0.0F, (pane + padding - out.page) * 0.5F - Tokens::componentPageMarginMax);
        out.sidebarRow = windowHeight >= Tokens::componentSidebarTallFrom ? Tokens::componentSidebarRowTall
                                                                          : kSidebarRowHeight;
      } else {
        out.column = onGrid(std::min(pane, widePage ? kContentWideMaxWidth : kContentMaxWidth));
        out.page = out.column;
      }
      out.paneCentre = out.inset + out.sidebar + (windowWidth - 2.0F * out.inset - out.sidebar) * 0.5F;
      return out;
    }
    // The layout the current pages were built for; set by the Settings window before a build.
    inline PageLayout& livePageLayout() {
      static PageLayout layout{.page = kContentMaxWidth, .column = kContentMaxWidth};
      return layout;
    }
    // The width of a card in a page column, and of a card across the whole page.
    [[nodiscard]] inline float liveContentWidth() { return livePageLayout().column; }
    [[nodiscard]] inline float livePageWidth() { return livePageLayout().page; }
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

  // The one place that decides how a selected item looks in Settings: the open sidebar page, the open bar row and
  // a search-result highlight. Switching the selection language is a change to this function only.
  struct SelectionStyle {
    ColorSpec rowFill;
    ColorSpec rowLabel;
    ColorSpec tileFill;
    ColorSpec tileGlyph;
    ColorSpec childFill;
    ColorSpec highlightFill;
  };

  [[nodiscard]] inline SelectionStyle selectionStyle() {
    return SelectionStyle{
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

  [[nodiscard]] inline FrameColors frameColors() {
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

} // namespace settings
