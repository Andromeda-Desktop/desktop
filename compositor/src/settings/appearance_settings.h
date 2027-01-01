#pragma once

#include "design_tokens.h"
#include "layout/tab_state.h"
#include "settings/ssd_frame_geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace andromeda {

  // Auto: on for a Free (floating) desktop, off elsewhere. Window rules never use it.
  // Negotiated ("auto" in [appearance.title_bar]): a bar where the app leaves its frame to us. One that never negotiates
  // draws its own, as xdg-decoration expects. On: also where the app never says. The same in every layout.
  enum class TitleBarMode : uint8_t { On, Negotiated, Forced, Off };

  // What a tab bar draws in each slot.
  enum class TabBarLook : uint8_t {
    Titles,
    Indicator,
  };

  // What a tab bar does with more tabs than its max_tabs.
  enum class TabOverflow : uint8_t {
    // Keep the slots at their size and scroll the strip.
    Scroll,
    // Narrow the slots until every tab fits.
    Shrink,
  };

  enum class ColorScheme : uint8_t {
    Dark,
    Light,
  };

  enum class TitleAlign : uint8_t {
    Left,
    Center,
    Right,
  };

  // Every color Andromeda draws, each an independent literal. `background`
  // through `error` are the palette Andromeda's own panels paint with: the
  // diagnostics banner and the quit confirmation.
  struct ColorSettings {
    struct TitleBar {
      // Unset: the scheme's header, label_1 and label_3, so the bar follows light and dark.
      std::optional<std::array<float, 4>> background;
      std::optional<std::array<float, 4>> backgroundUnfocused;
      std::optional<std::array<float, 4>> text;
      std::optional<std::array<float, 4>> textUnfocused;
      std::array<float, 4> close{1.0F, 0.4196078F, 0.4196078F, 1.0F};
      std::array<float, 4> maximize{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> minimize{1.0F, 0.8196078F, 0.4F, 1.0F};
      bool operator==(const TitleBar&) const = default;
    } titleBar;
    std::array<float, 4> background{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
    std::array<float, 4> textPrimary{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
    std::array<float, 4> textMuted{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
    std::array<float, 4> accentPrimary{0.4784314F, 0.6392157F, 1.0F, 1.0F};
    std::array<float, 4> accentSecondary{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
    std::array<float, 4> warning{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
    std::array<float, 4> error{1.0F, 0.4196078F, 0.4196078F, 1.0F};
    // Drop-target preview during a drag. Unset: the accent (insertHintColor).
    std::optional<std::array<float, 4>> insertHint;
    // Fullscreen gaps and the lock screen.
    std::array<float, 4> backdrop{0.0F, 0.0F, 0.0F, 1.0F};
    std::array<float, 4> shadow{0.0F, 0.0F, 0.0F, 0.4980392F};

    struct Border {
      std::array<float, 4> focused{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> unfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
      // No focus variant.
      std::array<float, 4> outer{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
      bool operator==(const Border&) const = default;
    } border;

    struct Overview {
      // Composited over the desktop background by open progress: a 20 % dim (rulebook P18).
      std::array<float, 4> backgroundTint{0.0F, 0.0F, 0.0F, 0.2F};
      // Rounded background behind each workspace; alpha controls opacity.
      std::array<float, 4> workspaceBackground{0.0F, 0.0F, 0.0F, 0.2666667F};
      std::array<float, 4> badge{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      bool operator==(const Overview&) const = default;
    } overview;

    struct TabBar {
      // Every tab that is neither shown nor urgent.
      std::array<float, 4> background{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
      std::array<float, 4> text{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
      // The shown tab of the focused column.
      std::array<float, 4> active{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> activeText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      // The shown tab of any other column.
      std::array<float, 4> activeUnfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
      std::array<float, 4> activeUnfocusedText{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
      // A hidden tab whose window asks for attention.
      std::array<float, 4> urgent{1.0F, 0.4196078F, 0.4196078F, 1.0F};
      std::array<float, 4> urgentText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      bool operator==(const TabBar&) const = default;
    } tabBar;

    bool operator==(const ColorSettings&) const = default;
  };

  struct AppearanceSettings {
    struct TitleBar {
      TitleBarMode mode = TitleBarMode::Negotiated;
      // Board desktop-layouts.html section 5: 40 high (as the Settings title bar), title 13 px semibold.
      int height = 40;
      std::string font = "sans Semi-Bold 9.75";
      TitleBarButtonSide buttonPosition = TitleBarButtonSide::Right;
      TitleBarStyle style = TitleBarStyle::Andromeda;
      int buttonCornerRadius = -1;
      // Read from the title outward: the last one sits at the bar's edge.
      std::vector<TitleBarButton> buttons{TitleBarButton::Minimize, TitleBarButton::Maximize, TitleBarButton::Close};
      bool operator==(const TitleBar&) const = default;
    } titleBar;
    // Off: the active window shows by its full shadow and title bar (macOS, Windows 11), not a coloured ring.
    int borderWidth = 0;
    int outerBorderWidth = 0;
    // A faint scheme-stroke hairline just inside each decorated window, so black windows keep an edge on black.
    bool windowEdge = true;
    int cornerRadius = static_cast<int>(Tokens::componentWindowRadius);
    // The shell's Interface Corners scale, applied before adding a content card's inset.
    double cornerScale = 1.0;
    // The shell's ui_scale (accessibility), set in its runtime layer; compositor chrome sizes and fonts scale by it.
    double uiScale = Tokens::interfaceDefaultScale;
    // The shell's language tag (its loaded catalog, e.g. "de"), set in its runtime layer; empty = English.
    std::string language;
    double dragOpacity = 0.75;
    // Fullscreen windows ignore window rule opacity and draw over the backdrop. When false, a fullscreen window with
    // rule or client transparency shows the desktop instead.
    bool opaqueFullscreen = true;
    struct Blur {
      bool enabled = true;
      bool optimized = true;
      int passes = Tokens::blurPasses;
      int radius = Tokens::blurRadius;
      double saturation = Tokens::blurSaturation;
      bool operator==(const Blur&) const = default;
    } blur;
    struct Shadow {
      bool enabled = true;
      // Window shadows keep the pre-rulebook look until they move to elevation.e4.
      int softness = 48;
      int offsetX = 0;
      int offsetY = 18;
      // On: unfocused windows draw half the shadow, so a focus change visibly swaps two shadows.
      bool dimUnfocused = false;
      bool operator==(const Shadow&) const = default;
    } shadow;
    // The strip a tabbed column draws across one edge.
    struct TabBar {
      // Titles shows each tab's title in its slot; indicator draws the slots alone, as a thin strip.
      TabBarLook style = TabBarLook::Titles;
      TabBarPosition position = TabBarPosition::Top;
      // Thickness: the bar's height on the top or bottom edge, its width on the left or right.
      int height = 24;
      // A Pango font description.
      std::string font = "sans 10";
      // Space a title keeps from either end of its slot.
      int padding = 8;
      // Space between neighbouring slots.
      int tabGap = 2;
      // Space between the bar and its window; -1 follows the layout gap.
      int gap = -1;
      // -1 follows corner_radius.
      int cornerRadius = -1;
      // {title}, {app_id} and {index} are replaced; a window without a title shows its app id instead.
      std::string titleFormat = "{title}";
      TitleAlign titleAlign = TitleAlign::Center;
      // A tabbed column of one window draws no bar and gives up its space.
      bool hideWhenSingle = false;
      // False draws no bar for any tab group the user has not shown one for; the tabs keep working, and take its
      // space.
      bool visible = true;
      // Slots the bar shows at once; 0 shows every tab.
      int maxTabs = 0;
      TabOverflow overflow = TabOverflow::Scroll;
      bool operator==(const TabBar&) const = default;
    } tabBar;
    bool preferNoCsd = true;
    // Live appearance state (docs/architecture-v2.md): the shell, greeter and our apps read it as managed settings.
    ColorScheme scheme = ColorScheme::Dark;
    // Unset: the design-token accent.
    std::optional<std::array<float, 4>> accent;
    // Desktop glass (glass::RoleSettings): 0 each role's clear glass to 1 frosted, 0.5 each role's own blur and bend.
    double glassTint = 0.0;
    double glassBlur = 0.5;
    double glassLens = 0.5;
    // The specular edge of all glass.
    bool edgeReflection = true;
    // 0 no edge light to 1 the brightest.
    double edgeReflectionStrength = 0.5;
    // App window glass, 0 to 1.
    double windowGlassTint = 0.5;
    double windowGlassBlur = 0.4;
    // Replaces glass with solids.
    bool reduceTransparency = false;
    bool increaseContrast = false;
    // Rulebook §4.3: dark planes and tints keep their L* distance from view, and view sits on black.
    bool pureBlack = false;
    bool reduceMotion = false;

    [[nodiscard]] int totalBorderWidth() const { return borderWidth + outerBorderWidth; }
    bool operator==(const AppearanceSettings&) const = default;
  };

  // The color settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const ColorSettings& colorSettings();

  // The appearance settings of the running config. Call it at use: a reload replaces the object.
  [[nodiscard]] const AppearanceSettings& appearanceSettings();

  // Palette order shaders see through andromeda_palette_at: accent_primary, accent_secondary, warning, error.
  [[nodiscard]] inline std::array<std::array<float, 4>, 4> effectPalette(const ColorSettings& colors) {
    return {colors.accentPrimary, colors.accentSecondary, colors.warning, colors.error};
  }

  // A plane or tint token (0xRRGGBBAA) of the light or dark scheme, with pure black applied to dark (rulebook §4.3).
  // Main thread only.
  [[nodiscard]] std::uint32_t schemePlane(std::uint32_t token, bool light);

  [[nodiscard]] inline int windowCornerRadius(const AppearanceSettings& appearance, bool card, double zoom = 1.0) {
    // Only inset cards grow the default frame. Scale the gap with the UI, never with the corner preference.
    const bool standard = appearance.cornerRadius == static_cast<int>(Tokens::componentWindowRadius);
    if (card && standard && appearance.cornerScale > 0.0) {
      const double inner = Tokens::componentWindowCardRadius * appearance.cornerScale;
      return static_cast<int>(std::lround((inner + Tokens::componentWindowCardGap) * appearance.uiScale * zoom));
    }
    return static_cast<int>(std::lround(appearance.cornerRadius * appearance.cornerScale * appearance.uiScale * zoom));
  }

  [[nodiscard]] inline int windowCornerRadius(double zoom = 1.0) {
    return windowCornerRadius(appearanceSettings(), false, zoom);
  }

  // A length of the compositor's own chrome, from the config or a token, at appearance.ui_scale. A length that shows
  // stays at least one pixel.
  [[nodiscard]] inline int scaledChrome(const AppearanceSettings& appearance, double length) {
    const auto scaled = static_cast<int>(std::lround(length * appearance.uiScale));
    return length > 0.0 ? std::max(1, scaled) : scaled;
  }

  [[nodiscard]] inline int scaledChrome(double length) { return scaledChrome(appearanceSettings(), length); }

  // The drop preview's tint: colors.insert_hint, else the accent at half strength.
  [[nodiscard]] inline std::array<float, 4> insertHintColor(const ColorSettings& colors) {
    constexpr float kInsertHintAlpha = 0.5F;
    const auto& accent = colors.accentPrimary;
    return colors.insertHint.value_or(std::array{accent[0], accent[1], accent[2], kInsertHintAlpha});
  }

  // The space between a tab bar and its window; the layout's own gap unless the config sets one.
  [[nodiscard]] inline int tabBarGap(const AppearanceSettings& appearance, int layoutGap) {
    return appearance.tabBar.gap < 0 ? layoutGap : scaledChrome(appearance, appearance.tabBar.gap);
  }

  // The spaces that keep `gap` clear outside the borders, which draw outside the surface: between two tiles, and from a
  // tile to the edge of the usable area.
  [[nodiscard]] inline int layoutTotalGap(const AppearanceSettings& appearance, int gap) {
    return gap + 2 * appearance.totalBorderWidth();
  }
  [[nodiscard]] inline int layoutEdgePad(const AppearanceSettings& appearance, int gap) {
    return gap + appearance.totalBorderWidth();
  }

  // The height of a title bar that shows.
  [[nodiscard]] inline int windowTitleBarHeight() { return scaledChrome(appearanceSettings().titleBar.height); }

  // A design-token radius at appearance.corner_scale, times `factor` (a zoom or a progress).
  [[nodiscard]] inline int scaledRadius(float token, double factor = 1.0) {
    return static_cast<int>(std::lround(token * appearanceSettings().cornerScale * factor));
  }

} // namespace andromeda
