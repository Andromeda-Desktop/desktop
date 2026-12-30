#include "shell/osk/osk_view.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/animation/motion_service.h"
#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "tokens/lock.h"
#include "tokens/osk.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <utility>

namespace {

  constexpr const float& kLetterSize = Tokens::componentOskLetter;
  constexpr const float& kPadSize = Tokens::componentOskPadDigit;
  constexpr const float& kLabelSize = Tokens::componentOskLabel;
  constexpr const float& kGlyphSize = Tokens::componentOskSymbol;
  constexpr const float& kMarkSize = Tokens::componentOskMark;
  constexpr const float& kRingHubRadius = Tokens::componentOskRingHub;
  constexpr const float& kLegendGap = Tokens::spaceP8;
  // Where nothing blurs the wallpaper behind it, the case covers nearly all of it.
  constexpr float kSharpCase = 0.94F;

  template <typename T> T* add(Node& parent) { return static_cast<T*>(parent.addChild(std::make_unique<T>())); }

  RectNode* addRect(Node& parent) {
    auto* rect = add<RectNode>(parent);
    rect->setHitTestVisible(false);
    return rect;
  }

  void
  drawShadow(RectNode& node, float x, float y, float w, float h, float radius, Color color, float blur, float offsetY) {
    node.setPosition(x, y + offsetY);
    node.setSize(w, h);
    RoundedRectStyle style{.fill = color, .radius = radius};
    setDropShadow(style, blur, offsetY);
    node.setStyle(style);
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

  // The zero-width joiner and non-joiner of Indic scripts.
  bool isJoiner(std::uint32_t utf32) { return utf32 == 0x200C || utf32 == 0x200D; }

  bool isLatinLetter(std::uint32_t utf32) { return utf32 >= 'a' && utf32 <= 'z'; }

  bool typesText(const OskKey& key) {
    return key.action == OskAction::None && (key.kind == OskKeyKind::Letter || key.kind == OskKeyKind::Space);
  }

  // A key shows one legend. Only a script without capitals, like Nepali, has two letters on a key: the second one is
  // small in the corner. What Shift types on the other keys shows while Shift is on.
  bool showsBoth(OskKeymap::Symbol plain, OskKeymap::Symbol other) {
    constexpr std::uint32_t kLatinEnd = 0x250;
    return plain.utf32 >= kLatinEnd
        && other.utf32 >= kLatinEnd
        && OskKeymap::upper(plain).sym != OskKeymap::upper(other).sym;
  }

} // namespace

// The colours of a look, on a light or dark desktop.
struct OskView::Paint {
  Color caseFill;
  Color key;
  Color modifier;
  Color pressed;
  Color on;
  Color onInk;
  Color ink;
  Color inkSecond;
  Color inkModifier;
  Color inkQuiet;

