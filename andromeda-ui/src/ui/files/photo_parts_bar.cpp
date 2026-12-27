#include "ui/files/photo_parts_bar.h"

#include "core/input/input_codes.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/texture_shader_node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/files/photo_shader.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <initializer_list>
#include <memory>
#include <utility>

namespace {
  using State = photo_parts::Finder::State;
  constexpr float kIn = 3.0F;            // around what lies in a capsule
  constexpr float kChip = 24.0F;
  constexpr float kRingOut = 3.0F;       // how far the ring stands outside a picture
  constexpr float kSide = 10.0F;         // beside words
  constexpr float kChipStep = 34.0F;     // from one picture to the next, with room for its ring
  constexpr float kChipLeast = 18.0F;    // the pictures overlap where there is no room

  ColorSpec role(ColorRole r, float alpha = 1.0F) { return colorSpecFromRole(r, alpha); }

  std::unique_ptr<Flex> capsule(float s) {
    auto c = std::make_unique<Flex>();
    c->setDirection(FlexDirection::Horizontal);
    c->setAlign(FlexAlign::Center);
    c->setBorder(role(ColorRole::Stroke), std::max(1.0F, s / 2.0F));
    c->setRadius(PhotoPartsBar::kH * s / 2.0F);
    c->setMinHeight(PhotoPartsBar::kH * s);
    c->setMaxHeight(PhotoPartsBar::kH * s);
    c->setPadding(0.0F, kIn * s);
    c->setGap(Tokens::spaceP2 * s);
    return c;
  }

  std::unique_ptr<Button> action(Button** out, const char* glyph, std::string text, const std::string& tip, float s, std::function<void()> onClick) {
    const float side = (PhotoPartsBar::kH - (2.0F * kIn)) * s;
    const bool named = !text.empty();
    return ui::button({.out = out,
                       .text = named ? std::optional(std::move(text)) : std::nullopt,
                       .glyph = glyph != nullptr ? std::optional(std::string(glyph)) : std::nullopt,
                       .fontSize = named ? std::optional(Style::fontSizeCaption * s) : std::nullopt,
                       .glyphSize = Tokens::spaceP12 * s,
                       .variant = ButtonVariant::Ghost,
                       .tooltip = tip.empty() ? std::nullopt : std::optional(tip),
                       .minWidth = side,
                       .minHeight = side,
                       .maxHeight = side,
                       .paddingV = 0.0F,
                       .paddingH = named ? kSide * s : 0.0F,
                       .gap = Tokens::spaceP4 * s,
                       .radius = side / 2.0F,
                       .onClick = std::move(onClick)});
  }

  // Quiet, in use (the lens of the editor's groups), or lit while it waits for a press on the photo.
  enum class Tone : std::uint8_t { Quiet, Chosen, Lit };
  void setTone(Button& button, Tone tone, float s) {
    const Button::ButtonStateColors quiet{.bg = clearColorSpec(), .border = clearColorSpec(), .label = role(ColorRole::Label2)};
    const Button::ButtonStateColors lens{.bg = role(ColorRole::Lens), .border = role(ColorRole::LensEdge), .label = role(ColorRole::Label1)};
    const Button::ButtonStateColors lit{.bg = role(ColorRole::Accent, 0.22F), .border = clearColorSpec(), .label = role(ColorRole::AccentText)};
    const Button::ButtonStateColors& now = tone == Tone::Quiet ? quiet : tone == Tone::Chosen ? lens : lit;
    Button::ButtonStateColors hover = now;
    if (tone == Tone::Quiet) {
      hover.label = role(ColorRole::Label1);
      hover.bg = role(ColorRole::Fill1);
    }
    button.setCustomPalette({.borderWidth = tone == Tone::Chosen ? s / 2.0F : 0.0F, .normal = now, .hover = hover, .pressed = hover, .disabled = now});
    if (button.label() != nullptr) {
      button.label()->setFontWeight(tone == Tone::Quiet ? FontWeight::Medium : FontWeight::SemiBold);
    }
  }
} // namespace

PhotoPartsBar::PhotoPartsBar(float scale, Host host) : m_s(scale), m_host(std::move(host)) {
  buildLeft();
  buildMiddle();
  m_look.parts = 1; // so the first show() does its work
  show({});
}

