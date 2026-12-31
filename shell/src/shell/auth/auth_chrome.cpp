#include "shell/auth/auth_chrome.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/lock_ink.h"
#include "tokens/menu.h"
#include "tokens/person.h"
#include "tokens/scrollbar.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace {

  constexpr float kEdge = 24.0F;
  constexpr float kControl = 40.0F;
  constexpr const float& kGap = Tokens::spaceP8;
  constexpr float kMenuWidth = 240.0F; // concept C .s-menu
  constexpr const float& kMenuPad = Tokens::componentMenuPadding;
  constexpr const float& kRowHeight = Tokens::componentMenuItem;
  // Switch user: the pill of one person, and the list over it.
  constexpr float kPill = 48.0F;
  constexpr float kPillAvatar = 32.0F;
  constexpr float kMore = 32.0F;
  constexpr float kNameMax = 160.0F;
  constexpr float kListWidth = 280.0F;
  // The row of the Picture layout: how far its middle is from the bottom, and its parts.
  constexpr float kFootMiddle = 38.0F;
  constexpr float kFootControl = 40.0F;
  constexpr float kFootEdge = 12.0F;
  constexpr float kFace = 24.0F;
  constexpr float kFaceStep = 19.0F;
  constexpr float kFaceRim = 1.5F;

  RectNode* addRect(Node& parent) {
    auto rect = std::make_unique<RectNode>();
    rect->setHitTestVisible(false);
    return static_cast<RectNode*>(parent.addChild(std::move(rect)));
  }

  Label* addLabel(Node& parent, FontWeight weight) {
    auto label = std::make_unique<Label>();
    label->setFontWeight(weight);
    return static_cast<Label*>(parent.addChild(std::move(label)));
  }

  Glyph* addGlyph(Node& parent) { return static_cast<Glyph*>(parent.addChild(std::make_unique<Glyph>())); }

} // namespace

void AuthChrome::build(Node& root) {
  m_group = root.addChild(std::make_unique<Node>());
  m_group->setZIndex(7);
  for (Chip* chip : {&m_session, &m_power, &m_keyboard, &m_layout}) {
    chip->bg = addRect(*m_group);
    chip->glyph = addGlyph(*m_group);
    chip->label = addLabel(*m_group, FontWeight::Medium);
  }
  m_session.glyph->setGlyph("chevron-up");
  m_power.glyph->setGlyph("power");
  m_keyboard.glyph->setGlyph("keyboard");
  m_pill = addRect(*m_group);
  // Each face lies over the one after it.
  for (std::size_t i = m_faces.size(); i-- > 0;) {
    m_faceRims[i] = addRect(*m_group);
    m_faces[i].build(*m_group);
    m_faces[i].setVisible(false);
  }
  m_battery = addGlyph(*m_group);
  m_batteryText = addLabel(*m_group, FontWeight::SemiBold);
  m_batteryText->setFontFeatures("tnum");
  m_network = addGlyph(*m_group);
  m_ring = addRect(*m_group);
  for (std::size_t i = 0; i < m_areas.size(); ++i) {
    auto area = std::make_unique<InputArea>();
    area->setVisible(false);
    area->setHitTestVisible(false);
    area->setFocusable(true);
    area->accessibleState().role = AccessibleRole::Button;
    area->setOnClick([this, i](const InputArea::PointerData& /*data*/) {
      const std::vector<Hit> shown = controls();
      if (i < shown.size() && m_onActivate) {
        m_onActivate(shown[i]);
      }
    });
    m_areas[i] = static_cast<InputArea*>(m_group->addChild(std::move(area)));
  }
  m_focus.reset();
  m_under.reset();
  m_menuBg = addRect(*m_group);

  const auto buildRow = [](Node& parent, PersonRow& row) {
    row.bg = addRect(parent);
    row.avatar.build(parent);
    row.name = addLabel(parent, FontWeight::SemiBold);
    row.state = addLabel(parent, FontWeight::Normal);
  };
  buildRow(*m_group, m_first);
  m_moreBg = addRect(*m_group);
  m_more = addLabel(*m_group, FontWeight::SemiBold);
  m_moreGlyph = addGlyph(*m_group);
  m_list = m_group->addChild(std::make_unique<Node>());
  m_list->setClipChildren(true);
  m_thumb = addRect(*m_group);
}

void AuthChrome::setState(State state) { m_state = std::move(state); }

