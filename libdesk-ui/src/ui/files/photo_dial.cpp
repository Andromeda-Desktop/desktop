#include "ui/files/photo_dial.h"

#include "core/input/input_codes.h"
#include "core/input/key_symbols.h"
#include "core/input/pointer_axis.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/texture_shader_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/files/photo_shader.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <string_view>
#include <utility>

using namespace photo_dial;

namespace {
  const Color kWhite{1.0F, 1.0F, 1.0F, 1.0F};
  const Color kDark{0.0F, 0.0F, 0.0F, 0.4F}; // around the white ring, for a white photo
  constexpr float kRing = 36.0F;
  constexpr float kRingOut = 2.0F;    // how far the ring stands over the strip
  constexpr float kPerDegree = 9.0F;  // the ruler, px
  constexpr float kInk = 32.0F;       // a round of colour
  constexpr float kNeedle = 3.0F;     // the line in the middle of the ruler
  constexpr float kTick = 1.5F;
  constexpr float kValueW = 36.0F;    // room for "−45.0°", so the ruler stays put
  constexpr auto kDoubleClick = std::chrono::milliseconds(400);

  // A line that grows from left to right.
  constexpr std::string_view kWedge = R"(
precision highp float;
uniform float u_width;
uniform float u_height;
uniform float u_inset;
uniform float u_thin;
uniform float u_thick;
uniform float u_r;
uniform float u_g;
uniform float u_b;
uniform float u_a;
uniform float u_opacity;
uniform sampler2D u_texture;
varying vec2 v_texcoord;
void main() {
  vec2 at = (v_texcoord - vec2(0.0, 0.5)) * vec2(u_width, u_height);
  float right = u_width - u_inset - u_thick;
  float t = clamp((at.x - u_inset) / max(right - u_inset, 1.0), 0.0, 1.0);
  float half_height = mix(u_thin, u_thick, t);
  float end = max(max(u_inset - at.x, at.x - right), 0.0);
  float distance = length(vec2(end, at.y)) - half_height;
  float a = clamp(0.5 - distance, 0.0, 1.0) * u_a * u_opacity;
  gl_FragColor = vec4(vec3(u_r, u_g, u_b) * a, a);
}
)";

  ColorSpec role(ColorRole r, float alpha = 1.0F) { return colorSpecFromRole(r, alpha); }
  float corner(float s) { return Style::scaledRadius(Tokens::radiusR8, s); }

  std::string signedText(float v, int digits, std::string_view unit) {
    const float shown = std::abs(v);
    const std::string number = std::format("{:.{}f}", shown, digits);
    if (number.find_first_of("123456789") == std::string::npos) {
      return {};
    }
    return std::format("{}{}{}", v > 0.0F ? "+" : "−", number, unit);
  }

  void place(Node* n, float x, float y, float w, float h) {
    n->setPosition(x, y);
    n->setSize(w, h);
  }

  void geometry(std::string& out, const Node* n, const std::string& id, float x, float y) {
    float sx = 0.0F;
    float sy = 0.0F;
    Node::mapToScene(n, x, y, sx, sy);
    out += std::format("photo-edit {} {} {}\n", id, static_cast<int>(sx), static_cast<int>(sy));
  }

  float aspectOf(const TextureHandle& t) { return static_cast<float>(t.width) / static_cast<float>(std::max(1, t.height)); }
} // namespace