void PhotoPartsBar::buildLeft() {
  auto left = capsule(m_s);
  left->setAccessible({.role = AccessibleRole::TabList, .name = i18n::tr("desk.photo.parts.title")});
  left->addChild(action(&m_whole, nullptr, i18n::tr("desk.photo.parts.whole"), {}, m_s, [this] { m_host.choose(-1); }));
  m_whole->accessibleState().role = AccessibleRole::Tab;
  m_whole->setGlyph("photo");
  m_chipsNode = left->addChild(std::make_unique<Node>());
  for (std::size_t i = 0; i < m_chips.size(); ++i) {
    Chip& chip = m_chips[i];
    chip.node = m_chipsNode->addChild(std::make_unique<Node>());
    chip.plate = static_cast<Box*>(chip.node->addChild(ui::box({.fill = role(ColorRole::Fill1), .radius = kChip * m_s / 2.0F})));
    chip.picture = static_cast<TextureShaderNode*>(chip.node->addChild(std::make_unique<TextureShaderNode>()));
    chip.ring = static_cast<Box*>(chip.node->addChild(ui::box({.radius = (kChip * m_s / 2.0F) + (kRingOut * m_s)})));
    chip.ring->setBorder(role(ColorRole::AccentText), Tokens::spaceP2 * m_s);
    auto area = std::make_unique<InputArea>();
    area->setFocusable(true);
    area->setCursorShape(CursorShape::Pointer);
    const std::string name = i18n::tr("desk.photo.parts.part", "number", std::to_string(i + 1));
    area->setTooltip(name);
    area->setOnClick([this, i](const InputArea::PointerData& d) {
      if (m_look.enabled && d.button == BTN_LEFT) {
        m_host.choose(static_cast<int>(i));
      }
    });
    area->setOnEnter([this, i](const InputArea::PointerData&) { m_host.point(static_cast<int>(i)); });
    area->setOnLeave([this] { m_host.point(-1); });
    for (const auto& set : {&InputArea::setOnFocusGain, &InputArea::setOnFocusLoss, &InputArea::setOnFocusVisibleChange}) {
      ((*area).*set)([this] { syncChips(); });
    }
    chip.area = static_cast<InputArea*>(chip.node->addChild(std::move(area)));
    chip.node->setAccessible({.role = AccessibleRole::Tab, .name = name, .actionName = "press"});
  }
  left->addChild(action(&m_add, "plus", i18n::tr("desk.photo.parts.add"), i18n::tr("desk.photo.parts.add-tip"), m_s,
                        [this] { m_host.pick(m_look.picking == Picking::New ? Picking::None : Picking::New); }));
  m_left = static_cast<Flex*>(addChild(std::move(left)));
}