void AuthChrome::layoutChip(Renderer& renderer, Chip& chip, float x, float y, bool alignRight, float s) {
  const bool hasLabel = !chip.label->text().empty();
  const float h = kControl * s;
  chip.glyph->setGlyphSize(16.0F * s);
  chip.glyph->setColor(lock_ink::ink1());
  chip.glyph->measure(renderer);
  float w = h;
  if (hasLabel) {
    chip.label->setFontSize(Tokens::typeBody.size * s);
    chip.label->setColor(lock_ink::ink1());
    chip.label->measure(renderer);
    // Capsule: p 0 / 16, symbol 16, gap 8.
    w = std::round((16.0F + 16.0F + 8.0F + 16.0F) * s + chip.label->width());
  }
  const float left = alignRight ? x - w : x;
  chip.rect = {left, y, w, h};
  chip.bg->setPosition(left, y);
  chip.bg->setSize(w, h);
  chip.bg->setStyle(
      RoundedRectStyle{
          .fill = lock_ink::glass(), .border = lock_ink::edge(), .radius = h * 0.5F, .borderWidth = 0.5F * s
      }
  );
  if (hasLabel) {
    // The session chip reads "Name ^": label first, chevron after it.
    const float labelX = left + 16.0F * s;
    const float glyphX = labelX + chip.label->width() + 8.0F * s;
    chip.label->setPosition(std::round(labelX), std::round(y + (h - chip.label->height()) * 0.5F));
    chip.glyph->setPosition(std::round(glyphX), std::round(y + (h - chip.glyph->height()) * 0.5F));
  } else {
    chip.glyph->setPosition(
        std::round(left + (w - chip.glyph->width()) * 0.5F), std::round(y + (h - chip.glyph->height()) * 0.5F)
    );
  }
}

void AuthChrome::setVisible(bool visible) { m_group->setVisible(visible); }

void AuthChrome::setShown(float shown) {
  m_shown = std::clamp(shown, 0.0F, 1.0F);
  m_group->setOpacity(m_shown);
}

void AuthChrome::layout(Renderer& renderer, float sw, float sh, float scale, float keyboardTop, float keyboardW) {
  const float s = std::max(0.1F, scale);
  layoutBar(renderer, sw, sh, s, keyboardTop, keyboardW);
  layoutMenu(renderer, s);
  layoutControls(s);
}

void AuthChrome::layoutBar(
    Renderer& renderer, float sw, float sh, float s, float keyboardTop, float keyboardW
) {
  for (Node* node : {static_cast<Node*>(m_battery), static_cast<Node*>(m_batteryText), static_cast<Node*>(m_network),
                     static_cast<Node*>(m_layout.bg), static_cast<Node*>(m_layout.glyph),
                     static_cast<Node*>(m_layout.label), static_cast<Node*>(m_faceRims[0]),
                     static_cast<Node*>(m_faceRims[1]), static_cast<Node*>(m_faceRims[2])}) {
    node->setVisible(false);
  }
  for (PersonAvatar& face : m_faces) {
    face.setVisible(false);
  }
  m_layout.rect = {};
  if (m_state.row) {
    const bool raised = keyboardTop > 0.0F && (sw - keyboardW) * 0.5F < 160.0F * s;
    layoutFoot(
        renderer, sw,
        std::round(raised ? keyboardTop - (kGap + kFootControl) * s : sh - (kFootMiddle + kFootControl * 0.5F) * s), s
    );
    return;
  }
  float y = std::round(sh - (kEdge + kControl) * s);
  // The two buttons and their gaps are the room a corner needs beside the keyboard.
  if (keyboardTop > 0.0F && (sw - keyboardW) * 0.5F < (kEdge + 2.0F * kControl + 2.0F * kGap) * s) {
    y = std::round(keyboardTop - (kGap + kControl) * s);
  }
  const float right = std::round(sw - kEdge * s);

  layoutChip(renderer, m_power, right, y, true, s);
  for (auto* node : {static_cast<Node*>(m_keyboard.bg), static_cast<Node*>(m_keyboard.glyph)}) {
    node->setVisible(m_state.keyboard);
  }
  m_keyboard.rect = {};
  if (m_state.keyboard) {
    layoutChip(renderer, m_keyboard, m_power.rect.x - kGap * s, y, true, s);
    if (m_state.keyboardOpen) {
      m_keyboard.bg->setStyle(RoundedRectStyle{.fill = lock_ink::accent(), .radius = kControl * s * 0.5F});
      m_keyboard.glyph->setColor(lock_ink::onAccent());
    }
  }
  m_session.label->setText(m_state.sessionLabel);
  const bool session = !m_state.sessionLabel.empty();
  for (auto* node : {static_cast<Node*>(m_session.bg), static_cast<Node*>(m_session.glyph),
                     static_cast<Node*>(m_session.label)}) {
    node->setVisible(session);
  }
  if (session) {
    layoutChip(renderer, m_session, (m_state.keyboard ? m_keyboard : m_power).rect.x - kGap * s, y, true, s);
  } else {
    m_session.rect = {};
  }
  layoutPeople(renderer, y + kControl * s, s);
}