  static Paint of(OskLook look, bool light) {
    const auto& scheme = light ? Tokens::schemeLight : Tokens::schemeDark;
    Paint out{
        .on = rgbaHex(scheme.accent),
        .onInk = rgbaHex(scheme.onAccent),
        .ink = rgbaHex(light ? Tokens::componentOskLightInk : Tokens::componentOskInk),
        .inkSecond = rgbaHex(light ? Tokens::componentOskLightInkSecond : Tokens::componentOskInkSecond),
        .inkModifier = rgbaHex(light ? Tokens::componentOskLightInkModifier : Tokens::componentOskInkModifier),
        .inkQuiet = rgbaHex(light ? Tokens::componentOskLightInkQuiet : Tokens::componentOskInkQuiet),
    };
    switch (look) {
    case OskLook::Soft:
      out.caseFill = rgbaHex(light ? Tokens::componentOskSoftLightCase : Tokens::componentOskSoftCase);
      out.key = rgbaHex(light ? Tokens::componentOskSoftLightKeyFill : Tokens::componentOskSoftKeyFill);
      out.modifier = rgbaHex(light ? Tokens::componentOskSoftLightModifier : Tokens::componentOskSoftModifier);
      out.pressed = rgbaHex(light ? Tokens::componentOskSoftLightPressed : Tokens::componentOskSoftPressed);
      break;
    case OskLook::Dots:
      out.caseFill = rgbaHex(light ? Tokens::componentOskDotsLightCase : Tokens::componentOskDotsCase);
      out.key = rgbaHex(light ? Tokens::componentOskDotsLightKeyFill : Tokens::componentOskDotsKeyFill);
      out.modifier = rgbaHex(light ? Tokens::componentOskDotsLightModifier : Tokens::componentOskDotsModifier);
      out.pressed = rgbaHex(light ? Tokens::componentOskDotsLightPressed : Tokens::componentOskDotsPressed);
      break;
    }
    return out;
  }
};

void OskView::build(Node& parent, AnimationManager& animations) {
  m_animations = &animations;
  m_root = parent.addChild(std::make_unique<Node>());
  m_root->setZIndex(6);
  m_root->setVisible(false);
  m_shadow = addRect(*m_root);
  m_case = addRect(*m_root);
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

void OskView::drawCase(const OskModel& model, const Mode& mode, const Paint& paint) {
  const float s = m_scale;
  const float w = std::round(model.board().w * s);
  const float h = std::round(model.board().h * s);
  const float radius = model.board().radius * s;
  Color fill = paint.caseFill;
  if (!mode.blurred) {
    fill.a = std::max(fill.a, kSharpCase);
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
}

void OskView::drawKey(
    Renderer& renderer, const OskModel& model, std::size_t index, const Mode& mode, const Paint& paint
) {
  const OskKey& key = model.board().keys[index];
  const Cap& cap = m_caps[index];
  const float s = m_scale;
  const float x = std::round(key.x * s);
  const float y = std::round(key.y * s);
  const float w = std::round((key.x + key.w) * s) - x;
  const float h = std::round((key.y + key.h) * s) - y;

  if (key.action == OskAction::Move) {
    // The handle: a short line to drag the keyboard by.
    cap.glyph->setVisible(false);
    cap.main->setVisible(false);
    cap.second->setVisible(false);
    const float lineW = 40.0F * s;
    const float lineH = 4.0F * s;
    cap.face->setPosition(std::round(x + (w - lineW) * 0.5F), std::round(y + (h - lineH) * 0.5F));
    cap.face->setSize(lineW, lineH);
    cap.face->setStyle(RoundedRectStyle{.fill = paint.inkQuiet, .radius = lineH * 0.5F});
    return;
  }

  const bool on = key.kind == OskKeyKind::Go || model.lit(key);
  const bool pressed = model.held(index) && !(mode.quiet && typesText(key));
  Color fill = key.kind == OskKeyKind::Modifier ? paint.modifier : paint.key;
  if (on) {
    fill = pressed ? lerpColor(paint.on, paint.onInk, 0.2F) : paint.on;
  } else if (pressed) {
    fill = paint.pressed;
  }
  cap.face->setVisible(key.kind != OskKeyKind::Mark);
  cap.face->setPosition(x, y);
  cap.face->setSize(w, h);
  cap.face->setStyle(RoundedRectStyle{.fill = fill, .radius = std::min(key.radius * s, h * 0.5F)});

  // The legend.
  Color main = paint.ink;
  switch (key.kind) {
  case OskKeyKind::Letter:
    break;
  case OskKeyKind::Space:
    main = paint.inkQuiet;
    break;
  case OskKeyKind::Modifier:
  case OskKeyKind::Go:
    main = paint.inkModifier;
    break;
  case OskKeyKind::Mark:
    main = pressed ? paint.ink : paint.inkSecond;
    break;
  }
  Color second = paint.inkSecond;
  if (on) {
    main = second = paint.onInk;
  }

  std::string text(key.text);
  std::string above;
  // Words in place of a letter, on two lines: a shortcut's name under its letter, or a joiner that shows as nothing.
  bool named = false;
  float size = kLabelSize;
  FontWeight weight = FontWeight::Medium;
  if (key.kind == OskKeyKind::Letter) {
    text = key.text.empty() ? OskKeymap::legend(model.symbol(key)) : std::string(key.text);
    size = oskPad(model.page()) ? kPadSize : kLetterSize;
    if (key.character == 0) {
      if (const OskKeymap::Symbol other = model.other(key); showsBoth(model.symbol(key), other)) {
        above = OskKeymap::legend(other);
      }
    }
    const std::uint32_t letter = model.symbol(key).utf32;
    if (isJoiner(letter)) {
      named = true;
      size = Tokens::typeFootnote.size;
    }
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
    // Where the globe says the layout's name, the space bar does not say it again.
    const bool said = std::ranges::any_of(model.board().keys, &OskKey::named);
    text = said || model.keymap().count() == 0 ? std::string() : model.keymap().name(model.layout());
    size = Tokens::typeBody.size;
  } else if (key.named) {
    text = model.keymap().name(model.layout());
  }
  std::string_view glyph = key.glyph;
  if (key.action == OskAction::Shift) {
    glyph = model.caps() && model.design() == OskDesign::Pocket ? "andromeda-key-caps"
        : model.shift() != OskModel::Latch::Off                 ? "andromeda-key-shift-on"
                                                                : "andromeda-key-shift";
  } else if (key.action == OskAction::Caps && on) {
    glyph = "andromeda-key-caps";
  }

  const bool round = model.look() == OskLook::Dots;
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
    // A round key is narrower where the name stands.
    if (const float room = w - (round ? 10.0F : 6.0F) * s; named && cap.main->width() > room) {
      cap.main->setFontSize(size * s * room / cap.main->width());
      cap.main->measure(renderer);
    }
    textW = cap.main->width();
    textH = cap.main->height();
  }
  if (!above.empty()) {
    cap.second->setText(above);
    cap.second->setFontWeight(FontWeight::Medium);
    cap.second->setFontSize((named ? Tokens::typeCaption.size : Tokens::typeFootnote.size) * s);
    cap.second->setColor(second);
    cap.second->measure(renderer);
  }
  if (named) {
    cap.second->setPosition(
        std::round(x + (w - cap.second->width()) * 0.5F), std::round(y + h * 0.27F - cap.second->height() * 0.5F)
    );
    cap.main->setPosition(std::round(x + (w - textW) * 0.5F), std::round(y + h * 0.58F - textH * 0.5F));
    return;
  }
  if (!above.empty()) {
    // In the corner; a round key has it on its rim, up and to the right.
    const float inset = (round ? 0.2F * key.h : 7.0F) * s;
    const float top = (round ? 0.1F * key.h : 4.0F) * s;
    cap.second->setPosition(std::round(x + w - inset - cap.second->width()), std::round(y + top));
  }
  float glyphW = 0.0F;
  if (!glyph.empty()) {
    cap.glyph->setGlyph(glyph);
    cap.glyph->setGlyphSize(std::round((key.kind == OskKeyKind::Mark ? kMarkSize : kGlyphSize) * s));
    cap.glyph->setColor(main);
    cap.glyph->measure(renderer);
    glyphW = cap.glyph->width();
  }
  const float gap = textW > 0.0F && glyphW > 0.0F ? kLegendGap * s : 0.0F;
  // A letter in the corner pushes the other down and away from it.
  const float shift = above.empty() ? 0.0F : 5.0F * s;
  const float left = x + (w - (glyphW + gap + textW)) * 0.5F - shift;
  if (glyphW > 0.0F) {
    cap.glyph->setPosition(std::round(left), std::round(y + (h - cap.glyph->height()) * 0.5F));
  }
  if (textW > 0.0F) {
    cap.main->setPosition(
        std::round(left + glyphW + gap), std::round(y + (h - textH) * 0.5F + shift * 0.6F)
    );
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
  const Paint paint = Paint::of(model.look(), mode.light);
  drawCase(model, mode, paint);

  const std::size_t count = model.board().keys.size();
  while (m_caps.size() < count) {
    m_caps.push_back({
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
           {static_cast<Node*>(m_caps[i].glyph), static_cast<Node*>(m_caps[i].main),
            static_cast<Node*>(m_caps[i].second)}) {
        node->setVisible(false);
      }
    }
  }
  for (std::size_t i = 0; i < count; ++i) {
    drawKey(renderer, model, i, mode, paint);
  }
  drawRing(renderer, model, mode, paint);
}

void OskView::drawRing(Renderer& renderer, const OskModel& model, const Mode& mode, const Paint& paint) {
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
  Color hub = paint.ink;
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
  write(*m_ringLetter, letter, 28.0F, paint.ink, cx, cy);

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
      circle(*m_ringPick, x, y, Tokens::spaceP20 * s, paint.on, false);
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
    write(*m_ringSigns[i], sign, kLetterSize, picked ? paint.onInk : paint.ink, x, y);
  }
}