PhotoDial::PhotoDial(float scale, Look look) : m_s(scale), m_look(std::move(look)) {
  const bool ruler = m_look.sweep == nullptr && !m_look.wedge;
  addChild(ui::label({.out = &m_name, .text = m_look.name, .fontSize = Style::fontSizeCaption * m_s,
                      .fontWeight = FontWeight::SemiBold, .color = role(ruler ? ColorRole::Label2 : ColorRole::Label1), .maxLines = 1}));
  addChild(ui::label({.out = &m_text, .fontSize = Style::fontSizeCaption * m_s, .fontWeight = FontWeight::Medium,
                      .color = role(ColorRole::Label2), .maxLines = 1}));
  if (ruler) {
    auto ticks = std::make_unique<Node>();
    ticks->setClipChildren(true);
    ticks->setHitTestVisible(false);
    m_ticks = addChild(std::move(ticks));
    m_mark = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::AccentText), .radius = kNeedle * m_s / 2.0F})));
  } else {
    if (m_look.wedge) {
      m_plate = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::Fill1), .radius = corner(m_s)})));
      for (Label*& letter : m_letters) {
        addChild(ui::label({.out = &letter, .text = std::string("A"), .fontSize = (&letter == &m_letters[0] ? Style::fontSizeCaption : Style::fontSizeCaption * 2.0F) * m_s,
                            .fontWeight = FontWeight::SemiBold, .color = role(ColorRole::Label1), .maxLines = 1}));
      }
    }
    m_strip = static_cast<TextureShaderNode*>(addChild(std::make_unique<TextureShaderNode>()));
    if (m_look.wedge) {
      m_strip->setFragment(kWedge);
    }
    m_mark = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::Label3), .radius = Tokens::spaceP2 * m_s})));
    m_shade = static_cast<Box*>(addChild(ui::box({.radius = corner(m_s) + ((kRingOut + 1.0F) * m_s)})));
    m_shade->setBorder(kDark, m_s);
    m_ring = static_cast<Box*>(addChild(ui::box({.radius = corner(m_s) + (kRingOut * m_s)})));
    m_ring->setBorder(kWhite, kRingOut * m_s);
  }
  auto area = std::make_unique<InputArea>();
  area->setFocusable(true);
  area->setCursorShape(ruler ? CursorShape::EwResize : CursorShape::Pointer);
  area->setOnPress([this](const InputArea::PointerData& d) {
    if (m_enabled && d.button == BTN_LEFT) {
      press(d.localX + m_area->x(), d.pressed);
    }
  });
  area->setOnMotion([this](const InputArea::PointerData& d) {
    if (m_held) {
      drag(d.localX + m_area->x());
    }
  });
  area->setOnCancel([this] {
    if (std::exchange(m_held, false) && onEnd) {
      onEnd();
    }
  });
  area->setOnAxisHandler([this](const InputArea::PointerData& d) {
    if (!m_enabled || d.axis != PointerAxis::Vertical || d.scrollSteps() == 0.0F) {
      return false;
    }
    stepBy(-d.scrollSteps());
    return true;
  });
  area->setOnFocusGain([this] { syncRing(); });
  area->setOnFocusLoss([this] { syncRing(); });
  area->setOnFocusVisibleChange([this] { syncRing(); });
  m_area = static_cast<InputArea*>(addChild(std::move(area)));
  setAccessible({.role = AccessibleRole::Slider, .name = m_look.name});
  accessibleState().setValue = [this](double v) {
    if (m_enabled && onStep) {
      onStep(this, clamped(static_cast<float>(v) / m_look.shown));
    }
  };
  show(0.0F);
}

bool PhotoDial::focused() const { return m_area->focused(); }

void PhotoDial::setEnabled(bool enabled) {
  m_enabled = enabled;
  m_area->setEnabled(enabled);
  accessibleState().disabled = !enabled;
  setOpacity(Style::enabledOpacity(enabled));
}

void PhotoDial::show(float value) {
  m_value = value;
  std::string text = !centred() ? std::format("{:.0f}", value * m_look.shown) : signedText(value * m_look.shown, m_look.digits, m_look.unit);
  if (text.empty() && m_strip == nullptr) {
    text = "0" + m_look.unit; // the ruler alone says where it stands
  }
  m_text->setText(text);
  accessibleState().value = AccessibleValue{.current = value * m_look.shown, .minimum = m_look.least * m_look.shown,
                                            .maximum = m_look.reach * m_look.shown, .step = m_look.step * m_look.shown};
  markLayoutDirty();
}

void PhotoDial::setWedge(const std::string& name, float least, float reach, float rest, bool letters) {
  m_look.name = name;
  m_look.least = least;
  m_look.reach = reach;
  m_look.rest = rest;
  m_name->setText(name);
  accessibleState().name = name;
  for (Label* letter : m_letters) {
    letter->setVisible(letters);
  }
  markLayoutDirty();
}

void PhotoDial::setPicture(TextureHandle picture, TextureId beyond, float top) {
  if (m_strip != nullptr) {
    m_strip->setTexture(picture.id); // a wedge only needs any texture to be drawn at all
    if (m_look.wedge) {
      return;
    }
    photo_shader::setUp(*m_strip, aspectOf(picture));
    photo_shader::setBeyond(*m_strip, beyond, top);
  }
}