// The row: people and session at its start; keyboard layout, on-screen keyboard, network, battery and power at its end.
// No glass: the shade of the foot is behind it, and the control under the pointer lights up.
void AuthChrome::layoutFoot(Renderer& renderer, float sw, float y, float s) {
  const float h = kFootControl * s;
  const auto middle = [&](Node& node) { return std::round(y + (h - node.height()) * 0.5F); };
  const auto words = [&](Label& label, const std::string& text, float maxW, const Color& ink) {
    label.setVisible(!text.empty());
    label.setText(text);
    label.setFontSize(Tokens::typeHeadline.size * s);
    label.setColor(ink);
    label.setMaxWidth(maxW);
    label.setEllipsize(TextEllipsize::End);
    label.measure(renderer);
  };
  const auto symbol = [&](Glyph& glyph, float size, const Color& ink) {
    glyph.setVisible(true);
    glyph.setGlyphSize(size * s);
    glyph.setColor(ink);
    glyph.measure(renderer);
  };
  const auto pill = [&](RectNode& bg, Rect rect, Hit hit, bool open, const Color& rest) {
    const bool lit = open || m_under == hit;
    bg.setVisible(lit || rest.a > 0.0F);
    bg.setPosition(rect.x, rect.y);
    bg.setSize(rect.w, rect.h);
    bg.setStyle(RoundedRectStyle{.fill = lit ? lock_ink::fill3() : rest, .radius = rect.h * 0.5F});
  };
  const Color none{.a = 0.0F};
  const float pad = Tokens::spaceP12 * s;

  // People: up to three faces; one person has their name beside it, more are "Other people".
  for (auto* node : {static_cast<Node*>(m_pill), static_cast<Node*>(m_first.bg), static_cast<Node*>(m_first.name),
                     static_cast<Node*>(m_first.state), static_cast<Node*>(m_moreBg), static_cast<Node*>(m_more),
                     static_cast<Node*>(m_moreGlyph)}) {
    node->setVisible(false);
  }
  m_first.avatar.setVisible(false);
  m_pillRect = {};
  m_moreRect = {};
  float x = std::round(kFootEdge * s);
  if (const std::size_t count = m_state.people.size(); count > 0) {
    const std::size_t faces = std::min(count, m_faces.size());
    const float size = std::round(kFace * s);
    const float top = std::round(y + (h - size) * 0.5F);
    const float rim = kFaceRim * s;
    float faceX = x + pad * 0.75F;
    for (std::size_t i = 0; i < faces; ++i) {
      m_faceRims[i]->setVisible(faces > 1);
      m_faceRims[i]->setPosition(faceX - rim, top - rim);
      m_faceRims[i]->setSize(size + 2.0F * kFaceRim * s, size + 2.0F * kFaceRim * s);
      m_faceRims[i]->setStyle(RoundedRectStyle{.fill = lock_ink::popover(), .radius = size * 0.5F + rim});
      m_faces[i].layout(renderer, m_state.people[i], faceX, top, size, lock_ink::popover(), lock_ink::success());
      faceX += std::round((i + 1 < faces ? kFaceStep : kFace) * s);
    }
    words(
        *m_first.name, count == 1 ? m_state.people.front().name : m_state.otherPeople, kNameMax * s, lock_ink::ink1()
    );
    const float textX = faceX + 10.0F * s;
    m_first.name->setPosition(std::round(textX), middle(*m_first.name));
    const Rect rect{x, y, std::round(textX + m_first.name->width() + pad - x), h};
    (count == 1 ? m_pillRect : m_moreRect) = rect;
    pill(
        *m_pill, rect, count == 1 ? Hit{Target::Person, 0} : Hit{Target::People, -1}, m_state.menu == Menu::People, none
    );
    x = rect.right() + 4.0F * s;
  }
  // The session, where there is more than one: its name and a chevron.
  m_session.rect = {};
  words(*m_session.label, m_state.sessionLabel, kNameMax * s, lock_ink::ink1());
  m_session.glyph->setVisible(false);
  m_session.bg->setVisible(false);
  if (!m_state.sessionLabel.empty()) {
    symbol(*m_session.glyph, 14.0F, lock_ink::ink1());
    m_session.label->setPosition(std::round(x + pad), middle(*m_session.label));
    const float glyphX = x + pad + m_session.label->width() + 6.0F * s;
    m_session.glyph->setPosition(std::round(glyphX), middle(*m_session.glyph));
    m_session.rect = {x, y, std::round(glyphX + m_session.glyph->width() + pad - x), h};
    pill(*m_session.bg, m_session.rect, {Target::Session, -1}, m_state.menu == Menu::Session, none);
  }

  // From the end: power, in a circle that always shows.
  const float round = std::round(kFootControl * s);
  float right = std::round(sw - (kFootEdge + 8.0F) * s);
  m_power.label->setVisible(false);
  symbol(*m_power.glyph, 18.0F, lock_ink::ink1());
  m_power.rect = {right - round, y, round, h};
  m_power.glyph->setPosition(std::round(m_power.rect.x + (round - m_power.glyph->width()) * 0.5F), middle(*m_power.glyph));
  pill(*m_power.bg, m_power.rect, {Target::Power, -1}, m_state.menu == Menu::Power, lock_ink::fill2());
  right = m_power.rect.x - 16.0F * s;
  // The battery and the network are read, not pressed.
  const Color batteryInk = m_state.batteryLow ? lock_ink::dangerText() : lock_ink::ink1();
  if (!m_state.batteryGlyph.empty()) {
    m_battery->setGlyph(m_state.batteryGlyph);
    symbol(*m_battery, 18.0F, batteryInk);
    right -= m_battery->width();
    m_battery->setPosition(std::round(right), middle(*m_battery));
    right -= 6.0F * s;
  }
  words(*m_batteryText, m_state.batteryText, kNameMax * s, batteryInk);
  if (!m_state.batteryText.empty()) {
    right -= m_batteryText->width();
    m_batteryText->setPosition(std::round(right), middle(*m_batteryText));
    right -= 16.0F * s;
  } else if (!m_state.batteryGlyph.empty()) {
    right -= 10.0F * s;
  }
  if (!m_state.networkGlyph.empty()) {
    m_network->setGlyph(m_state.networkGlyph);
    symbol(*m_network, 18.0F, lock_ink::ink1());
    right -= m_network->width();
    m_network->setPosition(std::round(right), middle(*m_network));
    right -= 8.0F * s;
  }
  // The on-screen keyboard, and before it the keyboard layout by name.
  m_keyboard.rect = {};
  m_keyboard.label->setVisible(false);
  m_keyboard.bg->setVisible(false);
  m_keyboard.glyph->setVisible(false);
  if (m_state.keyboard) {
    m_keyboard.rect = {right - round, y, round, h};
    symbol(*m_keyboard.glyph, 20.0F, m_state.keyboardOpen ? lock_ink::onAccent() : lock_ink::ink1());
    m_keyboard.glyph->setPosition(
        std::round(m_keyboard.rect.x + (round - m_keyboard.glyph->width()) * 0.5F), middle(*m_keyboard.glyph)
    );
    pill(*m_keyboard.bg, m_keyboard.rect, {Target::Keyboard, -1}, false, m_state.keyboardOpen ? lock_ink::accent() : none);
    right = m_keyboard.rect.x;
  }
  if (!m_state.layoutLabel.empty()) {
    words(*m_layout.label, m_state.layoutLabel, kNameMax * s, lock_ink::ink1());
    const float w = std::round(m_layout.label->width() + 2.0F * pad);
    m_layout.label->setPosition(std::round(right - w + pad), middle(*m_layout.label));
    if (m_state.layoutSwitches) {
      m_layout.rect = {right - w, y, w, h};
      pill(*m_layout.bg, m_layout.rect, {Target::Layout, -1}, false, none);
    }
  }
}