void PhotoPartsBar::buildMiddle() {
  auto middle = capsule(m_s);
  auto hint = ui::label({.out = &m_hint, .fontSize = Style::fontSizeCaption * m_s, .fontWeight = FontWeight::SemiBold, .color = role(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End});
  auto words = std::make_unique<Flex>();
  words->setPadding(0.0F, kSide * m_s);
  words->addChild(std::move(hint));
  m_words = middle->addChild(std::move(words));
  middle->addChild(action(&m_get, "download", " ", {}, m_s, [this] { m_host.download(); }));
  middle->addChild(action(&m_stop, "x", {}, i18n::tr("desk.photo.parts.stop"), m_s, [this] { m_host.cancelDownload(); }));
  const auto toggle = [this](Picking what) { m_host.pick(m_look.picking == what ? Picking::None : what); };
  middle->addChild(action(&m_more, "plus", i18n::tr("desk.photo.parts.more"), i18n::tr("desk.photo.parts.more-tip"), m_s, [toggle] { toggle(Picking::Add); }));
  middle->addChild(action(&m_less, "minus", i18n::tr("desk.photo.parts.less"), i18n::tr("desk.photo.parts.less-tip"), m_s, [toggle] { toggle(Picking::Take); }));
  middle->addChild(action(&m_rest, "andromeda-all-but", i18n::tr("desk.photo.parts.rest"), i18n::tr("desk.photo.parts.rest-tip"), m_s, [this] { m_host.everythingElse(); }));
  middle->addChild(action(&m_remove, "trash", {}, i18n::tr("desk.photo.parts.remove"), m_s, [this] { m_host.remove(); }));
  middle->addChild(action(&m_done, nullptr, i18n::tr("desk.photo.parts.done"), {}, m_s, [this] { m_host.pick(Picking::None); }));
  m_middle = static_cast<Flex*>(addChild(std::move(middle)));
}

bool PhotoPartsBar::middle() const {
  return m_look.picking == Picking::Remove ? m_get->visible() || m_words->visible() : m_look.picking != Picking::None || m_look.chosen >= 0;
}

void PhotoPartsBar::show(const Look& look) {
  if (look == m_look) {
    return;
  }
  m_look = look;
  const bool brushOnly = look.finder != State::Ready && look.finder != State::Starting;
  const bool choosing = look.picking != Picking::None;
  const bool removing = look.picking == Picking::Remove;
  const bool chosen = look.chosen >= 0 && look.picking != Picking::New;
  m_whole->setEnabled(look.enabled);
  m_add->setEnabled(look.enabled && look.parts < photo_edit::kMostParts);
  setTone(*m_whole, look.chosen < 0 && !choosing ? Tone::Chosen : Tone::Quiet, m_s);
  setTone(*m_add, look.picking == Picking::New ? Tone::Lit : Tone::Quiet, m_s);
  m_whole->accessibleState().selected = look.chosen < 0 && !choosing;

  std::string hint;
  if (choosing) {
    // What to do stands in the bar below when something is to go.
    const char* word = look.picking == Picking::New ? "new" : look.picking == Picking::Add ? "more" : "less";
    hint = removing ? std::string() : i18n::tr(std::format("desk.photo.parts.{}-{}", brushOnly ? "brush" : "press", word));
    if (look.waiting) {
      hint = i18n::tr("desk.photo.parts.looking");
    } else if (look.finder == State::Loading) {
      hint = i18n::tr("desk.photo.parts.loading", "percent", std::to_string(look.percent));
    } else if (look.finder == State::Offline) {
      hint = i18n::tr("desk.photo.parts.offline");
    } else if (look.finder == State::NoSpace) {
      hint = i18n::tr("desk.photo.parts.no-space");
    } else if (look.finder == State::NoMemory) {
      hint = i18n::tr("desk.photo.parts.no-memory");
    } else if (look.finder == State::Failed) {
      hint = i18n::tr("desk.photo.parts.failed");
    } else if (look.missed) {
      hint = i18n::tr("desk.photo.parts.nothing");
    } else if (look.unfilled) {
      hint = i18n::tr("desk.photo.take-out.unfilled");
    }
  }
  m_hint->setText(hint);
  m_words->setVisible(!hint.empty());
  m_left->setVisible(!removing);
  const bool gets = choosing && (look.finder == State::Absent || look.finder == State::Offline || look.finder == State::NoSpace || look.finder == State::Failed || look.finder == State::NoMemory);
  m_get->setVisible(gets);
  if (gets) {
    const bool looksAgain = look.finder == State::Failed || look.finder == State::NoMemory;
    m_get->setGlyph(looksAgain ? "refresh" : "download");
    m_get->setText(look.finder == State::Absent ? i18n::tr("desk.photo.parts.get", "size", look.size) : i18n::tr("desk.photo.parts.again"));
    setTone(*m_get, Tone::Lit, m_s);
  }
  m_stop->setVisible(choosing && look.finder == State::Loading);
  for (Button* b : {m_more, m_less, m_rest, m_remove}) {
    b->setVisible(chosen && !choosing);
    b->setEnabled(look.enabled);
    setTone(*b, Tone::Quiet, m_s);
  }
  m_done->setVisible(chosen && choosing && !removing);
  setTone(*m_done, Tone::Chosen, m_s);
  m_middle->setVisible(middle());
  syncChips();
  markLayoutDirty();
}

void PhotoPartsBar::syncChips() {
  for (std::size_t i = 0; i < m_chips.size(); ++i) {
    const Chip& chip = m_chips[i];
    const bool on = static_cast<int>(i) == m_look.chosen && m_look.picking != Picking::New;
    chip.node->setVisible(i < m_look.parts);
    chip.area->setEnabled(m_look.enabled);
    chip.ring->setVisible(on || FocusRing::wanted(chip.area));
    chip.ring->setBorder(on ? role(ColorRole::AccentText) : focusRingColorSpec(), Tokens::spaceP2 * m_s);
    chip.node->accessibleState().selected = on;
  }
}

void PhotoPartsBar::setPicture(std::size_t part, TextureHandle picture) {
  TextureShaderNode& node = *m_chips[part].picture;
  if (picture.id != 0) {
    photo_shader::setUp(node, static_cast<float>(picture.width) / static_cast<float>(std::max(1, picture.height)));
    photo_shader::setGrade(node, {});
  }
  node.setTexture(picture.id);
}

float PhotoPartsBar::layoutRow(Renderer& renderer, float width) {
  const float h = kH * m_s;
  const float gap = m_left->visible() ? Tokens::spaceP12 * m_s : 0.0F;
  setSize(width, h);
  const auto widthOf = [&](Node* n) { return !n->visible() ? 0.0F : n->measure(renderer, LayoutConstraints::available(width * 2.0F, h)).width; };
  const auto words = [](Button* b, bool shown) { b->label()->setVisible(shown); };
  const auto shortLeft = [&](bool on) {
    words(m_whole, !on);
    m_whole->glyph()->setVisible(on);
    m_whole->setTooltip(on ? i18n::tr("desk.photo.parts.whole") : std::string());
    words(m_add, !on);
  };
  shortLeft(false);
  for (Button* b : {m_more, m_less, m_rest}) {
    words(b, true);
  }
  m_hint->setMaxWidth(0.0F);
  const auto n = static_cast<float>(m_look.parts);
  const auto place = [&](float step) {
    const float across = m_look.parts == 0 ? 0.0F : ((step * (n - 1.0F)) + kChip + (2.0F * Tokens::spaceP8)) * m_s;
    m_chipsNode->setSize(across, h);
    for (std::size_t i = 0; i < m_chips.size(); ++i) {
      const Chip& chip = m_chips[i];
      const float side = kChip * m_s;
      const float out = kRingOut * m_s;
      chip.node->setPosition((Tokens::spaceP8 + (step * static_cast<float>(i))) * m_s, (h - side) / 2.0F);
      chip.node->setSize(side, side);
      for (Node* node : {static_cast<Node*>(chip.plate), static_cast<Node*>(chip.picture), static_cast<Node*>(chip.area)}) {
        node->setPosition(0.0F, 0.0F);
        node->setSize(side, side);
      }
      photo_shader::setShape(*chip.picture, side / 2.0F);
      chip.ring->setPosition(-out, -out);
      chip.ring->setSize(side + out + out, side + out + out);
    }
  };
  m_chipsNode->setVisible(m_look.parts > 0);
  place(kChipStep);
  float left = widthOf(m_left);
  float middle = m_middle->visible() ? widthOf(m_middle) : 0.0F;
  const auto over = [&] { return left + gap + middle - width; };
  // Without the room the pictures move closer together.
  if (over() > 0.0F && m_look.parts > 1) {
    place(std::max(kChipLeast, kChipStep - (over() / m_s / (n - 1.0F))));
    left = widthOf(m_left);
  }
  // Then what has a symbol stands without its words: what can be done with a part, or, while the photo waits for a
  // press, what is on the left. At last the hint ends early.
  if (over() > 0.0F && middle > 0.0F) {
    if (m_look.picking == Picking::None) {
      for (Button* b : {m_more, m_less, m_rest}) {
        words(b, false);
      }
      middle = widthOf(m_middle);
    }
    if (over() > 0.0F) {
      shortLeft(true);
      left = widthOf(m_left);
    }
    if (const float more = over(); more > 0.0F && m_words->visible()) {
      m_hint->setMaxWidth(std::max(48.0F * m_s, widthOf(m_hint) - more));
      middle = widthOf(m_middle);
    }
  }
  if (m_left->visible()) {
    m_left->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = left, .height = h});
  }
  if (m_middle->visible()) {
    const float room = std::max(1.0F, std::min(middle, width - left - gap));
    const float x = std::clamp(std::round((width - room) / 2.0F), std::min(left + gap, width - room), width - room);
    m_middle->arrange(renderer, {.x = x, .y = 0.0F, .width = room, .height = h});
  }
  return left + gap;
}

