#include "ui/controls/window_buttons.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "tokens/window_buttons.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/palette.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {

  // The square glyph fills its box: 10 draws the mockup's 7 px square.
  constexpr float kMaximizeSymbol = 10.0F;
  // Tabler glyphs ink about half their box: these draw the title bar's marks (compositor SsdFrame).
  constexpr float kLightSymbol = 10.0F;
  constexpr float kCellMinimizeSymbol = 14.0F;
  constexpr float kCellMaximizeSymbol = 12.0F;
  constexpr float kCellCloseSymbol = 16.0F;

  ColorSpec white() { return fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 1.0F)); }

  Button::ButtonPalette washPalette(bool close, ColorRole ink) {
    const ColorSpec clear = clearColorSpec();
    const ColorSpec label = colorSpecFromRole(ink);
    Button::ButtonPalette p;
    p.normal = {.bg = clear, .border = clear, .label = label};
    p.hover = close
        ? Button::ButtonStateColors{.bg = colorSpecFromRole(ColorRole::Danger), .border = clear, .label = white()}
        : Button::ButtonStateColors{.bg = colorSpecFromRole(ColorRole::Fill1), .border = clear, .label = label};
    p.pressed = close
        ? p.hover
        : Button::ButtonStateColors{.bg = colorSpecFromRole(ColorRole::Fill2), .border = clear, .label = label};
    p.disabled = p.normal;
    return p;
  }

  float lightSize(float scale) noexcept { return std::round(Tokens::componentWindowButtonsLight * scale); }

} // namespace

float WindowButtons::width(Style::WindowButtonStyle style, int count, float scale) noexcept {
  const auto buttons = static_cast<float>(count);
  const float gaps = static_cast<float>(std::max(0, count - 1)) * Tokens::spaceP8 * scale;
  switch (style) {
  case Style::WindowButtonStyle::Macos:
    return buttons * lightSize(scale) + gaps;
  case Style::WindowButtonStyle::Windows:
    return buttons * Tokens::componentWindowButtonsCell * scale;
  case Style::WindowButtonStyle::Andromeda:
    break;
  }
  return buttons * Tokens::sizeControlS * scale + gaps;
}

WindowButtons::WindowButtons(Spec spec) : m_scale(spec.scale), m_active(spec.active) {
  const Style::WindowButtonStyle style = Style::windowButtonStyle();
  const bool left = Style::windowButtonsLeft();
  const bool mac = style == Style::WindowButtonStyle::Macos;
  setDirection(FlexDirection::Horizontal);
  setAlign(FlexAlign::Center);
  setGap(style == Style::WindowButtonStyle::Windows ? 0.0F : Tokens::spaceP8 * m_scale);
  setPadding(0.0F, spec.paddingH);
  // The lights are lower than a button: the header line keeps its height.
  setMinHeight(Tokens::sizeControlS * m_scale);

  enum class Kind : std::uint8_t { Close, Minimize, Maximize };
  // Left: close, minimize, maximize. Right: minimize, maximize, close; macOS keeps close outermost and zoom innermost.
  const std::array<Kind, 3> order = left ? std::array{Kind::Close, Kind::Minimize, Kind::Maximize}
      : mac                              ? std::array{Kind::Maximize, Kind::Minimize, Kind::Close}
                                         : std::array{Kind::Minimize, Kind::Maximize, Kind::Close};
  for (const Kind kind : order) {
    auto& onClick = kind == Kind::Close ? spec.close : kind == Kind::Minimize ? spec.minimize : spec.maximize;
    if (!onClick) {
      continue;
    }
    Button** out = kind == Kind::Maximize ? spec.maximizeOut : nullptr;
    const char* glyph = kind == Kind::Close ? "x"
        : kind == Kind::Minimize            ? "minus"
        : spec.maximized                    ? "minimize"
                                            : "square";
    switch (style) {
    case Style::WindowButtonStyle::Andromeda: {
      const float size =
          kind == Kind::Maximize && !spec.maximized && !spec.ghost ? kMaximizeSymbol : Tokens::sizeSymbolInline;
      addAndromeda(kind == Kind::Close, glyph, size * m_scale, spec.ghost, std::move(onClick), out);
      break;
    }
    case Style::WindowButtonStyle::Macos: {
      const Color color = kind == Kind::Close ? rgbaHex(Tokens::componentWindowButtonsClose)
          : kind == Kind::Minimize            ? rgbaHex(Tokens::componentWindowButtonsMinimize)
                                              : rgbaHex(Tokens::componentWindowButtonsZoom);
      addLight(color, kind == Kind::Maximize ? "plus" : glyph, std::move(onClick), out);
      break;
    }
    case Style::WindowButtonStyle::Windows: {
      const float size = kind == Kind::Close ? kCellCloseSymbol
          : kind == Kind::Minimize           ? kCellMinimizeSymbol
                                             : kCellMaximizeSymbol;
      addWindows(kind == Kind::Close, glyph, size * m_scale, std::move(onClick), out);
      break;
    }
    }
    children().back()->accessibleState().name = i18n::tr(
        kind == Kind::Close          ? "window-menu.close"
            : kind == Kind::Minimize ? "window-menu.minimize"
            : spec.maximized         ? "window-menu.restore"
                                     : "window-menu.maximize"
    );
  }

  if (mac) {
    paintLights();
    if (spec.activeChanged != nullptr) {
      m_activeConnection = spec.activeChanged->connect([this](bool active) { setActive(active); });
    }
  }
}