std::vector<AuthChrome::Hit> AuthChrome::controls() const {
  std::vector<Hit> shown;
  for (const Hit& hit : {Hit{Target::Peek, -1}, Hit{Target::Person, 0}, Hit{Target::People, -1}, Hit{Target::Session, -1},
                         Hit{Target::Layout, -1}, Hit{Target::Keyboard, -1}, Hit{Target::Power, -1}}) {
    if (!rectOf(hit).empty()) {
      shown.push_back(hit);
    }
  }
  return shown;
}

AuthChrome::Rect AuthChrome::rectOf(const Hit& control) const {
  switch (control.target) {
  case Target::Peek:
    return m_state.peek;
  case Target::Person:
    return m_pillRect;
  case Target::People:
    return m_moreRect;
  case Target::Session:
    return m_state.sessionLabel.empty() ? Rect{} : m_session.rect;
  case Target::Layout:
    return m_layout.rect;
  case Target::Keyboard:
    return m_state.keyboard ? m_keyboard.rect : Rect{};
  case Target::Power:
    return m_power.rect;
  case Target::None:
  case Target::Item:
  case Target::Menu:
    break;
  }
  return {};
}

// What a screen reader finds, and the ring round the control that has the keyboard's focus.
void AuthChrome::layoutControls(float s) {
  const std::vector<Hit> shown = controls();
  if (m_focus && !std::ranges::contains(shown, *m_focus)) {
    m_focus.reset();
  }
  for (std::size_t i = 0; i < m_areas.size(); ++i) {
    InputArea& area = *m_areas[i];
    area.setVisible(i < shown.size());
    if (i >= shown.size()) {
      continue;
    }
    const Rect rect = rectOf(shown[i]);
    area.setPosition(rect.x, rect.y);
    area.setSize(rect.w, rect.h);
    std::string name;
    Menu menu = Menu::None;
    switch (shown[i].target) {
    case Target::Peek:
      name = m_state.peekName;
      break;
    case Target::Person:
      name = m_state.people.front().name;
      break;
    case Target::People:
      name = m_state.otherPeople.empty() ? m_state.more : m_state.otherPeople;
      menu = Menu::People;
      break;
    case Target::Session:
      name = m_state.sessionName.empty() ? m_state.sessionLabel : m_state.sessionName + ", " + m_state.sessionLabel;
      menu = Menu::Session;
      break;
    case Target::Layout:
      name = m_state.layoutName + ", " + m_state.layoutLabel;
      break;
    case Target::Keyboard:
      name = m_state.keyboardName;
      break;
    default:
      name = m_state.powerName;
      menu = Menu::Power;
      break;
    }
    const bool expanded = menu != Menu::None && m_state.menu == menu;
    if (const Accessible& now = area.accessibleState();
        now.name != name || now.expanded != expanded || now.expandable != (menu != Menu::None)) {
      Accessible& state = area.accessibleState();
      state.name = std::move(name);
      state.expandable = menu != Menu::None;
      state.expanded = expanded;
    }
  }
  m_ring->setVisible(m_focus.has_value());
  if (m_focus) {
    const Rect rect = rectOf(*m_focus);
    const float out = Style::focusRingGap * s;
    m_ring->setPosition(rect.x - out, rect.y - out);
    m_ring->setSize(rect.w + out + out, rect.h + out + out);
    m_ring->setStyle(RoundedRectStyle{
        .fill = Color{.a = 0.0F}, .border = lock_ink::ink1(), .radius = rect.h * 0.5F + out, .borderWidth = Style::focusRingWidth * s
    });
  }
}