void PhotoDial::setGrade(const photo_edit::Grade& grade) {
  if (m_strip != nullptr && !m_look.wedge) {
    photo_shader::setGrade(*m_strip, grade, m_look.sweep, kRing * m_s / 2.0F);
  }
}

bool PhotoDial::key(std::uint32_t sym) {
  if (!m_enabled) {
    return false;
  }
  if (KeySymbol::isLeft(sym) || KeySymbol::isDown(sym)) {
    stepBy(-1.0F);
  } else if (KeySymbol::isRight(sym) || KeySymbol::isUp(sym)) {
    stepBy(1.0F);
  } else if (KeySymbol::isPageDown(sym)) {
    stepBy(-10.0F);
  } else if (KeySymbol::isPageUp(sym)) {
    stepBy(10.0F);
  } else if (KeySymbol::isHome(sym)) {
    stepTo(m_look.least);
  } else if (KeySymbol::isEnd(sym)) {
    stepTo(m_look.reach);
  } else if (KeySymbol::isBackspaceOrDelete(sym)) {
    stepTo(m_look.rest);
  } else {
    return false;
  }
  return true;
}

void PhotoDial::appendGeometry(std::string& out) const { geometry(out, this, m_look.id, markX(), m_body.y + (m_body.height / 2.0F)); }

void PhotoDial::doArrange(Renderer& renderer, const LayoutRect& rect) {
  setPosition(rect.x, rect.y);
  setSize(rect.width, rect.height);
  doLayout(renderer);
}

void PhotoDial::doLayout(Renderer& renderer) {
  const float w = width();
  const float s = m_s;
  if (m_strip == nullptr) {
    // Name, ruler and value on one line.
    const float h = height();
    const float gap = Tokens::spaceP12 * s;
    const LayoutSize name = m_name->Node::measure(renderer, LayoutConstraints::available(w / 2.0F, h));
    const LayoutSize text = m_text->Node::measure(renderer, LayoutConstraints::available(w, h));
    m_name->arrange(renderer, {.x = gap, .y = std::round((h - name.height) / 2.0F), .width = name.width, .height = name.height});
    m_text->arrange(renderer, {.x = w - gap - text.width, .y = std::round((h - text.height) / 2.0F), .width = text.width, .height = text.height});
    const float left = gap + name.width + gap;
    m_body = {.x = left, .y = 0.0F, .width = std::max(1.0F, w - left - (kValueW * s) - gap - gap), .height = h};
    place(m_ticks, m_body.x, 0.0F, m_body.width, h);
    layoutTicks(m_body.width, h);
    place(m_mark, std::round(markX() - (kNeedle * s / 2.0F)), 6.0F * s, kNeedle * s, h - (12.0F * s));
    place(m_area, 0.0F, 0.0F, w, h);
    syncRing();
    return;
  }
  const float headH = kHead * s;
  const float pad = Tokens::spaceP2 * s;
  const LayoutSize text = m_text->Node::measure(renderer, LayoutConstraints::available(w, headH));
  m_text->arrange(renderer, {.x = w - text.width - pad, .y = 0.0F, .width = text.width, .height = headH});
  const float nameW = std::max(0.0F, w - text.width - (12.0F * s));
  const LayoutSize name = m_name->Node::measure(renderer, LayoutConstraints::available(nameW, headH));
  m_name->arrange(renderer, {.x = pad, .y = 0.0F, .width = std::min(nameW, name.width), .height = headH});
  m_body = {.x = 0.0F, .y = (kHead + kGap) * s, .width = w, .height = kBody * s};
  place(m_strip, 0.0F, m_body.y, w, m_body.height);
  photo_shader::setShape(*m_strip, corner(s));
  if (m_plate != nullptr) {
    const bool letters = m_letters[0]->visible();
    place(m_plate, 0.0F, m_body.y, w, m_body.height);
    const Color line = resolveColorSpec(role(ColorRole::Label1, letters ? 0.3F : 0.6F));
    m_strip->setUniform("u_r", line.r);
    m_strip->setUniform("u_g", line.g);
    m_strip->setUniform("u_b", line.b);
    m_strip->setUniform("u_a", line.a);
    m_strip->setUniform("u_inset", (letters ? 40.0F : 18.0F) * s);
    m_strip->setUniform("u_thin", 0.5F * s);
    m_strip->setUniform("u_thick", (letters ? 3.0F : 8.0F) * s);
    float at = 14.0F * s;
    for (Label* letter : m_letters) {
      const LayoutSize size = letter->Node::measure(renderer, LayoutConstraints::available(w, m_body.height));
      const float half = size.width / 2.0F;
      letter->arrange(renderer, {.x = at - half + (letter == m_letters[0] ? Tokens::spaceP4 * s : -Tokens::spaceP8 * s), .y = m_body.y + ((m_body.height - size.height) / 2.0F), .width = size.width, .height = size.height});
      at = w - (14.0F * s);
    }
  }
  m_mark->setVisible(centred());
  place(m_mark, (w / 2.0F) - pad, m_body.y - (6.0F * s), 4.0F * s, 4.0F * s);
  const float out = kRingOut * s;
  const float x = markX() - (kRing * s / 2.0F);
  place(m_ring, x, m_body.y - out, kRing * s, m_body.height + (2.0F * out));
  place(m_shade, x - s, m_body.y - out - s, (kRing + 2.0F) * s, m_body.height + (2.0F * (out + s)));
  place(m_area, 0.0F, m_body.y - (4.0F * s), w, m_body.height + (8.0F * s));
  syncRing();
}

