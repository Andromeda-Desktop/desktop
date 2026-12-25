#include "ui/files/photo_editor.h"

#include "core/input/input_codes.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/pointer_axis.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <utility>
#include <xkbcommon/xkbcommon.h>

using photo_edit::Grip;
using photo_edit::Recipe;

namespace {
  constexpr Logger kLog("photo-editor");
  // The Gallery's own capsules (file_gallery.cpp).
  constexpr float kCapsuleAlpha = 0.56F;
  const float& kCapsuleH = Tokens::spaceP40;
  const float& kEdge = Tokens::spaceP16;

  constexpr float kOutside = 0.32F; // what the crop leaves out stays readable, so it can be brought back
  const Color kWhite{1.0F, 1.0F, 1.0F, 1.0F};
  const Color kLine{1.0F, 1.0F, 1.0F, 0.75F};
  const Color kGrid{1.0F, 1.0F, 1.0F, 0.55F};
  const Color kDark{0.0F, 0.0F, 0.0F, 0.4F}; // around the white marks, for a white photo
  const Color kChip{0.08F, 0.08F, 0.1F, 0.72F};

  constexpr float kMark = 24.0F;     // a corner's arm and a side's bar
  constexpr float kMarkLine = 4.0F;
  constexpr float kReach = 16.0F;    // how far from its line a side can be caught
  constexpr float kCellMin = 124.0F; // below this the four controls stand two by two
  constexpr float kDialH = 56.0F;    // name 16, gap 8, control 32
  constexpr float kDialTop = 24.0F;
  constexpr float kDialBody = 32.0F;
  constexpr float kPerDegree = 12.0F; // the ruler, px
  constexpr float kNeedle = 3.0F;     // the line in the middle of the ruler
  constexpr float kTick = 1.5F;
  constexpr int kSlices = 9;
  constexpr float kRing = 32.0F;
  constexpr auto kDoubleClick = std::chrono::milliseconds(400);
  constexpr auto kSameStep = std::chrono::milliseconds(1200); // key presses this close together undo as one

  ColorSpec role(ColorRole r, float alpha = 1.0F) { return colorSpecFromRole(r, alpha); }

  std::unique_ptr<Flex> capsule(float s, float radius) {
    auto c = std::make_unique<Flex>();
    c->setDirection(FlexDirection::Horizontal);
    c->setAlign(FlexAlign::Center);
    c->setFill(role(ColorRole::Popover, kCapsuleAlpha));
    c->setBorder(role(ColorRole::Stroke), std::max(1.0F, s / 2.0F));
    c->setRadius(radius);
    return c;
  }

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
} // namespace

// One of the four controls: a name, its value, and either a ruler that slides under a fixed mark (straighten) or the
// photo itself in nine lights with a ring on the one in use.
class PhotoEditor::Dial final : public Node {
public:
  struct Look {
    std::string id;
    std::string name;
    bool ruler = false;
    float reach = 1.0F; // -reach to reach
    float step = 0.02F;
    int digits = 0;
    float shown = 100.0F; // the value's text is value * shown
    std::string unit;
  };

  std::function<void()> onBegin;
  std::function<void(float)> onChange;
  std::function<void()> onEnd;
  std::function<void(const void*, float)> onStep; // one key press or wheel notch, by the new value