bool AuthChrome::pointAt(float x, float y) {
  std::optional<Hit> under;
  if (const Hit hit = hitTest(x, y); m_state.row && !rectOf(hit).empty()) {
    under = hit;
  }
  return std::exchange(m_under, under) != under;
}

void AuthChrome::dropFocus() { m_focus.reset(); }

InputArea* AuthChrome::focusedArea() const {
  const std::vector<Hit> shown = controls();
  const auto at = m_focus ? std::ranges::find(shown, *m_focus) : shown.end();
  return at == shown.end() ? nullptr : m_areas[static_cast<std::size_t>(at - shown.begin())];
}

int AuthChrome::itemCount() const {
  switch (m_state.menu) {
  case Menu::People:
    return static_cast<int>(m_state.people.size());
  case Menu::Session:
  case Menu::Power:
    return static_cast<int>(m_state.items.size());
  case Menu::None:
    break;
  }
  return 0;
}

AuthChrome::KeyAnswer AuthChrome::key(std::uint32_t sym, std::uint32_t modifiers) {
  const std::vector<Hit> shown = controls();
  const bool tab = sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab || sym == XKB_KEY_KP_Tab;
  if (m_group == nullptr || !m_group->visible() || shown.empty() || (!tab && !m_focus && m_state.menu == Menu::None)) {
    return {};
  }
  const auto count = static_cast<int>(shown.size());
  const int at = m_focus ? static_cast<int>(std::ranges::find(shown, *m_focus) - shown.begin()) : -1;
  if (tab) {
    const bool back = sym == XKB_KEY_ISO_Left_Tab || (modifiers & KeyMod::Shift) != 0;
    // Past either end the password has the focus.
    const int next = back ? (at < 0 ? count - 1 : at - 1) : at + 1;
    m_focus = next >= 0 && next < count ? std::optional(shown[static_cast<std::size_t>(next)]) : std::nullopt;
    return {.result = m_state.menu != Menu::None ? KeyResult::Close : KeyResult::Used};
  }
  if (const int items = itemCount(); items > 0) {
    const int first = m_state.menu == Menu::People ? static_cast<int>(listFirst()) : 0;
    const int now = m_state.hover;
    switch (sym) {
    case XKB_KEY_Up:
    case XKB_KEY_KP_Up:
      return {.result = KeyResult::Used, .hit = {Target::Item, now <= first ? items - 1 : now - 1}};
    case XKB_KEY_Down:
    case XKB_KEY_KP_Down:
      return {.result = KeyResult::Used, .hit = {Target::Item, now < first || now + 1 >= items ? first : now + 1}};
    case XKB_KEY_Home:
      return {.result = KeyResult::Used, .hit = {Target::Item, first}};
    case XKB_KEY_End:
      return {.result = KeyResult::Used, .hit = {Target::Item, items - 1}};
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space:
      if (now < first) {
        return {.result = KeyResult::Close};
      }
      return {.result = KeyResult::Press, .hit = {m_state.menu == Menu::People ? Target::Person : Target::Item, now}};
    case XKB_KEY_Escape:
      return {.result = KeyResult::Close};
    default:
      break;
    }
  }
  if (!m_focus) {
    return {};
  }
  switch (sym) {
  case XKB_KEY_Left:
  case XKB_KEY_KP_Left:
    m_focus = shown[static_cast<std::size_t>((at + count - 1) % count)];
    return {.result = KeyResult::Used};
  case XKB_KEY_Right:
  case XKB_KEY_KP_Right:
    m_focus = shown[static_cast<std::size_t>((at + 1) % count)];
    return {.result = KeyResult::Used};
  case XKB_KEY_Return:
  case XKB_KEY_KP_Enter:
  case XKB_KEY_space:
    return {.result = KeyResult::Press, .hit = *m_focus};
  case XKB_KEY_Up:
  case XKB_KEY_KP_Up:
  case XKB_KEY_Down:
  case XKB_KEY_KP_Down:
    return {.result = KeyResult::Used};
  case XKB_KEY_Escape:
    m_focus.reset();
    return {.result = KeyResult::Used};
  default:
    // A letter is the password's; Shift on its own way to one is not a letter yet.
    if (!KeySymbol::isModifier(sym)) {
      m_focus.reset();
    }
    break;
  }
  return {};
}

