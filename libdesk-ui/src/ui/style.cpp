#include "ui/style.h"

#include "design_tokens.h"
#include "render/scene/node.h"
#include "ui/controls/ink_shadow.h"
#include "ui/palette.h"

#include <algorithm>
#include <cmath>

namespace {

  float g_cornerRadiusScale = 1.0F;
  bool g_buttonBordersEnabled = true;
  bool g_inputBordersEnabled = true;
  bool g_popupBordersEnabled = true;
  bool g_rtl = false;
  bool g_popupShadowsEnabled = true;
  bool g_cardBordersEnabled = true;
  bool g_closeButtonsEnabled = true;
  bool g_windowButtonsLeft = false;
  glass::Settings g_glass;
  bool g_compositorBlur = false;

} // namespace

namespace Style {

  float cornerRadiusScale() noexcept { return g_cornerRadiusScale; }

  void setCornerRadiusScale(float scale) noexcept { g_cornerRadiusScale = std::clamp(scale, 0.0F, 2.0F); }

  bool buttonBordersEnabled() noexcept { return g_buttonBordersEnabled; }

  void setButtonBordersEnabled(bool enabled) {
    if (g_buttonBordersEnabled == enabled) {
      return;
    }
    g_buttonBordersEnabled = enabled;
    buttonBordersChanged().emit();
  }

  Signal<>& buttonBordersChanged() {
    static Signal<> signal;
    return signal;
  }

  bool inputBordersEnabled() noexcept { return g_inputBordersEnabled; }

  void setInputBordersEnabled(bool enabled) {
    if (g_inputBordersEnabled == enabled) {
      return;
    }
    g_inputBordersEnabled = enabled;
    inputBordersChanged().emit();
  }

  Signal<>& inputBordersChanged() {
    static Signal<> signal;
    return signal;
  }

  bool popupBordersEnabled() noexcept { return g_popupBordersEnabled; }
  void setPopupBordersEnabled(bool enabled) { g_popupBordersEnabled = enabled; }

  bool rtl() noexcept { return g_rtl; }
  void setRtl(bool rtl) noexcept { g_rtl = rtl; }
  bool cardBordersEnabled() noexcept { return g_cardBordersEnabled; }
  void setCardBordersEnabled(bool enabled) { g_cardBordersEnabled = enabled; }

  bool popupShadowsEnabled() noexcept { return g_popupShadowsEnabled; }
  void setPopupShadowsEnabled(bool enabled) { g_popupShadowsEnabled = enabled; }

  void setGlass(const glass::Settings& settings, bool compositorBlur) {
    const bool changed = settings != g_glass || compositorBlur != g_compositorBlur;
    g_glass = settings;
    g_compositorBlur = compositorBlur;
    if (changed) {
      glassChanged().emit();
    }
  }

  Signal<>& glassChanged() {
    static Signal<> signal;
    return signal;
  }

  bool compositorDrawsTint() noexcept { return g_compositorBlur && !g_glass.reduceTransparency; }

  float glassTransmitted(float luminance) noexcept {
    const auto curve = glass::transmission(g_glass.liquidTint);
    return luminance * (curve.a - curve.b * luminance);
  }

  float glassInkOpacity(float strength) noexcept {
    const float lit = glassTransmitted(strength);
    const float knee = Tokens::blurInkCeiling - Tokens::blurInkKnee;
    const float t = std::clamp((lit - knee) / Tokens::blurInkKnee, 0.0F, 1.0F);
    return std::lerp(glass::kHaloOpacity[0], glass::kHaloOpacity[1], t * t * (3.0F - 2.0F * t));
  }

  bool reduceTransparency() noexcept { return g_glass.reduceTransparency; }

  glass::Material glassMaterial(glass::Kind kind) noexcept { return glassMaterial(kind, glassTone(kind)); }

  namespace {
    bool lightTone(PaletteTone tone) noexcept {
      return tone == PaletteTone::Light || (isLightPalette() && tone == PaletteTone::Scheme);
    }
  } // namespace

  glass::Material glassMaterial(glass::Kind kind, PaletteTone tone) noexcept {
    return glass::material(kind, g_glass, lightTone(tone));
  }

  glass::Material islandGlass() noexcept { return glassMaterial(glass::Kind::Shape); }
  glass::Material islandGlassUntinted() noexcept {
    glass::Material material = islandGlass();
    material.tint = 0.0F;
    return material;
  }

  glass::Material contentGlass() noexcept { return glassMaterial(glass::Kind::Sheet); }

  glass::Material popoverMaterial() noexcept {
    return glass::popover(g_glass, lightTone(glassTone(glass::Kind::Shape)));
  }

  ColorSpec windowGlassFill(std::optional<float> alpha) noexcept {
    const glass::Material material = glass::windowMaterial(g_glass, isLightPalette());
    return colorSpecFromRole(panelMaterialRole(), alpha.value_or(material.tint));
  }

  float glassTint(glass::Kind kind, float opacity) noexcept {
    const bool light = isLightPalette() && glassTone(kind) == PaletteTone::Scheme;
    return glass::tintFor(glassMaterial(kind), kind, light, opacity);
  }

  bool closeButtonsEnabled() noexcept { return g_closeButtonsEnabled; }
  void setCloseButtonsEnabled(bool enabled) { g_closeButtonsEnabled = enabled; }

  bool windowButtonsLeft() noexcept { return g_windowButtonsLeft; }
  void setWindowButtonsLeft(bool left) noexcept { g_windowButtonsLeft = left; }

  bool buttonLayoutLeft(std::string_view layout) noexcept {
    const std::string_view left = layout.substr(0, layout.find(':'));
    return layout.find(':') != std::string_view::npos && left.find("close") != std::string_view::npos;
  }

  float scaledRadius(float radius, float localScale) noexcept { return radius * localScale * g_cornerRadiusScale; }

  float pillRadius(float width, float height) noexcept {
    return std::max(0.0F, std::min(width, height)) * 0.5F * std::min(1.0F, g_cornerRadiusScale);
  }

  float scaledRadiusSm(float localScale) noexcept { return scaledRadius(Tokens::radiusR8, localScale); }

  float scaledRadiusMd(float localScale) noexcept { return scaledRadius(Tokens::radiusR8, localScale); }

  float scaledRadiusLg(float localScale) noexcept { return scaledRadius(Tokens::radiusR12, localScale); }

  float scaledRadiusXl(float localScale) noexcept { return scaledRadius(Tokens::radiusR20, localScale); }

  float scaledMenuRadius(float localScale) noexcept { return scaledRadius(Tokens::componentMenuRadius, localScale); }

} // namespace Style