  Dial(float scale, Look look) : m_s(scale), m_look(std::move(look)) {
    addChild(ui::label({.out = &m_name, .text = m_look.name, .fontSize = Style::fontSizeCaption * m_s,
                        .fontWeight = FontWeight::SemiBold, .color = role(ColorRole::Label1), .maxLines = 1}));
    addChild(ui::label({.out = &m_text, .fontSize = Style::fontSizeCaption * m_s, .fontWeight = FontWeight::Medium,
                        .color = role(ColorRole::Label2), .maxLines = 1}));
    const float radius = Style::scaledRadius(Tokens::radiusR8, m_s);
    if (m_look.ruler) {
      m_plate = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::Fill1), .radius = radius})));
      auto ticks = std::make_unique<Node>();
      ticks->setClipChildren(true);
      ticks->setHitTestVisible(false);
      m_ticks = addChild(std::move(ticks));
      m_mark = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::AccentText), .radius = kNeedle * m_s / 2.0F})));
    } else {
      auto strip = std::make_unique<Image>();
      strip->setRadius(radius);
      strip->setFit(ImageFit::Stretch);
      m_strip = static_cast<Image*>(addChild(std::move(strip)));
      m_mark = static_cast<Box*>(addChild(ui::box({.fill = role(ColorRole::Label3), .radius = Tokens::spaceP2 * m_s})));
      m_shade = static_cast<Box*>(addChild(ui::box({.radius = radius + (Tokens::spaceP2 * m_s)})));
      m_shade->setBorder(kDark, m_s);
      m_ring = static_cast<Box*>(addChild(ui::box({.radius = radius + m_s})));
      m_ring->setBorder(kWhite, 2.0F * m_s);
    }
    auto area = std::make_unique<InputArea>();
    area->setFocusable(true);
    area->setCursorShape(m_look.ruler ? CursorShape::EwResize : CursorShape::Pointer);
    area->setOnPress([this](const InputArea::PointerData& d) { press(d); });
    area->setOnMotion([this](const InputArea::PointerData& d) {
      if (m_held) {
        drag(d.localX);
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

  [[nodiscard]] const Look& look() const { return m_look; }
  [[nodiscard]] bool focused() const { return m_area->focused(); }

  void setEnabled(bool enabled) {
    m_enabled = enabled;
    m_area->setEnabled(enabled);
    accessibleState().disabled = !enabled;
    setOpacity(Style::enabledOpacity(enabled));
  }

  void show(float value) {
    m_value = value;
    m_text->setText(signedText(value * m_look.shown, m_look.digits, m_look.unit));
    accessibleState().value = AccessibleValue{.current = value * m_look.shown, .minimum = -m_look.reach * m_look.shown,
                                              .maximum = m_look.reach * m_look.shown, .step = m_look.step * m_look.shown};
    markLayoutDirty();
  }

  bool key(std::uint32_t sym) {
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
      stepTo(-m_look.reach);
    } else if (KeySymbol::isEnd(sym)) {
      stepTo(m_look.reach);
    } else if (KeySymbol::isBackspaceOrDelete(sym)) {
      stepTo(0.0F);
    } else {
      return false;
    }
    return true;
  }

  // The middle of the photo in nine steps of this control's own setting; `slice` is one of them, `w` x `h`.
  void setSlices(Renderer& renderer, const photo_edit::Picture& slice) {
    if (m_strip == nullptr || slice.rgba.empty()) {
      return;
    }
    const auto w = static_cast<std::size_t>(slice.width);
    const auto h = static_cast<std::size_t>(slice.height);
    std::vector<std::uint8_t> all(w * h * kSlices * 4);
    std::vector<std::uint8_t> lit(w * h * 4);
    for (std::size_t i = 0; i < kSlices; ++i) {
      const float v = (static_cast<float>(i) / (kSlices - 1) * 2.0F) - 1.0F;
      const auto table = photo_edit::light(m_look.id == "brightness" ? v : 0.0F, m_look.id == "contrast" ? v : 0.0F,
                                           m_look.id == "warmth" ? v : 0.0F);
      photo_edit::applyLight(slice.rgba.data(), lit.data(), w * h, table);
      for (std::size_t y = 0; y < h; ++y) {
        std::copy_n(lit.data() + (y * w * 4), w * 4, all.data() + (((y * w * kSlices) + (i * w)) * 4));
      }
    }
    m_strip->setSourceRaw(renderer, all.data(), all.size(), slice.width * kSlices, slice.height, slice.width * kSlices * 4,
                          PixmapFormat::RGBA);
  }

  void appendGeometry(std::string& out) const {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(this, markX(), (kDialTop + (kDialBody / 2.0F)) * m_s, x, y);
    out += std::format("photo-edit {} {} {}\n", m_look.id, static_cast<int>(x), static_cast<int>(y));
  }

protected:
  void doArrange(Renderer& renderer, const LayoutRect& rect) override {
    setPosition(rect.x, rect.y);
    setSize(rect.width, rect.height);
    doLayout(renderer);
  }

  void doLayout(Renderer& renderer) override {
    const float w = width();
    const float headH = 16.0F * m_s;
    const LayoutSize text = m_text->Node::measure(renderer, LayoutConstraints::available(w, headH));
    m_text->arrange(renderer, {.x = w - text.width - (Tokens::spaceP2 * m_s), .y = 0.0F, .width = text.width, .height = headH});
    const float nameW = std::max(0.0F, w - text.width - (12.0F * m_s));
    const LayoutSize name = m_name->Node::measure(renderer, LayoutConstraints::available(nameW, headH));
    m_name->arrange(renderer, {.x = Tokens::spaceP2 * m_s, .y = 0.0F, .width = std::min(nameW, name.width), .height = headH});
    const float top = kDialTop * m_s;
    const float h = kDialBody * m_s;
    if (m_look.ruler) {
      place(m_plate, 0.0F, top, w, h);
      place(m_ticks, 0.0F, top, w, h);
      layoutTicks(w, h);
      place(m_mark, std::round((w - (kNeedle * m_s)) / 2.0F), top + (4.0F * m_s), kNeedle * m_s, h - (8.0F * m_s));
    } else {
      place(m_strip, 0.0F, top, w, h);
      m_strip->layout(renderer);
      place(m_mark, (w / 2.0F) - (2.0F * m_s), top - (6.0F * m_s), 4.0F * m_s, 4.0F * m_s);
      const float x = markX() - (kRing * m_s / 2.0F);
      place(m_ring, x, top - (2.0F * m_s), kRing * m_s, h + (4.0F * m_s));
      place(m_shade, x - m_s, top - (3.0F * m_s), (kRing + 2.0F) * m_s, h + (6.0F * m_s));
    }
    place(m_area, 0.0F, top - (4.0F * m_s), w, h + (8.0F * m_s));
    syncRing();
  }

private:
  [[nodiscard]] float clamped(float v) const { return std::clamp(v, -m_look.reach, m_look.reach); }

  // The middle of what a pointer takes hold of.
  [[nodiscard]] float markX() const {
    const float half = kRing * m_s / 2.0F;
    return m_look.ruler ? width() / 2.0F : half + ((width() - (2.0F * half)) * ((m_value / m_look.reach) + 1.0F) / 2.0F);
  }

  void press(const InputArea::PointerData& d) {
    if (!m_enabled || d.button != BTN_LEFT) {
      return;
    }
    if (!d.pressed) {
      if (std::exchange(m_held, false) && onEnd) {
        onEnd();
      }
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - m_pressedAt < kDoubleClick && std::abs(d.localX - m_pressX) < 4.0F * m_s) {
      m_pressedAt = {};
      stepTo(0.0F);
      return;
    }
    m_pressedAt = now;
    m_held = true;
    m_pressX = d.localX;
    m_pressValue = m_value;
    if (onBegin) {
      onBegin();
    }
    if (!m_look.ruler && std::abs(d.localX - markX()) > kRing * m_s / 2.0F) {
      m_pressValue = valueAt(d.localX); // a press on the strip brings the ring there
      drag(d.localX);
    }
  }

  [[nodiscard]] float perUnit() const {
    return m_look.ruler ? kPerDegree * m_s : std::max(1.0F, width() - (kRing * m_s)) / (2.0F * m_look.reach);
  }
  [[nodiscard]] float valueAt(float x) const { return (x - (width() / 2.0F)) / perUnit(); }

  void drag(float x) {
    // The ruler's own marks follow the pointer, so the value goes the other way.
    float v = m_pressValue + ((m_look.ruler ? m_pressX - x : x - m_pressX) / perUnit());
    if (std::abs(v) < (m_look.ruler ? 0.25F : 0.03F)) {
      v = 0.0F; // as taken is easy to find again
    }
    const float fine = m_look.ruler ? 10.0F : 100.0F;
    if (onChange) {
      onChange(clamped(std::round(v * fine) / fine) + 0.0F);
    }
  }

  void stepBy(float steps) { stepTo(std::round((m_value + (steps * m_look.step)) * 1000.0F) / 1000.0F); }
  void stepTo(float v) {
    if (onStep) {
      onStep(this, clamped(v) + 0.0F);
    }
  }

  void layoutTicks(float w, float h) {
    const float gap = kPerDegree * m_s / 2.0F; // every half degree
    const auto around = static_cast<int>(w / 2.0F / gap) + 1;
    const auto wanted = static_cast<std::size_t>((around * 2) + 1);
    while (m_tickBoxes.size() < wanted) {
      m_tickBoxes.push_back(static_cast<Box*>(m_ticks->addChild(ui::box({.radius = kTick * m_s / 2.0F}))));
    }
    const int middle = static_cast<int>(std::lround(m_value * 2.0F));
    for (std::size_t i = 0; i < m_tickBoxes.size(); ++i) {
      const int half = middle - around + static_cast<int>(i);
      const float x = (w / 2.0F) + (((static_cast<float>(half) / 2.0F) - m_value) * kPerDegree * m_s);
      const bool shown = i < wanted && x > 2.0F && x < w - 2.0F && std::abs(half) <= static_cast<int>(m_look.reach * 2.0F);
      m_tickBoxes[i]->setVisible(shown);
      if (!shown) {
        continue;
      }
      const bool tall = half % 10 == 0;
      const float height = (tall ? 16.0F : half % 2 == 0 ? 10.0F : 6.0F) * m_s;
      const float out = std::abs(x - (w / 2.0F)) / (w / 2.0F);
      m_tickBoxes[i]->setFill(role(ColorRole::Label1, (tall ? 0.95F : 0.5F) * (1.0F - (out * out * 0.85F))));
      place(m_tickBoxes[i], x - (kTick * m_s / 2.0F), h - (8.0F * m_s) - height, kTick * m_s, height);
    }
  }

  void syncRing() {
    m_focus.sync(*this, m_enabled && FocusRing::wanted(m_area),
                 {.x = 0.0F, .y = kDialTop * m_s, .width = width(), .height = kDialBody * m_s,
                  .radius = Style::scaledRadius(Tokens::radiusR8, m_s)});
  }

  float m_s;
  Look m_look;
  float m_value = 0.0F;
  bool m_enabled = true;
  bool m_held = false;
  float m_pressX = 0.0F;
  float m_pressValue = 0.0F;
  std::chrono::steady_clock::time_point m_pressedAt{};
  Label* m_name = nullptr;
  Label* m_text = nullptr;
  Box* m_plate = nullptr;
  Node* m_ticks = nullptr;
  std::vector<Box*> m_tickBoxes;
  Image* m_strip = nullptr;
  Box* m_mark = nullptr;
  Box* m_shade = nullptr;
  Box* m_ring = nullptr;
  InputArea* m_area = nullptr;
  FocusRing m_focus;
};

PhotoEditor::PhotoEditor(float scale, Host host, std::shared_ptr<Session> session)
    : m_scale(scale), m_host(std::move(host)), m_session(std::move(session)) {
  buildStage();
  buildTitle();
  buildTools();
  buildSave();
  buildDials();
  syncControls();
}

PhotoEditor::~PhotoEditor() {
  *m_alive = false;
  if (m_renderer != nullptr && m_texture.id != 0) {
    m_renderer->textureManager().unload(m_texture);
  }
}

LayoutRect PhotoEditor::stage(float width, float height, float s) {
  const float inner = width - (2.0F * (kEdge + Tokens::spaceP16) * s) - (3.0F * Tokens::spaceP24 * s);
  const bool two = inner / 4.0F < kCellMin * s;
  const float bar = (two ? (2.0F * kDialH) + Tokens::spaceP12 : kDialH) + (2.0F * Tokens::spaceP12);
  const float top = (kEdge + kCapsuleH + Tokens::spaceP24) * s;
  const float bottom = (kEdge + bar + Tokens::spaceP32) * s;
  const float side = std::min(Tokens::spaceP48 * s, width / 16.0F);
  return {.x = side, .y = top, .width = std::max(1.0F, width - side - side), .height = std::max(1.0F, height - top - bottom)};
}

void PhotoEditor::buildStage() {
  auto photoClip = std::make_unique<Node>();
  photoClip->setClipChildren(true);
  photoClip->setHitTestVisible(false);
  m_photoClip = addChild(std::move(photoClip));
  auto outside = std::make_unique<Image>();
  outside->setFit(ImageFit::Stretch);
  outside->setOpacity(kOutside);
  m_outside = static_cast<Image*>(m_photoClip->addChild(std::move(outside)));
  auto cropClip = std::make_unique<Node>();
  cropClip->setClipChildren(true);
  cropClip->setHitTestVisible(false);
  m_cropClip = addChild(std::move(cropClip));
  auto inside = std::make_unique<Image>();
  inside->setFit(ImageFit::Stretch);
  m_inside = static_cast<Image*>(m_cropClip->addChild(std::move(inside)));

  auto area = std::make_unique<InputArea>();
  area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT})); // no folder menu over an edit
  area->setFocusable(true);
  area->setAccessible({.role = AccessibleRole::Panel, .name = i18n::tr("desk.photo.crop")});
  area->setOnPress([this](const InputArea::PointerData& d) {
    if (d.button != BTN_LEFT || !live()) {
      return;
    }
    if (!d.pressed) {
      if (std::exchange(m_dragging, false)) {
        end();
      }
      return;
    }
    bool on = false;
    m_grip = gripAt(d.localX, d.localY, on);
    if (!on) {
      return;
    }
    m_dragging = true;
    m_pressX = d.localX;
    m_pressY = d.localY;
    begin();
  });
  area->setOnMotion([this](const InputArea::PointerData& d) {
    if (m_dragging) {
      Step next = m_from;
      const float least = Tokens::spaceP48 * m_scale / m_perPixel;
      next.recipe = photo_edit::dragged(m_from.recipe, m_session->size, m_grip, (d.localX - m_pressX) / m_perPixel,
                                        (d.localY - m_pressY) / m_perPixel, ratio(m_from), least);
      next.framed = next.recipe;
      change(next);
      return;
    }
    bool on = false;
    const Grip g = gripAt(d.localX, d.localY, on);
    CursorShape shape = CursorShape::Default;
    if (on && live()) {
      shape = g.x == 0 && g.y == 0 ? CursorShape::Move
              : g.y == 0           ? CursorShape::EwResize
              : g.x == 0           ? CursorShape::NsResize
              : g.x == g.y         ? CursorShape::NwseResize
                                   : CursorShape::NeswResize;
    }
    m_area->setCursorShape(shape);
  });
  area->setOnCancel([this] {
    if (std::exchange(m_dragging, false)) {
      end();
    }
  });
  const auto ring = [this] {
    m_cropRing->setVisible(FocusRing::wanted(m_area));
    refresh();
  };
  area->setOnFocusGain(ring);
  area->setOnFocusLoss(ring);
  area->setOnFocusVisibleChange(ring);
  m_area = static_cast<InputArea*>(addChild(std::move(area)));

  const auto line = [this](const Color& color) {
    auto box = ui::box({});
    box->setFill(color);
    box->setHitTestVisible(false);
    return static_cast<Box*>(addChild(std::move(box)));
  };
  m_frame = line(Color{0.0F, 0.0F, 0.0F, 0.0F});
  m_frame->setBorder(kLine, std::max(1.0F, std::round(m_scale)));
  for (Box*& g : m_grid) {
    g = line(kGrid);
  }
  for (std::size_t i = 0; i < m_marks.size(); ++i) {
    m_marks[i] = line(i < m_marks.size() / 2 ? kDark : kWhite);
  }
  m_cropRing = line(Color{0.0F, 0.0F, 0.0F, 0.0F});
  m_cropRing->setBorder(focusRingColorSpec(), Style::focusRingWidth);
  m_cropRing->setVisible(false);

  auto chip = std::make_unique<Flex>();
  chip->setDirection(FlexDirection::Horizontal);
  chip->setAlign(FlexAlign::Center);
  chip->setPadding(0.0F, Tokens::spaceP12 * m_scale);
  chip->setMinHeight(Tokens::spaceP24 * m_scale);
  chip->setMaxHeight(Tokens::spaceP24 * m_scale);
  chip->setRadius(Tokens::spaceP12 * m_scale);
  chip->setFill(kChip);
  chip->setHitTestVisible(false);
  auto text = ui::label({.out = &m_chipText, .fontSize = Style::fontSizeCaption * m_scale, .fontWeight = FontWeight::SemiBold, .maxLines = 1});
  text->setColor(kWhite);
  chip->addChild(std::move(text));
  m_chip = static_cast<Flex*>(addChild(std::move(chip)));
  m_chip->setVisible(false);
}