void AuthChrome::layoutMenu(Renderer& renderer, float s) {
  layoutPeopleList(renderer, s);
  if (m_state.menu == Menu::People) {
    return;
  }
  const bool open = m_state.menu != Menu::None && !m_state.items.empty();
  m_menuBg->setVisible(open);
  while (m_rows.size() < m_state.items.size()) {
    Row row;
    row.bg = addRect(*m_group);
    row.glyph = addGlyph(*m_group);
    row.label = addLabel(*m_group, FontWeight::Medium);
    m_rows.push_back(row);
  }
  m_rowRects.assign(m_state.items.size(), Rect{});
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    const Row& row = m_rows[i];
    const bool shown = open && i < m_state.items.size();
    for (auto* node : {static_cast<Node*>(row.bg), static_cast<Node*>(row.glyph), static_cast<Node*>(row.label)}) {
      node->setVisible(shown);
    }
  }
  if (!open) {
    m_menuRect = {};
    return;
  }

  // Power menu (rulebook 9.9 menu, concept C): thick glass, r 12, p 4, w 240, 8 above its control and aligned with it.
  const Chip& anchor = m_state.menu == Menu::Power ? m_power : m_session;
  const float w = kMenuWidth * s;
  const float h = (kMenuPad * 2.0F + kRowHeight * static_cast<float>(m_state.items.size())) * s;
  // The row's session stands at its start, so its menu opens from there.
  const float x = m_state.row && m_state.menu == Menu::Session ? anchor.rect.x : anchor.rect.x + anchor.rect.w - w;
  const float y = anchor.rect.y - kGap * s - h;
  m_menuRect = {x, y, w, h};
  m_menuBg->setPosition(x, y);
  m_menuBg->setSize(w, h);
  m_menuBg->setStyle(RoundedRectStyle{.fill = lock_ink::glassThick(), .border = lock_ink::edge(), .radius = Style::scaledRadius(Tokens::componentMenuRadius, s), .borderWidth = 0.5F * s});

  for (std::size_t i = 0; i < m_state.items.size(); ++i) {
    const Item& item = m_state.items[i];
    const Row& row = m_rows[i];
    const float rx = x + kMenuPad * s;
    const float ry = y + (kMenuPad + kRowHeight * static_cast<float>(i)) * s;
    const float rw = w - kMenuPad * 2.0F * s;
    const float rh = kRowHeight * s;
    m_rowRects[i] = {rx, ry, rw, rh};
    const bool lit = static_cast<int>(i) == m_state.hover || static_cast<int>(i) == m_state.current;
    row.bg->setVisible(lit);
    row.bg->setPosition(rx, ry);
    row.bg->setSize(rw, rh);
    row.bg->setStyle(RoundedRectStyle{.fill = lock_ink::rowOn(), .radius = Style::scaledRadius(Tokens::radiusR8, s)});

    float textX = rx + Tokens::spaceP8 * s;
    row.glyph->setVisible(!item.glyph.empty());
    if (!item.glyph.empty()) {
      row.glyph->setGlyph(item.glyph);
      row.glyph->setGlyphSize(16.0F * s);
      row.glyph->setColor(lock_ink::ink1());
      row.glyph->measure(renderer);
      row.glyph->setPosition(std::round(textX), std::round(ry + (rh - row.glyph->height()) * 0.5F));
      textX += 16.0F * s + Tokens::spaceP8 * s;
    }
    row.label->setText(item.label);
    row.label->setFontSize(Tokens::typeBody.size * s);
    row.label->setColor(lock_ink::ink1());
    row.label->setMaxWidth(rx + rw - 12.0F * s - textX);
    row.label->measure(renderer);
    row.label->setPosition(std::round(textX), std::round(ry + (rh - row.label->height()) * 0.5F));
  }
}

void AuthChrome::layoutPeople(Renderer& renderer, float bottom, float s) {
  const bool shown = !m_state.people.empty();
  const bool more = m_state.people.size() > 1;
  m_pill->setVisible(shown);
  m_first.bg->setVisible(false);
  m_first.name->setVisible(shown);
  for (auto* node : {static_cast<Node*>(m_moreBg), static_cast<Node*>(m_more), static_cast<Node*>(m_moreGlyph)}) {
    node->setVisible(more);
  }
  if (!shown) {
    m_first.avatar.setVisible(false);
    m_first.state->setVisible(false);
    m_pillRect = {};
    m_moreRect = {};
    return;
  }

  // One person: avatar 32, name over "Logged in" (alone in the middle without it), and "N more" at the end.
  const AuthPerson& person = m_state.people.front();
  const float x = std::round(kEdge * s);
  const float h = std::round(kPill * s);
  const float y = std::round(bottom) - h;
  const float pad = Tokens::spaceP8 * s;
  const float avatar = std::round(kPillAvatar * s);
  Label& name = *m_first.name;
  name.setText(person.name);
  name.setFontSize(Tokens::typeHeadline.size * s);
  name.setColor(lock_ink::ink1());
  name.setMaxWidth(kNameMax * s);
  name.setEllipsize(TextEllipsize::End);
  name.measure(renderer);
  Label& state = *m_first.state;
  state.setVisible(person.loggedIn);
  state.setText(m_state.loggedIn);
  state.setFontSize(Tokens::typeFootnote.size * s);
  state.setColor(lock_ink::ink2());
  state.measure(renderer);
  const float textX = x + pad + avatar + 10.0F * s;
  const float textW = std::max(name.width(), person.loggedIn ? state.width() : 0.0F);
  float w = textX + textW + 16.0F * s - x;
  if (more) {
    m_more->setText(m_state.more);
    m_more->setFontSize(Tokens::typeFootnote.size * s);
    m_more->setColor(lock_ink::ink1());
    m_more->measure(renderer);
    const bool open = m_state.menu == Menu::People;
    m_moreGlyph->setGlyph(open ? "chevron-down" : "chevron-up");
    m_moreGlyph->setGlyphSize(14.0F * s);
    m_moreGlyph->setColor(lock_ink::ink1());
    m_moreGlyph->measure(renderer);
    const float bh = std::round(kMore * s);
    const float bw = std::round(12.0F * s + m_more->width() + (6.0F + 14.0F + 10.0F) * s);
    const float bx = std::round(x + w);
    const float by = std::round(y + (h - bh) * 0.5F);
    m_moreRect = {bx, by, bw, bh};
    m_moreBg->setPosition(bx, by);
    m_moreBg->setSize(bw, bh);
    m_moreBg->setStyle(
        RoundedRectStyle{.fill = open ? lock_ink::fill3() : lock_ink::fill2(), .radius = bh * 0.5F}
    );
    m_more->setPosition(std::round(bx + 12.0F * s), std::round(by + (bh - m_more->height()) * 0.5F));
    m_moreGlyph->setPosition(
        std::round(bx + bw - 24.0F * s), std::round(by + (bh - m_moreGlyph->height()) * 0.5F)
    );
    w += bw + pad;
  } else {
    m_moreRect = {};
  }
  w = std::round(w);
  m_pillRect = {x, y, w, h};
  m_pill->setPosition(x, y);
  m_pill->setSize(w, h);
  m_pill->setStyle(RoundedRectStyle{
      .fill = lock_ink::glass(), .border = lock_ink::edge(), .radius = h * 0.5F, .borderWidth = 0.5F * s
  });
  m_first.avatar.layout(
      renderer, person, x + pad, std::round(y + (h - avatar) * 0.5F), avatar, lock_ink::popover(),
      lock_ink::success()
  );
  const float line = 16.0F * s;
  if (person.loggedIn) {
    name.setPosition(std::round(textX), std::round(y + pad + (line - name.height()) * 0.5F));
    state.setPosition(std::round(textX), std::round(y + pad + line + (line - state.height()) * 0.5F));
  } else {
    name.setPosition(std::round(textX), std::round(y + (h - name.height()) * 0.5F));
  }
}