void WindowButtons::addAndromeda(
    bool close, const char* glyph, float glyphSize, bool ghost, std::function<void()> onClick, Button** out
) {
  const float side = Tokens::sizeControlS * m_scale;
  ui::ButtonProps props{
      .out = out,
      .glyph = std::string(glyph),
      .glyphSize = glyphSize,
      .radius = side / 2.0F,
      .onClick = std::move(onClick),
      // Window commands have keys; Tab starts in the content.
      .configure = [](Button& b) { b.setTabStop(false); },
  };
  if (ghost) {
    props.variant = ButtonVariant::Ghost;
    props.minWidth = side;
    props.minHeight = side;
    props.padding = 0.0F;
  } else {
    props.customPalette = washPalette(close, ColorRole::Label2);
    props.width = side;
    props.height = side;
  }
  addChild(ui::button(std::move(props)));
}

void WindowButtons::addWindows(
    bool close, const char* glyph, float glyphSize, std::function<void()> onClick, Button** out
) {
  addChild(
      ui::button({
          .out = out,
          .glyph = std::string(glyph),
          .glyphSize = glyphSize,
          .customPalette = washPalette(close, ColorRole::Label1),
          .padding = 0.0F,
          // The header is inset, so the cell never meets the window's corner.
          .radius = Style::scaledRadiusSm(m_scale),
          .width = Tokens::componentWindowButtonsCell * m_scale,
          .height = Tokens::sizeControlS * m_scale,
          .onClick = std::move(onClick),
          .configure = [](Button& b) { b.setTabStop(false); },
      })
  );
}

void WindowButtons::addLight(Color color, const char* glyph, std::function<void()> onClick, Button** out) {
  const float size = lightSize(m_scale);
  Button* button = nullptr;
  auto node = ui::button({
      .out = &button,
      .glyph = std::string(glyph),
      .glyphSize = kLightSymbol * m_scale,
      .minWidth = size,
      .minHeight = size,
      .maxWidth = size,
      .maxHeight = size,
      .padding = 0.0F,
      .radius = size / 2.0F,
      .width = size,
      .height = size,
      .onClick = std::move(onClick),
      .configure = [](Button& b) { b.setTabStop(false); },
  });
  // The pointer target reaches half the gap to each side and the height of the other styles' buttons.
  const float side = Tokens::spaceP8 * m_scale / 2.0F;
  const float end = std::max(0.0F, (Tokens::sizeControlS * m_scale - size) / 2.0F);
  button->inputArea()->setHitTestOutset({.left = side, .top = end, .right = side, .bottom = end});
  if (out != nullptr) {
    *out = button;
  }
  m_lights.push_back({.button = button, .color = color});
  addChild(std::move(node));
}

void WindowButtons::setActive(bool active) {
  if (m_active != active) {
    m_active = active;
    paintLights();
  }
}

void WindowButtons::hoverMoved(InputArea* area) {
  const bool hovered = area != nullptr;
  if (m_hovered != hovered) {
    m_hovered = hovered;
    paintLights();
  }
}

void WindowButtons::paintLights() {
  const ColorSpec clear = clearColorSpec();
  for (const Light& light : m_lights) {
    const ColorSpec fill = m_active ? fixedColorSpec(light.color) : colorSpecFromRole(ColorRole::Fill3);
    const ColorSpec ink = fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, m_active && m_hovered ? 0.6F : 0.0F));
    Button::ButtonPalette p;
    p.normal = {.bg = fill, .border = clear, .label = ink};
    p.hover = p.normal;
    // 0.8 brightness.
    p.pressed = {.bg = fill, .border = clear, .label = ink, .wash = -0.2F};
    p.disabled = p.normal;
    light.button->setCustomPalette(p);
  }
}
