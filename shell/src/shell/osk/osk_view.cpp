#include "shell/osk/osk_view.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/animation/motion_service.h"
#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <utility>

namespace {

  constexpr const float& kLetterSize = Tokens::componentOskLetter;
  constexpr const float& kStackedSize = Tokens::componentOskLetterStacked;
  constexpr const float& kPadSize = Tokens::componentOskPadDigit;
  constexpr float kLegendPad = 14.0F;
  constexpr const float& kGlyphSize = Tokens::componentOskSymbol;
  constexpr const float& kRingHubRadius = Tokens::componentOskRingHub;
  constexpr const float& kLegendGap = Tokens::spaceP8;
  // The light is a soft gradient: a small picture stretched over the case looks the same as a sharp one.
  constexpr int kLightW = 246;
  constexpr int kLightH = 80;

  template <typename T> T* add(Node& parent) { return static_cast<T*>(parent.addChild(std::make_unique<T>())); }

  RectNode* addRect(Node& parent) {
    auto* rect = add<RectNode>(parent);
    rect->setHitTestVisible(false);
    return rect;
  }

  // Top to bottom, with a lit line along the top edge: `edge`'s alpha says how far the line goes to its colour.
  RoundedRectStyle keyStyle(Color top, Color bottom, Color edge, float radius, float h, float s) {
    Color line = lerpColor(top, rgba(edge.r, edge.g, edge.b, 1.0F), edge.a);
    line.a = std::max(top.a, edge.a);
    const float lineEnd = std::min(0.5F, 1.5F * s / std::max(1.0F, h));
    return RoundedRectStyle{
        .fill = top,
        .fillMode = FillMode::LinearGradient,
        .gradientDirection = GradientDirection::Vertical,
        .gradientStops =
            {GradientStop{0.0F, line}, GradientStop{lineEnd, top}, GradientStop{1.0F, bottom},
             GradientStop{1.0F, bottom}},
        .radius = radius,
    };
  }

  void
  drawShadow(RectNode& node, float x, float y, float w, float h, float radius, Color color, float blur, float offsetY) {
    node.setPosition(x, y + offsetY);
    node.setSize(w, h);
    RoundedRectStyle style{.fill = color, .radius = radius};
    setDropShadow(style, blur, offsetY);
    node.setStyle(style);
  }

  struct Light {
    float cx, cy, rx, ry, reach;
    std::uint32_t color;
  };

  // The light under the keys: five soft spots over a base, the first ones on top.
  std::vector<std::uint8_t> lightPixels() {
    const std::array<Light, 5> spots{{
        {0.08F, 1.0F, 0.58F, 1.25F, 0.64F, Tokens::componentOskGlow1},
        {0.46F, 0.0F, 0.55F, 1.2F, 0.66F, Tokens::componentOskGlow3},
        {0.97F, 0.92F, 0.56F, 1.3F, 0.62F, Tokens::componentOskGlow5},
        {0.7F, 0.45F, 0.45F, 0.95F, 0.7F, Tokens::componentOskGlow4},
        {0.3F, 0.6F, 0.3F, 0.8F, 0.72F, Tokens::componentOskGlow2},
    }};
    std::vector<std::uint8_t> out(std::size_t{4} * kLightW * kLightH);
    std::size_t at = 0;
    for (int y = 0; y < kLightH; ++y) {
      for (int x = 0; x < kLightW; ++x) {
        const float u = (static_cast<float>(x) + 0.5F) / static_cast<float>(kLightW);
        const float v = (static_cast<float>(y) + 0.5F) / static_cast<float>(kLightH);
        Color color = rgbaHex(Tokens::componentOskGlowBase);
        for (auto spot = spots.rbegin(); spot != spots.rend(); ++spot) {
          const float distance = std::hypot((u - spot->cx) / spot->rx, (v - spot->cy) / spot->ry);
          color = lerpColor(color, rgbaHex(spot->color), std::clamp(1.0F - distance / spot->reach, 0.0F, 1.0F));
        }
        for (const float channel : {color.r, color.g, color.b, 1.0F}) {
          out[at++] = static_cast<std::uint8_t>(std::lround(channel * 255.0F));
        }
      }
    }
    return out;
  }