bool PhotoPartsBar::activateFocused() {
  for (std::size_t i = 0; i < m_look.parts; ++i) {
    if (m_chips[i].area->focused()) {
      m_host.choose(static_cast<int>(i));
      return true;
    }
  }
  for (Button* b : {m_whole, m_add, m_get, m_stop, m_more, m_less, m_rest, m_remove, m_done}) {
    if (b->visible() && b->inputArea() != nullptr && b->inputArea()->focused()) {
      if (b->enabled()) {
        (void)b->inputArea()->activate();
      }
      return true;
    }
  }
  return false;
}

void PhotoPartsBar::setFill(float alpha) {
  for (Flex* c : {m_left, m_middle}) {
    c->setFill(role(ColorRole::Popover, alpha));
  }
}

void PhotoPartsBar::appendGeometry(std::string& out) const {
  const auto add = [&out](std::string_view id, const Node* n) {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(n, n->width() / 2.0F, n->height() / 2.0F, x, y);
    out += std::format("photo-edit {} {} {}\n", id, static_cast<int>(x), static_cast<int>(y));
  };
  for (std::size_t i = 0; i < m_look.parts; ++i) {
    add(std::format("part-{}", i + 1), m_chips[i].node);
  }
  const std::initializer_list<std::pair<std::string_view, const Button*>> buttons{
      {"part-whole", m_whole}, {"part-add", m_add}, {"part-get", m_get}, {"part-stop", m_stop}, {"part-more", m_more},
      {"part-less", m_less}, {"part-rest", m_rest}, {"part-remove", m_remove}, {"part-done", m_done}};
  const Button* const always[] = {m_whole, m_add};
  for (const auto& [id, button] : buttons) {
    if (button->visible() && (std::ranges::find(always, button) != std::end(always) ? m_left->visible() : m_middle->visible())) {
      add(id, button);
    }
  }
}
