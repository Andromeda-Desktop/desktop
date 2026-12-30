#include "shell/auth/auth_chrome.h"

#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/lock_ink.h"
#include "tokens/menu.h"
#include "tokens/person.h"
#include "tokens/scrollbar.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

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
  for (Chip* chip : {&m_session, &m_power, &m_keyboard}) {
    chip->bg = addRect(*m_group);
    chip->glyph = addGlyph(*m_group);
    chip->label = addLabel(*m_group, FontWeight::Medium);
  }
  m_session.glyph->setGlyph("chevron-up");
  m_power.glyph->setGlyph("power");
  m_keyboard.glyph->setGlyph("keyboard");
  m_menuBg = addRect(*m_group);

  const auto buildRow = [](Node& parent, PersonRow& row) {
    row.bg = addRect(parent);
    row.avatar.build(parent);
    row.name = addLabel(parent, FontWeight::SemiBold);
    row.state = addLabel(parent, FontWeight::Normal);
  };
  m_pill = addRect(*m_group);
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

void AuthChrome::layout(Renderer& renderer, float sw, float sh, float scale, float keyboardTop, float keyboardW) {
  const float s = std::max(0.1F, scale);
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
  layoutMenu(renderer, s);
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
  const float x = anchor.rect.x + anchor.rect.w - w;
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
  const std::size_t count = m_state.people.empty() ? 0 : m_state.people.size() - 1;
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
  const float room = std::floor((m_pillRect.y - (kGap + kEdge + kMenuPad * 2.0F) * s) / rowH);
  const float rows = std::max(1.0F, std::min({static_cast<float>(count), static_cast<float>(Tokens::componentPersonRows), room}));
  const float w = kListWidth * s;
  const float viewH = std::round(rows * rowH);
  const float h = viewH + 2.0F * pad;
  const float x = m_pillRect.x;
  const float y = std::round(m_pillRect.y - kGap * s - h);
  m_scrollMax = std::max(0.0F, static_cast<float>(count) * rowH - viewH);
  m_scroll = std::clamp(m_scroll, 0.0F, m_scrollMax);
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
    row.state->setVisible(shown && m_state.people[i + 1].loggedIn);
    row.bg->setVisible(shown && m_state.hover == static_cast<int>(i) + 1);
    if (!shown) {
      row.avatar.setVisible(false);
      row.rect = {};
      continue;
    }
    layoutPersonRow(renderer, row, m_state.people[i + 1], {pad, top, rowW, rowH}, s);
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
  if (m_state.menu != Menu::None && m_menuRect.contains(x, y)) {
    for (std::size_t i = 0; m_state.menu == Menu::People && i < m_people.size(); ++i) {
      if (m_people[i].rect.contains(x, y)) {
        return {Target::Person, static_cast<int>(i) + 1};
      }
    }
    for (std::size_t i = 0; i < m_rowRects.size(); ++i) {
      if (m_rowRects[i].contains(x, y)) {
        return {Target::Item, static_cast<int>(i)};
      }
    }
    return {Target::Menu, -1};
  }
  if (m_power.rect.contains(x, y)) {
    return {Target::Power, -1};
  }
  if (m_state.keyboard && m_keyboard.rect.contains(x, y)) {
    return {Target::Keyboard, -1};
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