  // The usual shortcuts by name, while Ctrl is on.
  std::string_view shortcutName(std::uint32_t letter) {
    switch (letter) {
    case 'a':
      return "osk.shortcuts.select-all";
    case 'b':
      return "osk.shortcuts.bold";
    case 'c':
      return "osk.shortcuts.copy";
    case 'f':
      return "osk.shortcuts.find";
    case 'i':
      return "osk.shortcuts.italic";
    case 'n':
      return "osk.shortcuts.new";
    case 'o':
      return "osk.shortcuts.open";
    case 'p':
      return "osk.shortcuts.print";
    case 's':
      return "osk.shortcuts.save";
    case 't':
      return "osk.shortcuts.new-tab";
    case 'u':
      return "osk.shortcuts.underline";
    case 'v':
      return "osk.shortcuts.paste";
    case 'w':
      return "osk.shortcuts.close";
    case 'x':
      return "osk.shortcuts.cut";
    case 'y':
      return "osk.shortcuts.redo";
    case 'z':
      return "osk.shortcuts.undo";
    default:
      return {};
    }
  }

  bool isLatinLetter(std::uint32_t utf32) { return utf32 >= 'a' && utf32 <= 'z'; }

  bool typesText(const OskKey& key) {
    return key.action == OskAction::None && (key.kind == OskKeyKind::Letter || key.kind == OskKeyKind::Space);
  }

} // namespace

struct OskView::Ink {
  Color main;
  Color second;
  Color modifier;
  Color quiet;
};

void OskView::build(Node& parent, AnimationManager& animations) {
  m_animations = &animations;
  m_root = parent.addChild(std::make_unique<Node>());
  m_root->setZIndex(6);
  m_root->setVisible(false);
  m_shadow = addRect(*m_root);
  m_case = addRect(*m_root);
  m_light = add<Image>(*m_root);
  m_light->setFit(ImageFit::Stretch);
  m_haloLayer = add<Node>(*m_root);
  m_faceLayer = add<Node>(*m_root);
  m_legendLayer = add<Node>(*m_root);
  m_ringLayer = add<Node>(*m_root);
  m_ringLayer->setVisible(false);
  m_ringShadow = addRect(*m_ringLayer);
  m_ringFace = addRect(*m_ringLayer);
  m_ringHub = addRect(*m_ringLayer);
  m_ringPick = addRect(*m_ringLayer);
  m_ringLetter = add<Label>(*m_ringLayer);
  m_ringSigns.clear();
  m_caps.clear();
}

void OskView::setOpen(bool open) {
  if (m_open == open || m_root == nullptr) {
    return;
  }
  m_open = open;
  m_root->setVisible(true);
  m_openAnim = m_animations->driveReveal(
      m_openAnim, m_shown, open, Style::spring(open ? Tokens::springOpen : Tokens::springClose), m_travel,
      [this](float shown) {
        m_shown = shown;
        m_root->setOpacity(std::clamp(shown, 0.0F, 1.0F));
        m_root->setTranslation(0.0F, MotionService::instance().reveal(shown).away * m_travel);
      },
      [this] { settle(); }, m_root
  );
  if (m_openAnim == 0) {
    m_shown = open ? 1.0F : 0.0F;
    m_root->setOpacity(m_shown);
    m_root->setTranslation(0.0F, 0.0F);
    settle();
  }
}

void OskView::showAtRest() {
  if (m_root == nullptr) {
    return;
  }
  m_animations->cancel(std::exchange(m_openAnim, 0));
  m_open = true;
  m_shown = 1.0F;
  m_root->setOpacity(1.0F);
  m_root->setTranslation(0.0F, 0.0F);
  m_root->setVisible(true);
}

void OskView::settle() {
  m_root->setVisible(m_open);
  if (!m_open && m_closed) {
    m_closed();
  }
}

void OskView::drawLight(Renderer& renderer, float w, float h, float radius, float opacity) {
  m_light->setVisible(opacity > 0.0F);
  if (opacity <= 0.0F) {
    return;
  }
  if (!m_light->hasImage()) {
    const auto pixels = lightPixels();
    (void)m_light->setSourceRaw(
        renderer, pixels.data(), pixels.size(), kLightW, kLightH, kLightW * 4, PixmapFormat::RGBA
    );
  }
  m_light->setPosition(0.0F, 0.0F);
  m_light->setSize(w, h);
  m_light->setRadius(radius);
  m_light->setOpacity(opacity);
}