namespace {
  std::unique_ptr<Button> tool(Button** out, const char* glyph, std::string text, const std::string& tip, float s, std::function<void()> onClick) {
    const float side = Tokens::spaceP32 * s;
    const bool named = !text.empty();
    return ui::button({.out = out,
                       .text = named ? std::optional(std::move(text)) : std::nullopt,
                       .glyph = std::string(glyph),
                       .fontSize = named ? std::optional(Style::fontSizeBody * s) : std::nullopt,
                       .glyphSize = Tokens::sizeSymbol * s,
                       .variant = ButtonVariant::Ghost,
                       .tooltip = tip,
                       .minWidth = side,
                       .minHeight = side,
                       .maxHeight = side,
                       .paddingV = 0.0F,
                       .paddingH = named ? Tokens::spaceP12 * s : 0.0F,
                       .gap = Tokens::spaceP8 * s,
                       .radius = side / 2.0F,
                       .onClick = std::move(onClick)});
  }

  std::unique_ptr<Box> divider(float s) {
    return ui::box({.fill = role(ColorRole::Separator), .width = std::max(1.0F, std::round(s)), .height = Tokens::spaceP16 * s});
  }
} // namespace

void PhotoEditor::buildTitle() {
  const float s = m_scale;
  auto title = capsule(s, kCapsuleH * s / 2.0F);
  title->setPadding(0.0F, Tokens::spaceP4 * s);
  title->setMinHeight(kCapsuleH * s);
  title->setMaxHeight(kCapsuleH * s);
  title->addChild(tool(&m_cancel, "x", {}, i18n::tr("desk.photo.cancel"), s, [this] { m_host.ask(Ask::Cancel); }));
  auto text = std::make_unique<Flex>();
  text->setDirection(FlexDirection::Vertical);
  text->setJustify(FlexJustify::Center);
  text->setPadding(0.0F, Tokens::spaceP12 * s, 0.0F, Tokens::spaceP8 * s);
  text->addChild(ui::label({.out = &m_name, .fontSize = Style::fontSizeBody * s, .fontWeight = FontWeight::SemiBold,
                            .color = role(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
  text->addChild(ui::label({.out = &m_note, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::Medium,
                            .color = role(ColorRole::Label2), .maxLines = 1}));
  m_titleText = static_cast<Flex*>(title->addChild(std::move(text)));
  m_title = static_cast<Flex*>(addChild(std::move(title)));
}

void PhotoEditor::buildTools() {
  const float s = m_scale;
  auto tools = capsule(s, kCapsuleH * s / 2.0F);
  tools->setGap(Tokens::spaceP2 * s);
  tools->setPadding(0.0F, Tokens::spaceP4 * s);
  tools->setMinHeight(kCapsuleH * s);
  tools->setMaxHeight(kCapsuleH * s);
  tools->addChild(tool(&m_auto, "wand", i18n::tr("desk.photo.auto"), i18n::tr("desk.photo.auto-tip"), s, [this] { automatic(); }));
  tools->addChild(divider(s));
  tools->addChild(tool(&m_turn, "rotate-clockwise", {}, i18n::tr("desk.photo.turn"), s, [this] { turn(); }));
  tools->addChild(tool(&m_mirror, "flip-vertical", {}, i18n::tr("desk.photo.mirror"), s, [this] { mirror(); }));
  tools->addChild(tool(&m_shape, "aspect-ratio", i18n::tr("desk.photo.shape.free"), i18n::tr("desk.photo.shape.tip"), s, [this] { shapeMenu(); }));
  auto more = std::make_unique<Glyph>();
  more->setGlyph("chevron-down");
  more->setGlyphSize(Tokens::spaceP12 * s);
  more->setColor(role(ColorRole::Label2));
  m_shape->addChild(std::move(more));
  tools->addChild(divider(s));
  tools->addChild(tool(&m_beforeButton, "theme-mode", {}, i18n::tr("desk.photo.before"), s, {}));
  m_beforeButton->setOnPress([this](float, float, bool pressed) { before(pressed); });
  m_beforeButton->setOnLeave([this] { before(false); });
  tools->addChild(tool(&m_reset, "history", {}, i18n::tr("desk.photo.to-original"), s, [this] { reset(); }));
  m_tools = static_cast<Flex*>(addChild(std::move(tools)));
}

void PhotoEditor::buildSave() {
  const float s = m_scale;
  auto bar = std::make_unique<Flex>();
  bar->setDirection(FlexDirection::Horizontal);
  bar->setAlign(FlexAlign::Center);
  bar->setRadius(kCapsuleH * s / 2.0F);
  bar->setMinHeight(kCapsuleH * s);
  bar->setMaxHeight(kCapsuleH * s);
  bar->setFill(role(ColorRole::Accent));
  const ColorSpec ink = role(ColorRole::OnAccent);
  Button::ButtonPalette colors;
  colors.normal = {.bg = clearColorSpec(), .border = clearColorSpec(), .label = ink};
  colors.hover = {.bg = role(ColorRole::OnAccent, 0.14F), .border = clearColorSpec(), .label = ink};
  colors.pressed = {.bg = role(ColorRole::OnAccent, 0.22F), .border = clearColorSpec(), .label = ink};
  colors.disabled = colors.normal;
  const auto part = [&](Button** out, std::optional<std::string> text, std::optional<std::string> glyph, const std::string& tip, float padding, std::function<void()> onClick) {
    const auto size = text ? std::optional(Style::fontSizeBody * s) : std::nullopt;
    return ui::button({.out = out, .text = std::move(text), .glyph = std::move(glyph), .fontSize = size,
                       .glyphSize = Tokens::spaceP12 * s, .customPalette = colors, .tooltip = tip,
                       .minHeight = kCapsuleH * s, .maxHeight = kCapsuleH * s, .paddingV = 0.0F, .paddingH = padding,
                       .radius = kCapsuleH * s / 2.0F, .onClick = std::move(onClick)});
  };
  bar->addChild(part(&m_save, i18n::tr("desk.photo.save"), std::nullopt, i18n::tr("desk.photo.save-tip"), Tokens::spaceP16 * s, [this] { m_host.ask(Ask::Save); }));
  m_save->label()->setFontWeight(FontWeight::SemiBold);
  auto line = ui::box({.width = std::max(1.0F, std::round(s)), .height = Tokens::spaceP16 * s});
  line->setFill(role(ColorRole::OnAccent, 0.35F));
  m_saveLine = bar->addChild(std::move(line));
  bar->addChild(part(&m_saveMore, std::nullopt, std::string("chevron-down"), i18n::tr("desk.photo.save-more"), Tokens::spaceP12 * s, [this] { saveMenu(); }));
  m_saveBar = static_cast<Flex*>(addChild(std::move(bar)));
}

void PhotoEditor::buildDials() {
  const float s = m_scale;
  m_bar = static_cast<Flex*>(addChild(capsule(s, Style::scaledRadius(Tokens::radiusR16, s))));
  const std::array looks{
      Dial::Look{.id = "straighten", .name = i18n::tr("desk.photo.straighten"), .ruler = true, .reach = photo_edit::kMaxDegrees,
                 .step = 0.1F, .digits = 1, .shown = 1.0F, .unit = "°"},
      Dial::Look{.id = "brightness", .name = i18n::tr("desk.photo.brightness")},
      Dial::Look{.id = "contrast", .name = i18n::tr("desk.photo.contrast")},
      Dial::Look{.id = "warmth", .name = i18n::tr("desk.photo.warmth")},
  };
  static constexpr std::array<float Recipe::*, 4> kValue{&Recipe::degrees, &Recipe::brightness, &Recipe::contrast, &Recipe::warmth};
  for (std::size_t i = 0; i < looks.size(); ++i) {
    auto dial = std::make_unique<Dial>(s, looks[i]);
    const auto with = [this, i](Step step, float v) {
      if (i == 0) {
        step.recipe = framedAt(step, v);
      } else {
        step.recipe.*kValue[i] = v;
      }
      return step;
    };
    dial->onBegin = [this] { begin(); };
    dial->onChange = [this, with](float v) { change(with(m_session->now, v)); };
    dial->onEnd = [this] { end(); };
    dial->onStep = [this, with](const void* on, float v) {
      // Many presses of one key are one thing to undo.
      const auto now = std::chrono::steady_clock::now();
      const bool same = m_keyedOn == on && now - m_keyedAt < kSameStep;
      m_keyedOn = on;
      m_keyedAt = now;
      if (same) {
        change(with(m_session->now, v));
        syncControls();
      } else {
        once([&](const Step& step) { return with(step, v); });
        m_keyedOn = on;
      }
    };
    m_dials[i] = static_cast<Dial*>(addChild(std::move(dial)));
  }
}

bool PhotoEditor::live() const { return m_session->ready && !m_session->busy; }

float PhotoEditor::ratio(const Step& step) const {
  const auto turned = photo_edit::turnedSize(m_session->size, step.recipe.turns);
  float r = 0.0F;
  switch (step.shape) {
  case Shape::Free: return 0.0F;
  case Shape::Original: return static_cast<float>(turned.width) / static_cast<float>(std::max(1, turned.height));
  case Shape::Square: return 1.0F;
  case Shape::R4x3: r = 4.0F / 3.0F; break;
  case Shape::R3x2: r = 3.0F / 2.0F; break;
  case Shape::R16x9: r = 16.0F / 9.0F; break;
  }
  return step.upright ? 1.0F / r : r;
}

// The recipe at another tilt: the crop as people last set it, as large as the tilt allows.
Recipe PhotoEditor::framedAt(const Step& step, float degrees) const {
  Recipe r = step.recipe;
  r.degrees = degrees;
  r.cx = step.framed.cx;
  r.cy = step.framed.cy;
  r.cw = step.framed.cw;
  r.ch = step.framed.ch;
  return photo_edit::fitted(r, m_session->size);
}

void PhotoEditor::begin() {
  if (!m_changing) {
    m_from = m_session->now;
    m_changing = true;
    m_keyedOn = nullptr;
    refresh();
  }
}

void PhotoEditor::end() {
  if (!std::exchange(m_changing, false)) {
    return;
  }
  if (m_session->now != m_from) {
    m_session->undo.push_back(m_from);
    m_session->redo.clear();
    const Recipe& r = m_session->now.recipe;
    kLog.debug("photo edit turns {} mirror {} degrees {:.1f} crop {:.3f} {:.3f} {:.3f} {:.3f} light {:.2f} {:.2f} {:.2f}", r.turns,
               r.mirror ? 1 : 0, r.degrees, r.cx, r.cy, r.cw, r.ch, r.brightness, r.contrast, r.warmth); // tests/e2e/files_photo_edit.sh
  }
  syncControls();
}

void PhotoEditor::change(Step next) {
  if (!live() || next == m_session->now) {
    return;
  }
  m_session->now = next;
  const Recipe& r = next.recipe;
  const std::array values{r.degrees, r.brightness, r.contrast, r.warmth};
  for (std::size_t i = 0; i < m_dials.size(); ++i) {
    m_dials[i]->show(values[i]);
  }
  refresh();
}

void PhotoEditor::once(const std::function<Step(Step)>& edit) {
  if (!live() || m_changing) {
    return;
  }
  begin();
  change(edit(m_session->now));
  end();
}

void PhotoEditor::undo() {
  if (!live() || m_changing || m_session->undo.empty()) {
    return;
  }
  m_session->redo.push_back(m_session->now);
  const Step to = m_session->undo.back();
  m_session->undo.pop_back();
  m_keyedOn = nullptr;
  change(to);
  syncControls();
}

void PhotoEditor::redo() {
  if (!live() || m_changing || m_session->redo.empty()) {
    return;
  }
  m_session->undo.push_back(m_session->now);
  const Step to = m_session->redo.back();
  m_session->redo.pop_back();
  m_keyedOn = nullptr;
  change(to);
  syncControls();
}

void PhotoEditor::turn() {
  once([](Step step) {
    step.recipe = photo_edit::turnedClockwise(step.recipe);
    step.framed = photo_edit::turnedClockwise(step.framed);
    step.upright = !step.upright;
    return step;
  });
}

void PhotoEditor::mirror() {
  once([](Step step) {
    step.recipe = photo_edit::mirrored(step.recipe);
    step.framed = photo_edit::mirrored(step.framed);
    return step;
  });
}

void PhotoEditor::automatic() {
  once([this](Step step) {
    step.recipe = photo_edit::automatic(step.recipe, m_session->preview.rgba.data(),
                                        {.width = m_session->preview.width, .height = m_session->preview.height});
    return step;
  });
}

void PhotoEditor::reset() {
  once([](const Step&) { return Step{}; });
}

void PhotoEditor::setShape(Shape shape, bool upright) {
  once([this, shape, upright](Step step) {
    step.shape = shape;
    step.upright = upright;
    if (const float r = ratio(step); r > 0.0F) {
      step.recipe = photo_edit::shaped(step.recipe, m_session->size, r);
      step.framed = step.recipe;
    }
    return step;
  });
}

namespace {
  constexpr std::array<const char*, 3> kShapeKeys{"desk.photo.shape.free", "desk.photo.shape.original", "desk.photo.shape.square"};
  std::string shapeName(PhotoEditor::Shape shape, bool upright) {
    switch (shape) {
    case PhotoEditor::Shape::R4x3: return upright ? "3:4" : "4:3";
    case PhotoEditor::Shape::R3x2: return upright ? "2:3" : "3:2";
    case PhotoEditor::Shape::R16x9: return upright ? "9:16" : "16:9";
    default: return i18n::tr(kShapeKeys[static_cast<std::size_t>(shape)]);
    }
  }
  bool hasSides(PhotoEditor::Shape shape) { return shape >= PhotoEditor::Shape::R4x3; }
} // namespace

void PhotoEditor::shapeMenu() {
  if (!m_host.menu || !live()) {
    return;
  }
  const Step& now = m_session->now;
  // A tall photo starts with tall shapes.
  const auto turned = photo_edit::turnedSize(m_session->size, now.recipe.turns);
  const bool upright = hasSides(now.shape) ? now.upright : turned.height > turned.width;
  constexpr std::int32_t kOther = 100;
  std::vector<ContextMenuControlEntry> entries;
  for (const Shape shape : {Shape::Free, Shape::Original, Shape::Square, Shape::R4x3, Shape::R3x2, Shape::R16x9}) {
    entries.push_back({.id = static_cast<std::int32_t>(shape), .label = shapeName(shape, upright), .radio = true, .toggleState = now.shape == shape ? 1 : 0});
  }
  entries.push_back({.separator = true});
  entries.push_back({.id = kOther, .label = i18n::tr("desk.photo.shape.upright"), .enabled = hasSides(now.shape), .checkmark = true, .toggleState = upright ? 1 : 0});
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(m_shape, 0.0F, m_shape->height() + (Tokens::spaceP8 * m_scale), x, y);
  m_host.menu(std::move(entries), x, y, [this, upright, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
    if (alive.expired()) {
      return;
    }
    if (id == kOther) {
      setShape(m_session->now.shape, !upright);
    } else if (id >= 0 && id <= static_cast<std::int32_t>(Shape::R16x9)) {
      setShape(static_cast<Shape>(id), upright);
    }
  });
}

void PhotoEditor::saveMenu() {
  if (!m_host.menu || !live()) {
    return;
  }
  std::vector<ContextMenuControlEntry> entries{
      {.id = 1, .label = i18n::tr("desk.photo.save"), .shortcut = "Ctrl+S", .enabled = m_session->changed(), .subtitle = i18n::tr("desk.photo.save-note")},
      {.id = 2, .label = i18n::tr("desk.photo.save-copy"), .shortcut = "Ctrl+Shift+S", .subtitle = i18n::tr("desk.photo.save-copy-note")},
  };
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(m_saveBar, 0.0F, m_saveBar->height() + (Tokens::spaceP8 * m_scale), x, y);
  m_host.menu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
    if (!alive.expired() && (id == 1 || id == 2)) {
      m_host.ask(id == 1 ? Ask::Save : Ask::SaveCopy);
    }
  });
}

void PhotoEditor::before(bool held) {
  if (m_before != (held && live())) {
    m_before = held && live();
    refresh();
  }
}

void PhotoEditor::nudgeCrop(float dx, float dy, bool size) {
  const auto now = std::chrono::steady_clock::now();
  const bool same = m_keyedOn == m_area && now - m_keyedAt < kSameStep;
  const auto moved = [&](Step step) {
    const auto turned = photo_edit::turnedSize(m_session->size, step.recipe.turns);
    const float one = static_cast<float>(std::max(turned.width, turned.height)) / 100.0F;
    const Grip grip = size ? Grip{.x = dx != 0.0F ? 1 : 0, .y = dy != 0.0F ? 1 : 0} : Grip{};
    step.recipe = photo_edit::dragged(step.recipe, m_session->size, grip, dx * one, dy * one, ratio(step), Tokens::spaceP48 * m_scale / m_perPixel);
    step.framed = step.recipe;
    return step;
  };
  if (same) {
    change(moved(m_session->now));
    syncControls();
  } else {
    once(moved);
  }
  m_keyedOn = m_area;
  m_keyedAt = now;
}

bool PhotoEditor::onKey(const KeyboardEvent& event) {
  if (KeySymbol::isTab(event.sym) || KeySymbol::isModifier(event.sym)) {
    return false;
  }
  const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt);
  // Space or Enter on a button that the keyboard reached belongs to that button. It is pressed from here: past this
  // point the keys are the folder's, where Enter opens the photo.
  if (KeySymbol::isEnterOrSpace(event.sym)) {
    for (Button* b : {m_cancel, m_auto, m_turn, m_mirror, m_shape, m_beforeButton, m_reset, m_save, m_saveMore}) {
      if (b->inputArea() == nullptr || !b->inputArea()->focused()) {
        continue;
      }
      if (b == m_beforeButton) {
        before(event.pressed);
      } else if (event.pressed && !event.repeat && b->enabled()) {
        (void)b->inputArea()->activate();
      }
      return true;
    }
  }
  if (!event.pressed || event.preedit) {
    return false;
  }
  const auto sym = xkb_keysym_to_lower(event.sym);
  if (mods == KeyMod::Ctrl || mods == (KeyMod::Ctrl | KeyMod::Shift)) {
    const bool shift = mods != KeyMod::Ctrl;
    if (sym == XKB_KEY_z) {
      shift ? redo() : undo();
    } else if (sym == XKB_KEY_y && !shift) {
      redo();
    } else if (sym == XKB_KEY_s && !event.repeat) {
      m_host.ask(shift ? Ask::SaveCopy : Ask::Save);
    } else if (!shift && (sym == XKB_KEY_q || sym == XKB_KEY_w)) {
      return false; // the window's own
    }
    return true;
  }
  if (mods != 0 && mods != KeyMod::Shift) {
    return false;
  }
  if (event.sym >= XKB_KEY_F1 && event.sym <= XKB_KEY_F35) {
    return event.sym != XKB_KEY_F11;
  }
  if (KeySymbol::isEscape(event.sym)) {
    if (!event.repeat) {
      m_host.ask(Ask::Cancel);
    }
    return true;
  }
  for (Dial* dial : m_dials) {
    if (dial->focused() && dial->key(event.sym)) {
      return true;
    }
  }
  const float dx = KeySymbol::isLeft(event.sym) ? -1.0F : KeySymbol::isRight(event.sym) ? 1.0F : 0.0F;
  const float dy = KeySymbol::isUp(event.sym) ? -1.0F : KeySymbol::isDown(event.sym) ? 1.0F : 0.0F;
  if ((dx != 0.0F || dy != 0.0F) && live()) {
    nudgeCrop(dx, dy, mods == KeyMod::Shift);
  } else if (KeySymbol::isEnter(event.sym) && !event.repeat) {
    m_host.ask(Ask::Save);
  } else if (sym == XKB_KEY_r) {
    turn();
  } else if (sym == XKB_KEY_m) {
    mirror();
  } else if (sym == XKB_KEY_a && !event.repeat) {
    automatic();
  }
  return true;
}

void PhotoEditor::sync() {
  m_painted = false;
  m_turnedFor.reset();
  if (!live()) {
    m_dragging = false;
    m_changing = false;
    m_before = false;
  }
  syncControls();
}

void PhotoEditor::syncControls() {
  const Session& at = *m_session;
  const bool on = live();
  const Recipe& r = at.now.recipe;
  const std::array values{r.degrees, r.brightness, r.contrast, r.warmth};
  for (std::size_t i = 0; i < m_dials.size(); ++i) {
    m_dials[i]->show(values[i]);
    m_dials[i]->setEnabled(on);
  }
  for (Button* b : {m_auto, m_turn, m_mirror, m_shape, m_beforeButton}) {
    b->setEnabled(on);
  }
  m_reset->setEnabled(on && !r.untouched());
  m_cancel->setEnabled(!at.busy);
  m_area->setEnabled(true); // it also keeps presses from what lies below
  m_shape->setText(shapeName(at.now.shape, at.now.upright));
  m_name->setText(at.path.filename().string());
  m_note->setText(i18n::tr(at.goes == Goes::Here     ? "desk.photo.note-kept"
                           : at.goes == Goes::Beside ? "desk.photo.note-new"
                                                     : "desk.photo.note-pictures"));
  const bool saves = on && at.changed();
  const bool only = at.goes != Goes::Here; // there is nothing to choose from
  m_save->setText(i18n::tr(at.busy ? "desk.photo.saving" : only ? "desk.photo.save-copy" : "desk.photo.save"));
  m_save->setEnabled(saves);
  m_saveMore->setEnabled(on);
  m_saveMore->setVisible(!only);
  m_saveLine->setVisible(!only);
  m_saveBar->setOpacity(saves || at.busy ? 1.0F : Style::enabledOpacity(false));
  refresh();
}

void PhotoEditor::refresh() {
  markLayoutDirty();
  if (m_host.invalidate) {
    m_host.invalidate();
  }
}

Grip PhotoEditor::gripAt(float x, float y, bool& on) const {
  const LayoutRect& c = m_cropRect;
  const float out = kReach * m_scale;
  const auto side = [&](float at, float from, float length) {
    const float in = std::min(out, length / 4.0F); // a small crop keeps a middle to move it by
    if (at > from - out && at < from + in) {
      return -1;
    }
    return at > from + length - in && at < from + length + out ? 1 : 0;
  };
  on = c.width > 0.0F && x > c.x - out && x < c.x + c.width + out && y > c.y - out && y < c.y + c.height + out;
  if (!on) {
    return {};
  }
  const Grip grip{.x = side(x, c.x, c.width), .y = side(y, c.y, c.height)};
  const Recipe& r = m_session->now.recipe;
  if (grip.x == 0 && grip.y == 0 && r.cw >= 1.0F && r.ch >= 1.0F) {
    on = false; // the whole photo has nowhere to go
  }
  return grip;
}

void PhotoEditor::doInvalidateGpuResources(Renderer& renderer) {
  m_renderer = &renderer;
  if (m_texture.id != 0) {
    renderer.textureManager().unload(m_texture);
  }
  m_texture = {};
  m_painted = false;
}

// Brings the texture up to the recipe: its turns and light. The tilt and the crop are only drawn.
void PhotoEditor::paint(Renderer& renderer) {
  const Session& at = *m_session;
  Recipe want;
  want.turns = at.now.recipe.turns;
  want.mirror = at.now.recipe.mirror;
  if (!m_before) {
    want.brightness = at.now.recipe.brightness;
    want.contrast = at.now.recipe.contrast;
    want.warmth = at.now.recipe.warmth;
  }
  const bool alive = m_texture.id != 0 && m_texture.generation == renderer.textureManager().generation();
  if (m_painted && alive && want == m_paintedFor) {
    return;
  }
  const std::pair turned{want.turns, want.mirror};
  if (m_turnedFor != turned) {
    const Recipe only{.turns = want.turns, .mirror = want.mirror};
    m_turned = photo_edit::render(at.preview.rgba.data(), {.width = at.preview.width, .height = at.preview.height}, only);
    m_turnedFor = turned;
    m_slice = {};
  }
  const std::uint8_t* pixels = m_turned.rgba.data();
  if (!want.lightUntouched()) {
    m_lit.resize(m_turned.rgba.size());
    photo_edit::applyLight(pixels, m_lit.data(), m_lit.size() / 4, photo_edit::light(want.brightness, want.contrast, want.warmth));
    pixels = m_lit.data();
  }
  if (!alive) {
    m_texture = {};
  }
  if (renderer.textureManager().replace(m_texture, pixels, m_turned.width, m_turned.height, TextureDataFormat::Rgba, TextureFilter::Linear, true)) {
    m_painted = true;
    m_paintedFor = want;
    m_outside->setExternalTexture(renderer, m_texture);
    m_inside->setExternalTexture(renderer, m_texture);
  }
}

// The strips show the middle of the photo, one light as wide as it stands on screen.
void PhotoEditor::paintStrips(Renderer& renderer) {
  const int w = std::max(1, static_cast<int>(std::lround(m_dials[1]->width() * renderer.renderScale() / kSlices)));
  const int h = std::max(1, static_cast<int>(std::lround(kDialBody * m_scale * renderer.renderScale())));
  if (m_slice == std::pair{w, h} || m_turned.rgba.empty()) {
    return;
  }
  m_slice = {w, h};
  Recipe middle;
  const float shape = static_cast<float>(w) / static_cast<float>(h);
  const float photo = static_cast<float>(m_turned.width) / static_cast<float>(std::max(1, m_turned.height));
  (photo > shape ? middle.cw : middle.ch) = photo > shape ? shape / photo : photo / shape;
  const auto part = photo_edit::render(m_turned.rgba.data(), {.width = m_turned.width, .height = m_turned.height}, middle);
  const auto slice = photo_edit::shrunk(part.rgba.data(), {.width = part.width, .height = part.height}, w, h);
  for (std::size_t i = 1; i < m_dials.size(); ++i) {
    m_dials[i]->setSlices(renderer, slice);
  }
}

void PhotoEditor::layoutStage(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float h = height();
  place(m_area, 0.0F, 0.0F, w, h);
  place(m_photoClip, 0.0F, 0.0F, w, h);
  const bool shown = m_session->ready && m_session->preview.width > 0;
  const bool handles = shown && !m_before;
  m_photoClip->setVisible(shown);
  m_cropClip->setVisible(shown);
  m_frame->setVisible(handles);
  for (Box* mark : m_marks) {
    mark->setVisible(handles);
  }
  const bool working = handles && m_changing && (m_dragging || m_session->now.recipe.degrees != m_from.recipe.degrees);
  for (Box* g : m_grid) {
    g->setVisible(working);
  }
  m_chip->setVisible(working && m_dragging);
  if (!shown) {
    m_cropRect = {};
    return;
  }
  paint(renderer);
  paintStrips(renderer);

  const Recipe& r = m_session->now.recipe;
  const auto turned = photo_edit::turnedSize(m_session->size, r.turns);
  const LayoutRect free = stage(w, h, s);
  const auto pw = static_cast<float>(turned.width);
  const auto ph = static_cast<float>(turned.height);
  m_perPixel = std::min(free.width / pw, free.height / ph);
  const float width = pw * m_perPixel;
  const float height = ph * m_perPixel;
  m_photoRect = {.x = free.x + ((free.width - width) / 2.0F), .y = free.y + ((free.height - height) / 2.0F), .width = width, .height = height};
  const float cw = m_before ? width : r.cw * width;
  const float ch = m_before ? height : r.ch * height;
  const float middleX = m_photoRect.x + (width / 2.0F);
  const float middleY = m_photoRect.y + (height / 2.0F);
  m_cropRect = {.x = middleX + (m_before ? 0.0F : r.cx * width) - (cw / 2.0F), .y = middleY + (m_before ? 0.0F : r.cy * height) - (ch / 2.0F), .width = cw, .height = ch};
  const float tilt = m_before ? 0.0F : r.degrees * std::numbers::pi_v<float> / 180.0F;
  const bool whole = !m_before && r.cw >= 1.0F && r.ch >= 1.0F && r.degrees == 0.0F;

  place(m_outside, m_photoRect.x, m_photoRect.y, width, height);
  m_outside->setRotation(tilt);
  m_outside->setVisible(!whole && !m_before);
  m_outside->layout(renderer);
  place(m_cropClip, m_cropRect.x, m_cropRect.y, cw, ch);
  place(m_inside, m_photoRect.x - m_cropRect.x, m_photoRect.y - m_cropRect.y, width, height);
  m_inside->setRotation(tilt);
  m_inside->layout(renderer);

  const LayoutRect& c = m_cropRect;
  const float hair = std::max(1.0F, std::round(s));
  place(m_frame, c.x - hair, c.y - hair, c.width + (2.0F * hair), c.height + (2.0F * hair));
  for (std::size_t i = 0; i < 2; ++i) {
    const float part = static_cast<float>(i + 1) / 3.0F;
    place(m_grid[i], std::round(c.x + (c.width * part)), c.y, hair, c.height);
    place(m_grid[i + 2], c.x, std::round(c.y + (c.height * part)), c.width, hair);
  }
  // Corner arms and side bars lie on the crop's line, a little outside it, so they hide none of the photo.
  const float line = kMarkLine * s;
  const float out = line - hair;
  const float arm = std::min({kMark * s, c.width / 3.0F, c.height / 3.0F});
  const float left = c.x - out;
  const float top = c.y - out;
  const float right = c.x + c.width + out;
  const float bottom = c.y + c.height + out;
  const std::array<LayoutRect, 12> marks{{
      {left, top, arm, line}, {left, top, line, arm},
      {right - arm, top, arm, line}, {right - line, top, line, arm},
      {left, bottom - line, arm, line}, {left, bottom - arm, line, arm},
      {right - arm, bottom - line, arm, line}, {right - line, bottom - arm, line, arm},
      {c.x + ((c.width - arm) / 2.0F), top, arm, line}, {c.x + ((c.width - arm) / 2.0F), bottom - line, arm, line},
      {left, c.y + ((c.height - arm) / 2.0F), line, arm}, {right - line, c.y + ((c.height - arm) / 2.0F), line, arm},
  }};
  for (std::size_t i = 0; i < marks.size(); ++i) {
    const LayoutRect& m = marks[i];
    place(m_marks[i], m.x - hair, m.y - hair, m.width + (2.0F * hair), m.height + (2.0F * hair));
    place(m_marks[i + marks.size()], m.x, m.y, m.width, m.height);
  }
  const float ring = Style::focusRingGap + Style::focusRingWidth + out;
  place(m_cropRing, c.x - ring, c.y - ring, c.width + (2.0F * ring), c.height + (2.0F * ring));
  if (m_chip->visible()) {
    const auto size = photo_edit::resultSize(m_session->size, r);
    m_chipText->setText(std::format("{} × {}", size.width, size.height));
    const LayoutSize chip = m_chip->measure(renderer, LayoutConstraints::available(w, Tokens::spaceP24 * s));
    // Inside at the bottom; below a crop too low for it.
    const float inside = c.y + c.height - ((Tokens::spaceP24 + Tokens::spaceP12) * s);
    const float y = c.height > 96.0F * s ? inside : c.y + c.height + (Tokens::spaceP12 * s);
    m_chip->arrange(renderer, {.x = std::round(c.x + ((c.width - chip.width) / 2.0F)), .y = std::round(y), .width = chip.width, .height = Tokens::spaceP24 * s});
  }
}

void PhotoEditor::layoutBars(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float h = height();
  const float edge = kEdge * s;
  const float gap = Tokens::spaceP8 * s;
  const float barH = kCapsuleH * s;
  const auto widthOf = [&](Node* n) { return n->measure(renderer, LayoutConstraints::available(w, barH)).width; };

  // Bottom: the four controls side by side, two by two in a narrow window.
  const float pad = Tokens::spaceP16 * s;
  const float between = Tokens::spaceP24 * s;
  const float inner = w - (2.0F * edge) - (2.0F * pad);
  const bool two = (inner - (3.0F * between)) / 4.0F < kCellMin * s;
  const int columns = two ? 2 : 4;
  const float cell = (inner - (static_cast<float>(columns - 1) * between)) / static_cast<float>(columns);
  const float rowGap = Tokens::spaceP12 * s;
  const float dialH = kDialH * s;
  const float bottomH = (static_cast<float>(4 / columns) * dialH) + (two ? rowGap : 0.0F) + (2.0F * Tokens::spaceP12 * s);
  const float top = h - edge - bottomH;
  m_bar->arrange(renderer, {.x = edge, .y = top, .width = w - edge - edge, .height = bottomH});
  for (int i = 0; i < 4; ++i) {
    m_dials[static_cast<std::size_t>(i)]->arrange(
        renderer, {.x = edge + pad + (static_cast<float>(i % columns) * (cell + between)),
                   .y = top + (Tokens::spaceP12 * s) + (static_cast<float>(i / columns) * (dialH + rowGap)), .width = cell, .height = dialH});
  }

  // Top: the tools in the middle; a narrow window first takes their words, then their place.
  const float saveW = widthOf(m_saveBar);
  m_auto->label()->setVisible(true);
  m_shape->label()->setVisible(true);
  m_titleText->setVisible(true);
  m_name->setMaxWidth(w / 3.0F);
  const float titleW = widthOf(m_title);
  const auto middleFits = [&](float tools) {
    const float side = (w - tools) / 2.0F;
    return side >= edge + titleW + gap && side >= edge + saveW + gap;
  };
  float toolsW = widthOf(m_tools);
  if (!middleFits(toolsW)) {
    m_auto->label()->setVisible(false);
    toolsW = widthOf(m_tools);
  }
  const float saveX = w - edge - saveW;
  float toolsX = std::round((w - toolsW) / 2.0F);
  float titleRoom = titleW;
  if (!middleFits(toolsW)) {
    toolsX = saveX - gap - toolsW;
    if (toolsX - gap - edge < (2.0F * barH) + edge && m_shape->label()->visible()) {
      m_shape->label()->setVisible(false);
      toolsW = widthOf(m_tools);
      toolsX = saveX - gap - toolsW;
    }
    titleRoom = toolsX - gap - edge;
    if (titleRoom < titleW) {
      const float textRoom = titleRoom - barH - (Tokens::spaceP24 * s);
      m_titleText->setVisible(textRoom > Tokens::spaceP64 * s);
      m_name->setMaxWidth(std::max(1.0F, textRoom));
      titleRoom = std::min(titleRoom, widthOf(m_title));
    } else {
      titleRoom = titleW;
    }
  }
  m_title->arrange(renderer, {.x = edge, .y = edge, .width = titleRoom, .height = barH});
  m_tools->arrange(renderer, {.x = toolsX, .y = edge, .width = toolsW, .height = barH});
  m_saveBar->arrange(renderer, {.x = saveX, .y = edge, .width = saveW, .height = barH});
}

float PhotoEditor::barTop() const { return m_bar != nullptr ? height() - m_bar->y() : 0.0F; }

void PhotoEditor::doArrange(Renderer& renderer, const LayoutRect& rect) {
  setPosition(rect.x, rect.y);
  setSize(rect.width, rect.height);
  doLayout(renderer);
}

void PhotoEditor::doLayout(Renderer& renderer) {
  m_renderer = &renderer;
  layoutBars(renderer); // first: the strips' pictures take the width it gives them
  layoutStage(renderer);
}

void PhotoEditor::appendGeometry(std::string& out) const {
  const auto add = [&out](std::string_view id, const Node* n, float x, float y) {
    float sx = 0.0F;
    float sy = 0.0F;
    Node::mapToScene(n, x, y, sx, sy);
    out += std::format("photo-edit {} {} {}\n", id, static_cast<int>(sx), static_cast<int>(sy));
  };
  const std::array<std::pair<std::string_view, const Button*>, 9> buttons{{{"cancel", m_cancel}, {"auto", m_auto}, {"turn", m_turn},
      {"mirror", m_mirror}, {"shape", m_shape}, {"before", m_beforeButton}, {"reset", m_reset}, {"save", m_save}, {"save-more", m_saveMore}}};
  for (const auto& [id, button] : buttons) {
    if (button->visible()) {
      add(id, button, button->width() / 2.0F, button->height() / 2.0F);
    }
  }
  for (const Dial* dial : m_dials) {
    dial->appendGeometry(out);
  }
  if (m_cropRect.width > 0.0F) {
    add("crop-start", this, m_cropRect.x, m_cropRect.y);
    add("crop-end", this, m_cropRect.x + m_cropRect.width, m_cropRect.y + m_cropRect.height);
  }
}