float PhotoDial::clamped(float v) const { return std::clamp(v, m_look.least, m_look.reach); }

float PhotoDial::markX() const {
  const float half = kRing * m_s / 2.0F;
  return m_strip == nullptr ? m_body.x + (m_body.width / 2.0F)
                            : half + ((m_value - m_look.least) * perUnit());
}

float PhotoDial::perUnit() const {
  return m_strip == nullptr ? kPerDegree * m_s : std::max(1.0F, m_body.width - (kRing * m_s)) / (m_look.reach - m_look.least);
}

void PhotoDial::press(float x, bool pressed) {
  if (!pressed) {
    if (std::exchange(m_held, false) && onEnd) {
      onEnd();
    }
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - m_pressedAt < kDoubleClick && std::abs(x - m_pressX) < 4.0F * m_s) {
    m_pressedAt = {};
    stepTo(m_look.rest);
    return;
  }
  m_pressedAt = now;
  m_held = true;
  m_pressX = x;
  m_pressValue = m_value;
  if (onBegin) {
    onBegin();
  }
  if (m_strip != nullptr && std::abs(x - markX()) > kRing * m_s / 2.0F) {
    m_pressValue = m_look.least + ((x - (kRing * m_s / 2.0F)) / perUnit()); // a press on the strip brings the ring there
    drag(x);
  }
}

void PhotoDial::drag(float x) {
  // The ruler's own marks follow the pointer, so the value goes the other way.
  const bool ruler = m_strip == nullptr;
  float v = m_pressValue + ((ruler ? m_pressX - x : x - m_pressX) / perUnit());
  if (std::abs(v - m_look.rest) < (ruler ? 0.25F : 0.03F)) {
    v = m_look.rest; // as taken is easy to find again
  }
  const float fine = ruler ? 10.0F : 100.0F;
  if (onChange) {
    onChange(clamped(std::round(v * fine) / fine) + 0.0F);
  }
}

void PhotoDial::stepBy(float steps) { stepTo(std::round((m_value + (steps * m_look.step)) * 1000.0F) / 1000.0F); }

void PhotoDial::stepTo(float v) {
  if (onStep) {
    onStep(this, clamped(v) + 0.0F);
  }
}

void PhotoDial::layoutTicks(float w, float h) {
  const float gap = kPerDegree * m_s;
  const auto around = static_cast<int>(w / 2.0F / gap) + 1;
  const auto wanted = static_cast<std::size_t>((around * 2) + 1);
  while (m_tickBoxes.size() < wanted) {
    m_tickBoxes.push_back(static_cast<Box*>(m_ticks->addChild(ui::box({.radius = kTick * m_s / 2.0F}))));
  }
  const int middle = static_cast<int>(std::lround(m_value));
  for (std::size_t i = 0; i < m_tickBoxes.size(); ++i) {
    const int degree = middle - around + static_cast<int>(i);
    const float x = (w / 2.0F) + ((static_cast<float>(degree) - m_value) * gap);
    const bool shown = i < wanted && x > 2.0F && x < w - 2.0F && std::abs(degree) <= static_cast<int>(m_look.reach);
    m_tickBoxes[i]->setVisible(shown);
    if (!shown) {
      continue;
    }
    const bool tall = degree % 5 == 0;
    const float height = (tall ? 12.0F : 6.0F) * m_s;
    const float out = std::abs(x - (w / 2.0F)) / (w / 2.0F);
    m_tickBoxes[i]->setFill(role(ColorRole::Label1, (tall ? 0.7F : 0.4F) * (1.0F - (out * out * 0.85F))));
    place(m_tickBoxes[i], x - (kTick * m_s / 2.0F), (h - height) / 2.0F, kTick * m_s, height);
  }
}