void OskView::drawCase(Renderer& renderer, const OskModel& model, const Mode& mode) {
  const float s = m_scale;
  const float w = std::round(model.board().w * s);
  const float h = std::round(model.board().h * s);
  const float radius = model.board().radius * s;
  const bool backlit = model.look() == OskLook::Backlit;
  Color fill = rgbaHex(
      mode.light    ? Tokens::componentOskLightCase
          : backlit ? Tokens::componentOskBacklitCase
                    : Tokens::componentOskClearCase
  );
  if (!mode.blurred) {
    fill.a = std::max(fill.a, 0.6F);
  }
  drawShadow(
      *m_shadow, 0.0F, 0.0F, w, h, radius, rgbaHex(Tokens::componentLockTextShadow), Tokens::spaceP32 * s,
      Tokens::spaceP12 * s
  );
  m_case->setPosition(0.0F, 0.0F);
  m_case->setSize(w, h);
  m_case->setStyle(
      RoundedRectStyle{
          .fill = fill,
          .border = rgbaHex(mode.light ? Tokens::schemeLight.stroke : Tokens::componentLockEdge),
          .radius = radius,
          .borderWidth = 0.5F * s,
      }
  );
  const float glow = mode.light ? Tokens::componentOskLightGlowStrength : Tokens::componentOskGlowStrength;
  drawLight(renderer, w, h, radius, backlit ? glow : 0.0F);
}