// The others: rows of 44 over the pill, five at a time; one more shows by scrolling.
void AuthChrome::layoutPeopleList(Renderer& renderer, float s) {
  const std::size_t first = listFirst();
  const std::size_t count = m_state.people.size() > first ? m_state.people.size() - first : 0;
  const Rect& anchor = m_state.row ? m_moreRect : m_pillRect;
  const bool open = m_state.menu == Menu::People && count > 0;
  m_list->setVisible(open);
  m_thumb->setVisible(false);
  if (!open) {
    m_scroll = 0.0F;
    if (m_state.menu == Menu::People) {
      m_menuBg->setVisible(false);
      m_menuRect = {};
    }
    return;
  }
  for (const Row& row : m_rows) {
    for (auto* node : {static_cast<Node*>(row.bg), static_cast<Node*>(row.glyph), static_cast<Node*>(row.label)}) {
      node->setVisible(false);
    }
  }
  m_rowRects.clear();
  while (m_people.size() < count) {
    PersonRow& row = m_people.emplace_back();
    row.bg = addRect(*m_list);
    row.avatar.build(*m_list);
    row.name = addLabel(*m_list, FontWeight::SemiBold);
    row.state = addLabel(*m_list, FontWeight::Normal);
  }

  const float pad = kMenuPad * s;
  const float rowH = Tokens::componentPersonRow * s;
  // No taller than the room above the pill, on a small screen at a large scale.
  const float room = std::floor((anchor.y - (kGap + kEdge + kMenuPad * 2.0F) * s) / rowH);
  const float rows = std::max(1.0F, std::min({static_cast<float>(count), static_cast<float>(Tokens::componentPersonRows), room}));
  const float w = kListWidth * s;
  const float viewH = std::round(rows * rowH);
  const float h = viewH + 2.0F * pad;
  const float x = anchor.x;
  const float y = std::round(anchor.y - kGap * s - h);
  m_scrollMax = std::max(0.0F, static_cast<float>(count) * rowH - viewH);
  m_scroll = std::clamp(m_scroll, 0.0F, m_scrollMax);
  if (m_state.hover >= static_cast<int>(first) && m_state.hover != m_shownHover) {
    // The arrows may go past what shows.
    const float at = static_cast<float>(m_state.hover - static_cast<int>(first)) * rowH;
    // Not std::clamp: rounded to whole pixels, a list of one row can be lower than its row.
    m_scroll = std::min(std::max(m_scroll, at + rowH - viewH), at);
    m_scroll = std::clamp(m_scroll, 0.0F, m_scrollMax);
  }
  m_shownHover = m_state.hover;
  const bool scrolls = m_scrollMax > 0.0F;
  m_menuRect = {x, y, w, h};
  m_menuBg->setVisible(true);
  m_menuBg->setPosition(x, y);
  m_menuBg->setSize(w, h);
  const float radius = Style::scaledRadius(Tokens::radiusR20, s);
  m_menuBg->setStyle(RoundedRectStyle{
      .fill = lock_ink::glassThick(), .border = lock_ink::edge(), .radius = radius, .borderWidth = 0.5F * s
  });
  m_list->setPosition(x, y + pad);
  m_list->setSize(w, viewH);
  const float rowW = w - 2.0F * pad - (scrolls ? 12.0F * s : 0.0F);
  for (std::size_t i = 0; i < m_people.size(); ++i) {
    PersonRow& row = m_people[i];
    const float top = std::round(static_cast<float>(i) * rowH - m_scroll);
    const bool shown = i < count && top + rowH > 0.0F && top < viewH;
    row.name->setVisible(shown);
    row.state->setVisible(shown && m_state.people[i + first].loggedIn);
    row.bg->setVisible(shown && m_state.hover == static_cast<int>(i + first));
    if (!shown) {
      row.avatar.setVisible(false);
      row.rect = {};
      continue;
    }
    layoutPersonRow(renderer, row, m_state.people[i + first], {pad, top, rowW, rowH}, s);
    // Where the pointer finds it: the part inside the list, on the surface.
    const float from = std::max(top, 0.0F);
    row.rect = {x + pad, y + pad + from, rowW, std::min(top + rowH, viewH) - from};
  }
  if (scrolls) {
    m_thumb->setVisible(true);
    const float track = h - 2.0F * radius;
    const float thumb = std::max(Tokens::componentScrollbarMinLength * s, track * viewH / (viewH + m_scrollMax));
    m_thumb->setPosition(x + w - 8.0F * s, std::round(y + radius + (track - thumb) * m_scroll / m_scrollMax));
    m_thumb->setSize(Tokens::componentScrollbarWidth * s, thumb);
    m_thumb->setStyle(RoundedRectStyle{.fill = lock_ink::ink3(), .radius = Tokens::componentScrollbarWidth * 0.5F * s});
  }
}