void PhotoDial::syncRing() {
  const bool ruler = m_strip == nullptr;
  m_focus.sync(*this, m_enabled && FocusRing::wanted(m_area),
               {.x = 0.0F, .y = ruler ? 0.0F : m_body.y, .width = width(), .height = ruler ? height() : m_body.height,
                .radius = ruler ? height() / 2.0F : corner(m_s)});
}

PhotoTile::PhotoTile(float scale, Look look, std::function<void()> onPress)
    : m_s(scale), m_look(std::move(look)), m_onPress(std::move(onPress)) {
  addChild(ui::label({.out = &m_name, .text = m_look.name, .fontSize = Style::fontSizeCaption * m_s,
                      .fontWeight = FontWeight::Medium, .color = role(ColorRole::Label2), .maxLines = 1}));
  m_plate = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::Fill1), .radius = corner(m_s)})));
  if (m_look.ink) {
    const auto part = [&](int shift) { return static_cast<float>((*m_look.ink >> shift) & 255) / 255.0F; };
    m_plate->setFill(Color{part(16), part(8), part(0), 1.0F});
    m_plate->setBorder(role(ColorRole::Label1, 0.2F), std::max(1.0F, m_s / 2.0F));
    m_plate->setRadius(kInk * m_s / 2.0F);
  } else if (!m_look.glyph.empty()) {
    auto glyph = std::make_unique<Glyph>();
    glyph->setGlyph(m_look.glyph);
    glyph->setGlyphSize(Tokens::sizeSymbolL * m_s);
    glyph->setColor(role(ColorRole::Label1));
    m_glyph = static_cast<Glyph*>(addChild(std::move(glyph)));
    m_glyph->setScale(m_look.flipped ? -1.0F : 1.0F, 1.0F);
  } else if (m_look.frameW > 0.0F) {
    auto frame = std::make_unique<Flex>();
    frame->setFill(clearColorSpec());
    frame->setBorder(role(ColorRole::Label1), Tokens::spaceP2 * m_s);
    frame->setRadius(Style::scaledRadius(Tokens::radiusR4, m_s));
    if (m_look.dashed) {
      frame->setBorderDash(4.0F * m_s, 3.0F * m_s);
    }
    m_frame = static_cast<Flex*>(addChild(std::move(frame)));
  } else {
    m_picture = static_cast<TextureShaderNode*>(addChild(std::make_unique<TextureShaderNode>()));
  }
  m_ring = static_cast<Box*>(addChild(ui::box({.radius = (m_look.ink ? kInk * m_s / 2.0F : corner(m_s)) + (Tokens::spaceP4 * m_s)})));
  m_ring->setBorder(role(ColorRole::AccentText), Tokens::spaceP2 * m_s);
  auto area = std::make_unique<InputArea>();
  area->setFocusable(true);
  area->setCursorShape(CursorShape::Pointer);
  if (!m_look.tip.empty()) {
    area->setTooltip(m_look.tip);
  }
  area->setOnClick([this](const InputArea::PointerData& d) {
    if (m_enabled && d.button == BTN_LEFT) {
      m_onPress();
    }
  });
  for (const auto& set : {&InputArea::setOnFocusGain, &InputArea::setOnFocusLoss, &InputArea::setOnFocusVisibleChange}) {
    ((*area).*set)([this] { sync(); });
  }
  area->setOnEnter([this](const InputArea::PointerData&) { sync(); });
  area->setOnLeave([this] { sync(); });
  m_area = static_cast<InputArea*>(addChild(std::move(area)));
  setAccessible({.role = m_look.choice ? AccessibleRole::RadioButton : AccessibleRole::Button, .name = m_look.spoken.empty() ? m_look.name : m_look.spoken, .actionName = "press"});
  sync();
}

bool PhotoTile::focused() const { return m_area->focused(); }

void PhotoTile::activate() {
  if (m_enabled) {
    m_onPress();
  }
}