void OskView::drawKey(Renderer& renderer, const OskModel& model, std::size_t index, const Mode& mode, const Ink& ink) {
  const OskKey& key = model.board().keys[index];
  const Cap& cap = m_caps[index];
  const float s = m_scale;
  const float x = std::round(key.x * s);
  const float y = std::round(key.y * s);
  const float w = std::round((key.x + key.w) * s) - x;
  const float h = std::round((key.y + key.h) * s) - y;
  const float radius = key.radius * s;
  const bool backlit = model.look() == OskLook::Backlit;

  if (key.action == OskAction::Move) {
    // The handle: a short line to drag the keyboard by.
    cap.halo->setVisible(false);
    cap.glyph->setVisible(false);
    cap.main->setVisible(false);
    cap.second->setVisible(false);
    const float lineW = 36.0F * s;
    const float lineH = 4.0F * s;
    cap.face->setPosition(std::round(x + (w - lineW) * 0.5F), std::round(y + (h - lineH) * 0.5F));
    cap.face->setSize(lineW, lineH);
    cap.face->setStyle(RoundedRectStyle{.fill = ink.second, .radius = lineH * 0.5F});
    return;
  }

  const bool on = key.kind == OskKeyKind::Go || model.lit(key);
  const bool pressed = model.held(index) && !on && !(mode.quiet && typesText(key));
  const bool modifier = key.kind == OskKeyKind::Modifier || key.kind == OskKeyKind::Function;
  Color top;
  Color bottom;
  Color edge = rgbaHex(
      mode.light    ? Tokens::componentOskLightKeyEdge
          : backlit ? Tokens::componentOskBacklitKeyEdge
                    : Tokens::componentOskClearKeyEdge
  );
  if (on) {
    top = rgbaHex(Tokens::componentOskOnTop);
    bottom = rgbaHex(Tokens::componentOskOnBottom);
    edge = rgbaHex(Tokens::componentOskClearKeyEdge);
  } else if (pressed && backlit) {
    top = rgbaHex(Tokens::componentOskBacklitPressedTop);
    bottom = rgbaHex(Tokens::componentOskBacklitPressedBottom);
  } else if (pressed) {
    top = bottom = rgbaHex(mode.light ? Tokens::componentOskOnBottom : Tokens::componentOskClearPressed);
  } else if (mode.light) {
    top = rgbaHex(modifier ? Tokens::componentOskLightModifierTop : Tokens::componentOskLightKeyTop);
    bottom = rgbaHex(modifier ? Tokens::componentOskLightModifierBottom : Tokens::componentOskLightKeyBottom);
  } else if (backlit) {
    top = rgbaHex(modifier ? Tokens::componentOskBacklitModifierTop : Tokens::componentOskBacklitKeyTop);
    bottom = rgbaHex(modifier ? Tokens::componentOskBacklitModifierBottom : Tokens::componentOskBacklitKeyBottom);
  } else {
    top = rgbaHex(modifier ? Tokens::componentOskClearModifierTop : Tokens::componentOskClearKeyTop);
    bottom = rgbaHex(modifier ? Tokens::componentOskClearModifierBottom : Tokens::componentOskClearKeyBottom);
    if (modifier) {
      edge.a *= 0.5F;
    }
  }
  cap.face->setPosition(x, y);
  cap.face->setSize(w, h);
  cap.face->setStyle(keyStyle(top, bottom, edge, radius, h, s));

  cap.halo->setVisible(true);
  if (pressed && backlit) {
    drawShadow(
        *cap.halo, x, y, w, h, radius, rgbaHex(Tokens::componentOskBacklitPressedHalo), Tokens::spaceP24 * s, 0.0F
    );
  } else if (backlit && !mode.light) {
    drawShadow(*cap.halo, x, y, w, h, radius, rgbaHex(Tokens::componentOskBacklitHalo), 7.0F * s, 0.0F);
  } else {
    drawShadow(
        *cap.halo, x, y, w, h, radius,
        rgbaHex(mode.light ? Tokens::componentOskLightShadow : Tokens::componentOskClearShadow), 6.0F * s, 2.0F * s
    );
  }

  // The legend.
  Color main = key.kind == OskKeyKind::Function || key.kind == OskKeyKind::Space ? ink.quiet
      : key.kind == OskKeyKind::Modifier                                         ? ink.modifier
                                                                                 : ink.main;
  Color second = ink.second;
  if (on || (pressed && (backlit || mode.light))) {
    main = second = rgbaHex(Tokens::schemeDark.onAccent);
  } else if (pressed) {
    main = second = rgbaHex(Tokens::componentOskClearPressedInk);
  }

  std::string text(key.text);
  std::string above;
  // A shortcut's name, with its letter in the corner.
  bool named = false;
  float size = Tokens::typeBody.size;
  FontWeight weight = FontWeight::SemiBold;
  if (!key.label.empty()) {
    text = i18n::tr(key.label);
    size = 14.0F;
  } else if (key.kind == OskKeyKind::Letter) {
    text = key.text.empty() ? OskKeymap::legend(model.symbol(key)) : std::string(key.text);
    weight = FontWeight::Medium;
    size = oskPad(model.page()) ? kPadSize : kLetterSize;
    if (key.character == 0) {
      const OskKeymap::Symbol other = model.other(key);
      // A letter needs no capital above it; a key with two different characters shows both.
      if (OskKeymap::upper(model.symbol(key)).sym != OskKeymap::upper(other).sym) {
        above = OskKeymap::legend(other);
      }
    }
    const std::uint32_t letter = model.symbol(key).utf32;
    if (model.names() && isLatinLetter(letter)) {
      const std::string_view name = shortcutName(letter);
      if (name.empty()) {
        main.a *= 0.4F;
      } else {
        above = OskKeymap::legend(OskKeymap::upper(model.symbol(key)));
        text = i18n::tr(name);
        named = true;
        weight = FontWeight::SemiBold;
        size = Tokens::typeFootnote.size;
      }
    }
  } else if (key.kind == OskKeyKind::Space) {
    text = model.keymap().count() > 0 ? model.keymap().name(model.layout()) : std::string();
    weight = FontWeight::Medium;
    size = Tokens::typeFootnote.size;
  } else if (key.kind == OskKeyKind::Function) {
    size = Tokens::typeFootnote.size;
  }
  if (key.action == OskAction::Language && key.align == OskAlign::Left) {
    text = model.keymap().name(model.layout());
  }
  std::string_view glyph = key.glyph;
  if (key.action == OskAction::Shift) {
    glyph = model.caps() && model.design() == OskDesign::Pocket ? "andromeda-key-caps"
        : model.shift() != OskModel::Latch::Off                 ? "andromeda-key-shift-on"
                                                                : "andromeda-key-shift";
  }

  const bool stacked = key.stacked && !above.empty();
  if (stacked) {
    size = kStackedSize;
  }
  cap.main->setVisible(!text.empty());
  cap.second->setVisible(!above.empty());
  cap.glyph->setVisible(!glyph.empty());
  float textW = 0.0F;
  float textH = 0.0F;
  if (!text.empty()) {
    cap.main->setText(text);
    cap.main->setFontWeight(weight);
    cap.main->setFontSize(size * s);
    cap.main->setColor(main);
    cap.main->measure(renderer);
    if (const float room = w - 4.0F * s; named && cap.main->width() > room) {
      cap.main->setFontSize(size * s * room / cap.main->width());
      cap.main->measure(renderer);
    }
    textW = cap.main->width();
    textH = cap.main->height();
  }
  if (!above.empty()) {
    cap.second->setText(above);
    cap.second->setFontWeight(FontWeight::Medium);
    cap.second->setFontSize((stacked ? Tokens::typeBody.size : Tokens::typeFootnote.size) * s);
    cap.second->setColor(second);
    cap.second->measure(renderer);
  }
  if (stacked) {
    // Two lines, centred as one block.
    cap.second->setPosition(
        std::round(x + (w - cap.second->width()) * 0.5F), std::round(y + h * 0.3F - cap.second->height() * 0.5F)
    );
    cap.main->setPosition(std::round(x + (w - textW) * 0.5F), std::round(y + h * 0.67F - textH * 0.5F));
    return;
  }
  if (named) {
    cap.second->setPosition(std::round(x + 8.0F * s), std::round(y + 4.0F * s));
    cap.main->setPosition(std::round(x + (w - textW) * 0.5F), std::round(y + h * 0.6F - textH * 0.5F));
    return;
  }
  if (!above.empty()) {
    cap.second->setPosition(std::round(x + w - 8.0F * s - cap.second->width()), std::round(y + 4.0F * s));
  }
  const float glyphSize = (key.kind == OskKeyKind::Modifier && text.empty() ? 18.0F : kGlyphSize) * s;
  float glyphW = 0.0F;
  if (!glyph.empty()) {
    cap.glyph->setGlyph(glyph);
    cap.glyph->setGlyphSize(std::round(glyphSize));
    cap.glyph->setColor(main);
    cap.glyph->measure(renderer);
    glyphW = cap.glyph->width();
  }
  const float gap = textW > 0.0F && glyphW > 0.0F ? kLegendGap * s : 0.0F;
  const float whole = textW + gap + glyphW;
  const float pad = kLegendPad * s;
  // A symbol in the corner pushes the letter down and to the other side.
  const float shift = above.empty() ? 0.0F : 6.0F * s;
  const float left = key.align == OskAlign::Left ? x + pad
      : key.align == OskAlign::Right             ? x + w - pad - whole
                                                 : x + (w - whole) * 0.5F - shift;
  // On the right side the picture comes last, at the keyboard's edge.
  const bool glyphFirst = key.align != OskAlign::Right;
  const float glyphX = glyphFirst ? left : left + textW + gap;
  const float textX = glyphFirst ? left + glyphW + gap : left;
  if (glyphW > 0.0F) {
    cap.glyph->setPosition(std::round(glyphX), std::round(y + (h - cap.glyph->height()) * 0.5F));
  }
  if (textW > 0.0F) {
    cap.main->setPosition(std::round(textX), std::round(y + (h - textH) * 0.5F + shift * 0.5F));
  }
}

