#pragma once

#include "core/input/cursor_shape.h"
#include "core/signal.h"
#include "render/core/color.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"

#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

class Glyph;
class HoverFade;
class InputArea;
class Label;

enum class ButtonContentAlign : std::uint8_t {
  Center,
  Start,
  End,
};

enum class ButtonVariant : std::uint8_t {
  Default,
  Primary,
  Secondary,
  Destructive,
  Outline,
  Ghost,
  Tab,
  TabActive,
  Tonal, // fill-3, no border: an off round icon (docs/design-system.md)
  Good,  // success fill: answer a call
};

class Button : public Flex {
public:
  struct ButtonStateColors {
    ColorSpec bg;
    ColorSpec border;
    ColorSpec label;
    // Mixed into bg: white above 0, black below (an accent has no fill step above it).
    float wash = 0.0F;
  };

  struct ButtonPalette {
    float borderWidth = 0.0F;
    ButtonStateColors normal;
    ButtonStateColors hover;
    ButtonStateColors pressed;
    ButtonStateColors disabled;
    std::optional<ButtonStateColors> selected;
    // The row of a list the keyboard stands on; empty: the accent, which a
    // row's own children don't follow.
    std::optional<ButtonStateColors> keyboard = std::nullopt;
  };

  Button();
  ~Button() override;

  void setText(std::string_view text);
  void setGlyph(std::string_view name);
  // The glyph goes after the label (a menu chevron) instead of before it.
  void setGlyphTrailing(bool trailing);
  void setFontSize(float size);
  void setGlyphSize(float size);
  // The glyph's colour while enabled; without one it takes the label colour.
  void setGlyphColor(ColorSpec color);
  // Pin the button to an exact height (e.g. Style::controlHeight) instead of the content-derived
  // default, so it can sit on the same size tier as the Select/Input controls beside it.
  void setControlHeight(float height);
  void setEnabled(bool enabled);
  void setSelected(bool selected);
  void setContentAlign(ButtonContentAlign align);
  void setVariant(ButtonVariant variant);
  void setCustomPalette(ButtonPalette customPalette);
  void setSurfaceOpacity(float opacity);
  void setOnClick(std::function<void()> callback);
  void setOnRightClick(std::function<void()> callback);
  void setOnRightClickWithPointer(
      std::function<void(float sceneX, float sceneY, std::uint32_t serial, std::uint32_t time)> callback
  );
  void setOnMiddleClick(std::function<void()> callback);
  void setOnPress(std::function<void(float localX, float localY, bool pressed)> callback);
  void setOnMotion(std::function<void()> callback);
  void setOnPointerMotion(std::function<void(float localX, float localY)> callback);
  void setOnEnter(std::function<void()> callback);
  void setOnLeave(std::function<void()> callback);
  void setHoverSuppressed(bool suppressed);
  // Runs when the button gains or loses input focus, with the new state.
  void setOnFocusChange(std::function<void(bool focused)> callback) { m_onFocusChange = std::move(callback); }
  // Hover and pressed keep the label color but draw no background or border: the owner shows the state itself.
  void setStateFillless(bool fillless);
  // Runs with the hover state 0..1 as it fades, for an owner that shows it on more than the button (a row's cell).
  void setOnHoverFade(std::function<void(float)> callback);
  // Mixes the background 8 % * amount toward the label color; the owner drives amount 0..1 (a card hover).
  void setHoverMix(float amount);
  void setHoveredVisual(bool hovered);
  void setPressedVisual(bool pressed);
  void setCursorShape(CursorShape shape);
  void setBadge(std::string_view text);
  void setBadgeFontSize(float size);
  // Thumbnail selection (rulebook 9.7): a 2 px label_1 ring on the edge and an accent circle 20 with a white
  // check 12 at inset 8 from the top end corner, both above the content.
  void setCheckBadge(bool shown, float scale, float radius, bool badge = true,
                     const ColorSpec& ring = colorSpecFromRole(ColorRole::Label1));
  void setTooltip(std::string_view text);

  void setTabStop(bool tabStop);
  void setKeyboardFocusHint(bool hint);
  // The focus ring sits on the button's edge, not 2 px out: for buttons inside a scroller that clips at their edge.
  void setFocusRingInset(bool inset) { m_focusRingInset = inset; }

  // Call after layout() to sync InputArea bounds
  void updateInputArea();

  [[nodiscard]] Label* label() const noexcept { return m_label; }
  [[nodiscard]] Glyph* glyph() const noexcept { return m_glyph; }
  [[nodiscard]] InputArea* inputArea() const noexcept { return m_inputArea; }
  [[nodiscard]] bool hovered() const noexcept;
  [[nodiscard]] bool pressed() const noexcept;
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
  [[nodiscard]] ButtonVariant variant() const noexcept { return m_variant; }