void PhotoTile::setEnabled(bool enabled) {
  m_enabled = enabled;
  m_area->setEnabled(enabled);
  accessibleState().disabled = !enabled;
  setOpacity(Style::enabledOpacity(enabled));
}

void PhotoTile::setOn(bool on) {
  if (m_on != on) {
    m_on = on;
    m_name->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Medium);
    sync();
    markLayoutDirty();
  }
}

void PhotoTile::setName(const std::string& name) {
  if (m_look.name != name) {
    m_look.name = name;
    m_name->setText(name);
    accessibleState().name = name;
    markLayoutDirty();
  }
}

void PhotoTile::setFrame(float width, float height) {
  m_look.frameW = width;
  m_look.frameH = height;
  markLayoutDirty();
}

void PhotoTile::setPicture(TextureHandle picture) {
  if (m_picture != nullptr) {
    m_picture->setTexture(picture.id);
    photo_shader::setUp(*m_picture, aspectOf(picture));
  }
}

void PhotoTile::setGrade(const photo_edit::Grade& grade) {
  if (m_picture != nullptr) {
    photo_shader::setGrade(*m_picture, grade);
  }
}

void PhotoTile::appendGeometry(std::string& out) const {
  geometry(out, this, m_look.id, width() / 2.0F, (kHead + kGap + (kBody / 2.0F)) * m_s);
}

void PhotoTile::doArrange(Renderer& renderer, const LayoutRect& rect) {
  setPosition(rect.x, rect.y);
  setSize(rect.width, rect.height);
  doLayout(renderer);
}

void PhotoTile::doLayout(Renderer& renderer) {
  const float w = width();
  const float headH = kHead * m_s;
  const float top = (kHead + kGap) * m_s;
  const float h = kBody * m_s;
  // A name a little wider than its tile may use the gap beside it.
  const LayoutSize name = m_name->Node::measure(renderer, LayoutConstraints::available(w + (Tokens::spaceP16 * m_s), headH));
  m_name->arrange(renderer, {.x = std::round((w - name.width) / 2.0F), .y = 0.0F, .width = name.width, .height = headH});
  const float out = Tokens::spaceP4 * m_s;
  if (m_look.ink) {
    const float round = kInk * m_s;
    const float x = std::round((w - round) / 2.0F);
    const float y = std::round(top + ((h - round) / 2.0F));
    place(m_plate, x, y, round, round);
    place(m_ring, x - out, y - out, round + out + out, round + out + out);
  } else {
    place(m_plate, 0.0F, top, w, h);
    place(m_ring, -out, top - out, w + out + out, h + out + out);
  }
  if (m_picture != nullptr) {
    place(m_picture, 0.0F, top, w, h);
    photo_shader::setShape(*m_picture, corner(m_s));
  }
  if (m_glyph != nullptr) {
    const LayoutSize g = m_glyph->Node::measure(renderer, LayoutConstraints::available(w, h));
    m_glyph->arrange(renderer, {.x = std::round((w - g.width) / 2.0F), .y = std::round(top + ((h - g.height) / 2.0F)), .width = g.width, .height = g.height});
  }
  if (m_frame != nullptr) {
    const float fw = std::round(m_look.frameW * m_s);
    const float fh = std::round(m_look.frameH * m_s);
    m_frame->setPosition(std::round((w - fw) / 2.0F), std::round(top + ((h - fh) / 2.0F)));
    m_frame->setSize(fw, fh);
    m_frame->layout(renderer);
  }
  place(m_area, 0.0F, 0.0F, w, height());
  sync();
}

void PhotoTile::sync() {
  m_ring->setVisible(m_on);
  if (!m_look.ink) {
    m_plate->setFill(role(m_area != nullptr && m_area->hovered() ? ColorRole::Fill2 : ColorRole::Fill1));
  }
  m_name->setColor(role(m_on ? ColorRole::Label1 : ColorRole::Label2));
  if (m_area != nullptr) {
    accessibleState().checked = m_look.choice ? std::optional(m_on) : std::nullopt;
    // The focus ring stands outside the ring that says "on".
    const float out = m_on ? Tokens::spaceP4 * m_s : 0.0F;
    m_focus.sync(*this, m_enabled && FocusRing::wanted(m_area),
                 {.x = -out, .y = ((kHead + kGap) * m_s) - out, .width = width() + out + out, .height = (kBody * m_s) + out + out,
                  .radius = corner(m_s) + out});
  }
}