void OskView::layout(Renderer& renderer, const OskModel& model, float x, float y, float scale, const Mode& mode) {
  if (m_root == nullptr || !m_root->visible()) {
    return;
  }
  m_x = std::round(x);
  m_y = std::round(y);
  m_scale = scale;
  m_travel = Tokens::spaceP32 * scale;
  m_root->setPosition(m_x, m_y);
  m_root->setSize(std::round(model.board().w * scale), std::round(model.board().h * scale));
  drawCase(renderer, model, mode);

  const std::size_t count = model.board().keys.size();
  while (m_caps.size() < count) {
    m_caps.push_back({
        .halo = addRect(*m_haloLayer),
        .face = addRect(*m_faceLayer),
        .glyph = add<Glyph>(*m_legendLayer),
        .main = add<Label>(*m_legendLayer),
        .second = add<Label>(*m_legendLayer),
    });
  }
  for (std::size_t i = 0; i < m_caps.size(); ++i) {
    const bool used = i < count;
    m_caps[i].face->setVisible(used);
    if (!used) {
      for (Node* node :
           {static_cast<Node*>(m_caps[i].halo), static_cast<Node*>(m_caps[i].glyph), static_cast<Node*>(m_caps[i].main),
            static_cast<Node*>(m_caps[i].second)}) {
        node->setVisible(false);
      }
    }
  }
  const Ink ink = mode.light
      ? Ink{rgbaHex(Tokens::componentOskLightInk), rgbaHex(Tokens::componentOskLightInkSecond),
            rgbaHex(Tokens::componentOskLightInkModifier), rgbaHex(Tokens::componentOskLightInkQuiet)}
      : Ink{rgbaHex(Tokens::componentOskInk), rgbaHex(Tokens::componentOskInkSecond),
            rgbaHex(Tokens::componentOskInkModifier), rgbaHex(Tokens::componentOskInkQuiet)};
  for (std::size_t i = 0; i < count; ++i) {
    drawKey(renderer, model, i, mode, ink);
  }
  drawRing(renderer, model, mode, ink);
}