  [[nodiscard]] static ButtonPalette defaultPalette(ButtonVariant variant);

private:
  void refreshInputAreaEnabled();
  void refreshAcceptedButtons();
  void ensureLabel();
  void ensureGlyph();
  [[nodiscard]] std::size_t glyphIndex() const;
  void placeGlyph();
  void applyVariant();
  void onPaletteToneChanged() override {
    Flex::onPaletteToneChanged();
    applyVariant();
  }
  void applyVisualState();
  [[nodiscard]] bool showsHover() const noexcept;
  void applyPressScale();
  [[nodiscard]] float effectiveBorderWidth() const noexcept;
  void resolveVisualStateColors(Color& bg, Color& border, Color& label) const;
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;

  void applyColors(const Color& bg, const Color& border, const Color& label);

  // Constrain the label to the button's max width (minus padding/glyph) and ellipsize on overflow.
  // `honorAssignedBox` also caps against the box a parent assigned, which equal-width segmented
  // buttons rely on; measuring must not, or the label reports the previous pass's width.
  void applyLabelMaxWidth(bool honorAssignedBox);

  void ensureBadge();

  Glyph* m_glyph = nullptr;
  std::optional<float> m_glyphSize; // applied when a glyph appears; a size alone adds no glyph
  std::optional<ColorSpec> m_glyphColor;
  bool m_glyphTrailing = false;
  Label* m_label = nullptr;
  Flex* m_badge = nullptr;
  Label* m_badgeLabel = nullptr;
  Flex* m_checkBadge = nullptr;
  Flex* m_selectionRing = nullptr;
  Flex* m_focusRing = nullptr;
  float m_selectionRingRadius = 0.0F;
  class Glyph* m_checkBadgeGlyph = nullptr;
  float m_checkBadgeScale = 1.0F;
  InputArea* m_inputArea = nullptr;
  std::uint32_t m_animId = 0;
  std::uint32_t m_pressAnimId = 0;
  float m_pressScale = 1.0F;
  bool m_pressedIn = false;
  bool m_blendReversed = false; // the running blend goes from 1 to 0
  std::function<void()> m_onClick;
  std::function<void()> m_onRightClick;
  std::function<void(float, float, std::uint32_t, std::uint32_t)> m_onRightClickWithPointer;
  std::function<void()> m_onMiddleClick;
  std::function<void(float, float, bool)> m_onPress;
  std::function<void()> m_onMotion;
  std::function<void(float, float)> m_onPointerMotion;
  std::function<void()> m_onEnter;
  std::function<void()> m_onLeave;
  std::function<void(bool)> m_onFocusChange;
  ButtonVariant m_variant = ButtonVariant::Default;
  ButtonPalette m_palette;
  std::optional<ButtonPalette> m_customPalette;
  Color m_displayedBg{};
  Color m_displayedBorder{};
  Color m_displayedLabel{};
  // Animation: snapshot of colors at transition start
  Color m_fromBg{};
  Color m_fromBorder{};
  Color m_fromLabel{};
  Color m_targetBg{};
  Color m_targetBorder{};
  Color m_targetLabel{};
  ButtonContentAlign m_contentAlign = ButtonContentAlign::Center;
  float m_surfaceOpacity = 1.0F;
  bool m_enabled = true;
  bool m_selected = false;
  bool m_keyboardFocusHint = false;
  bool m_focusRingInset = false;
  bool m_hoverSuppressed = false;
  bool m_statefillless = false;
  std::unique_ptr<HoverFade> m_hoverFade;
  float m_hoverMix = 0.0F;
  bool m_hoveredVisual = false;
  bool m_pressedVisual = false;
  bool m_visualStateInitialized = false;
  Signal<>::ScopedConnection m_paletteConn;
  Signal<>::ScopedConnection m_buttonBordersConn;
};

class Renderer;

// returns rows of buttons packed to fit maxWidth, gap between buttons
std::vector<std::vector<std::unique_ptr<Button>>>
wrapButtonsIntoRows(Renderer& renderer, std::vector<std::unique_ptr<Button>>& buttons, float maxWidth, float gap);

// Populates a container column with row sub-containers, applying layout alignment,
// gaps, setFlexGrow(1.0F), and setMaxWidth for single-button rows.
void populateRowContainer(
    Flex& container, std::vector<std::vector<std::unique_ptr<Button>>> rows, float maxWidth, float gap
);