void AuthChrome::layoutPersonRow(
    Renderer& renderer, PersonRow& row, const AuthPerson& person, const Rect& rect, float s
) {
  row.bg->setPosition(rect.x, rect.y);
  row.bg->setSize(rect.w, rect.h);
  row.bg->setStyle(RoundedRectStyle{
      .fill = lock_ink::rowOn(), .radius = Style::scaledRadius(Tokens::radiusR20 - Tokens::componentMenuPadding, s)
  });
  const float avatar = std::round(Tokens::componentPersonAvatar * s);
  const float ax = rect.x + Tokens::spaceP8 * s;
  row.avatar.layout(
      renderer, person, ax, std::round(rect.y + (rect.h - avatar) * 0.5F), avatar, lock_ink::popover(),
      lock_ink::success()
  );
  float end = rect.x + rect.w - Tokens::spaceP12 * s;
  if (person.loggedIn) {
    row.state->setText(m_state.loggedIn);
    row.state->setFontSize(Tokens::typeFootnote.size * s);
    row.state->setColor(lock_ink::ink2());
    row.state->measure(renderer);
    end -= row.state->width();
    row.state->setPosition(std::round(end), std::round(rect.y + (rect.h - row.state->height()) * 0.5F));
    end -= Tokens::spaceP12 * s;
  }
  const float textX = ax + avatar + Tokens::spaceP12 * s;
  row.name->setText(person.name);
  row.name->setFontSize(Tokens::typeHeadline.size * s);
  row.name->setColor(lock_ink::ink1());
  row.name->setMaxWidth(end - textX);
  row.name->setEllipsize(TextEllipsize::End);
  row.name->measure(renderer);
  row.name->setPosition(std::round(textX), std::round(rect.y + (rect.h - row.name->height()) * 0.5F));
}

bool AuthChrome::scroll(float x, float y, float delta) {
  if (m_state.menu != Menu::People || !m_menuRect.contains(x, y)) {
    return false;
  }
  m_scroll = std::clamp(m_scroll + delta, 0.0F, m_scrollMax);
  return true;
}

AuthChrome::Hit AuthChrome::hitTest(float x, float y) const {
  if (m_shown < 0.5F) {
    return {};
  }
  if (m_state.menu != Menu::None && m_menuRect.contains(x, y)) {
    for (std::size_t i = 0; m_state.menu == Menu::People && i < m_people.size(); ++i) {
      if (m_people[i].rect.contains(x, y)) {
        return {Target::Person, static_cast<int>(i + listFirst())};
      }
    }
    for (std::size_t i = 0; i < m_rowRects.size(); ++i) {
      if (m_rowRects[i].contains(x, y)) {
        return {Target::Item, static_cast<int>(i)};
      }
    }
    return {Target::Menu, -1};
  }
  if (m_state.peek.contains(x, y)) {
    return {Target::Peek, -1};
  }
  if (m_power.rect.contains(x, y)) {
    return {Target::Power, -1};
  }
  if (m_state.keyboard && m_keyboard.rect.contains(x, y)) {
    return {Target::Keyboard, -1};
  }
  if (m_layout.rect.contains(x, y)) {
    return {Target::Layout, -1};
  }
  if (!m_state.sessionLabel.empty() && m_session.rect.contains(x, y)) {
    return {Target::Session, -1};
  }
  if (m_moreRect.contains(x, y)) {
    return {Target::People, -1};
  }
  if (m_pillRect.contains(x, y)) {
    return {Target::Person, 0};
  }
  return {};
}