void OskView::drawRing(Renderer& renderer, const OskModel& model, const Mode& mode, const Ink& ink) {
  const auto& ring = model.ring();
  m_ringLayer->setVisible(ring.has_value());
  if (!ring.has_value()) {
    return;
  }
  using Ring = OskModel::Ring;
  const float s = m_scale;
  const float cx = ring->x * s;
  const float cy = ring->y * s;
  const auto circle = [&](RectNode& node, float x, float y, float radius, Color fill, bool edge) {
    node.setPosition(std::round(x - radius), std::round(y - radius));
    node.setSize(std::round(radius * 2.0F), std::round(radius * 2.0F));
    node.setStyle(
        RoundedRectStyle{
            .fill = fill,
            .border = edge ? rgbaHex(mode.light ? Tokens::schemeLight.stroke : Tokens::componentOskRingEdge) : Color{},
            .radius = std::round(radius),
            .borderWidth = edge ? s : 0.0F,
        }
    );
  };
  const float radius = Ring::kRadius * s;
  drawShadow(
      *m_ringShadow, cx - radius, cy - radius, radius * 2.0F, radius * 2.0F, radius,
      rgbaHex(mode.light ? Tokens::componentOskLightShadow : Tokens::componentOskRingShadow), Tokens::spaceP32 * s,
      Tokens::spaceP12 * s
  );
  circle(
      *m_ringFace, cx, cy, radius, rgbaHex(mode.light ? Tokens::componentOskLightRing : Tokens::componentOskRing), true
  );
  Color hub = ink.main;
  hub.a = 0.08F;
  circle(*m_ringHub, cx, cy, kRingHubRadius * s, hub, false);

  const std::string letter = OskKeymap::legend(ring->letter);
  const auto write = [&](Label& label, const std::string& text, float size, Color color, float x, float y) {
    label.setText(text);
    label.setFontWeight(FontWeight::Medium);
    label.setFontSize(size * s);
    label.setColor(color);
    label.measure(renderer);
    label.setPosition(std::round(x - label.width() * 0.5F), std::round(y - label.height() * 0.5F));
  };
  write(*m_ringLetter, letter, 28.0F, ink.main, cx, cy);

  while (m_ringSigns.size() < ring->signs.size()) {
    m_ringSigns.push_back(add<Label>(*m_ringLayer));
  }
  m_ringPick->setVisible(ring->picked >= 0);
  for (std::size_t i = 0; i < m_ringSigns.size(); ++i) {
    m_ringSigns[i]->setVisible(i < ring->signs.size());
    if (i >= ring->signs.size()) {
      continue;
    }
    const float angle =
        std::numbers::pi_v<float> * (2.0F * static_cast<float>(i) / static_cast<float>(ring->signs.size()) - 0.5F);
    const float x = cx + std::cos(angle) * Ring::kSignRadius * s;
    const float y = cy + std::sin(angle) * Ring::kSignRadius * s;
    const bool picked = ring->picked == static_cast<int>(i);
    if (picked) {
      circle(*m_ringPick, x, y, Tokens::spaceP20 * s, rgbaHex(Tokens::componentOskOnBottom), false);
    }
    // A vowel sign stands on its letter; an accent is a letter of its own.
    std::string sign = OskKeymap::legend(ring->signs[i].symbol);
    switch (ring->kind) {
    case Ring::Kind::VowelSigns:
      sign.insert(0, letter);
      break;
    case Ring::Kind::Accents:
      break;
    }
    write(*m_ringSigns[i], sign, kLetterSize, picked ? rgbaHex(Tokens::schemeDark.onAccent) : ink.main, x, y);
  }
}
