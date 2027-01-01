#include "shell/auth/auth_column.h"

#include "shell/auth/lock_ink.h"
#include "shell/auth/person_avatar.h"

#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <utility>

namespace {
  constexpr float kInitialFontSize = 26.0F;

  // Unlock glyphs (rulebook 9.15): symbol 16 in a 24 slot, 4 between slots.
  constexpr float kMethodSlot = 24.0F;
  constexpr float kMethodGlyph = 16.0F;
  constexpr const float& kMethodGap = Tokens::spaceP4;
  // Face: the scan line goes down and back up in 2 x 1.2 s. Fingerprint: the ridges light bottom to top in 0.9 s.
  constexpr float kFaceScanMs = 2400.0F;
  constexpr float kFingerReadMs = 900.0F;
  // A fingerprint glyph that appears greets once: one read, then the lit copy fades.
  constexpr float kFingerGreetMs = 1200.0F;
  constexpr float kMissHoldMs = 1500.0F;

  float smoothstep(float t) {
    const float v = std::clamp(t, 0.0F, 1.0F);
    return v * v * (3.0F - 2.0F * v);
  }

  Node* addGroup(Node& parent) { return parent.addChild(std::make_unique<Node>()); }

  RectNode* addRect(Node& parent) {
    auto rect = std::make_unique<RectNode>();
    rect->setHitTestVisible(false);
    return static_cast<RectNode*>(parent.addChild(std::move(rect)));
  }

  Glyph* addGlyph(Node& parent) { return static_cast<Glyph*>(parent.addChild(std::make_unique<Glyph>())); }

  std::string dots(std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
      out += "●";
    }
    return out;
  }

} // namespace

void AuthColumn::build(Node& root, AnimationManager& animations, Node* clockRoot) {
  m_animations = &animations;
  m_group = addGroup(root);
  m_group->setZIndex(6);

  m_island = addRect(*m_group);
  m_batteryGlyph = addGlyph(*m_group);
  m_batteryText = addLockLabel(*m_group, FontWeight::SemiBold, true);
  m_batteryText->setFontFeatures("tnum");
  m_networkGlyph = addGlyph(*m_group);
  m_layoutText = addLockLabel(*m_group, FontWeight::SemiBold, true);

  m_glanceGroup = addGroup(*m_group);
  m_clockApart = clockRoot != nullptr;
  m_clockGroup = addGroup(m_clockApart ? *clockRoot : *m_glanceGroup);
  m_clockWaiting = false;
  m_clockAnim = 0;
  m_clockReady = 1.0F;
  m_clockGone = 0.0F;
  m_clock.build(*m_clockGroup, animations);
  m_inkDrawn = {};
  m_cutInk.build(*m_clockGroup, &animations);
  m_restGroup = addGroup(*m_glanceGroup);
  m_greeting.build(*m_restGroup, animations);
  m_greetingPlayed = 0;
  m_logo.build(*m_glanceGroup, animations);
  m_logoPlayed = 0;
  m_greetingAfterLogo = false;
  m_glanceHint = addLockLabel(*m_glanceGroup, FontWeight::Medium, true);

  m_eye.build(*m_group, animations);

  m_foot = addRect(*m_group);
  m_foot->setVisible(false);
  m_columnGroup = addGroup(*m_group);
  m_sheet = addRect(*m_columnGroup);
  m_card = addRect(*m_columnGroup);
  m_cardGlyph = addGlyph(*m_columnGroup);
  m_cardTitle = addLockLabel(*m_columnGroup, FontWeight::SemiBold, false);
  m_cardBody = addLockLabel(*m_columnGroup, FontWeight::Medium, false);

  m_avatar = addRect(*m_columnGroup);
  m_avatarImage = static_cast<Image*>(m_columnGroup->addChild(std::make_unique<Image>()));
  m_avatarShown.clear();
  m_initial = addLockLabel(*m_columnGroup, FontWeight::SemiBold, false);
  m_name = addLockLabel(*m_columnGroup, FontWeight::SemiBold, true);

  m_capsuleGroup = addGroup(*m_columnGroup);
  m_capsule = addRect(*m_capsuleGroup);
  m_field = addLockLabel(*m_capsuleGroup, FontWeight::Medium, false);
  m_go = addRect(*m_capsuleGroup);
  m_goGlyph = addGlyph(*m_capsuleGroup);
  m_peekGlyph = addGlyph(*m_capsuleGroup);
  for (std::size_t i = 0; i < m_methods.size(); ++i) {
    MethodGlyph& method = m_methods[i];
    method.slot = addGroup(*m_capsuleGroup);
    method.slot->setVisible(false);
    method.base = addGlyph(*method.slot);
    method.clip = addGroup(*method.slot);
    method.clip->setClipChildren(true);
    if (i == 0) {
      method.line = addRect(*method.clip);
      method.line->setVisible(false);
    } else {
      method.overlay = addGlyph(*method.clip);
      method.overlay->setVisible(false);
    }
  }

  m_hint = addLockLabel(*m_columnGroup, FontWeight::Medium, true);
  m_owner = addLockLabel(*m_columnGroup, FontWeight::Medium, true);
}

void AuthColumn::setState(State state) { m_state = std::move(state); }

const AuthRect* AuthColumn::covering() const noexcept {
  // The glass is drawn over the surface: where an open sheet reaches the clock, the digits stay ink under the sheet.
  if (!m_cardOver.empty()) {
    return &m_cardOver;
  }
  return m_unlocking && !m_place.sheet.empty() ? &m_place.sheet : nullptr;
}

bool AuthColumn::clockShows() const { return m_group->visible() && m_glanceGroup->visible(); }

AuthRect AuthColumn::clockArea(Renderer& renderer) const {
  if (!m_place.clock || !clockShows()) {
    return {};
  }
  AuthRect area = m_clock.digitsBounds(renderer);
  if (area.empty()) {
    const float w = 3.0F * m_place.clockSize;
    area = {m_place.clockCentred ? m_place.clockX - w * 0.5F : m_place.clockX, m_place.clockY, w, m_place.clockHeight()};
  }
  if (const AuthRect date = m_clock.dateBounds(); !m_place.date.empty() && !date.empty()) {
    const float left = std::min(area.x, date.x);
    const float top = std::min(area.y, date.y);
    area = {left, top, std::max(area.right(), date.right()) - left, std::max(area.bottom(), date.bottom()) - top};
  }
  return area;
}

AuthRect AuthColumn::clockInkArea(Renderer& renderer) const {
  if (!m_glassDrawn) {
    return clockArea(renderer);
  }
  return m_place.clock && clockShows() && !m_place.date.empty() ? m_clock.dateBounds() : AuthRect{};
}

bool AuthColumn::meetsAccount(const GlassCoverage& glass) const noexcept {
  if (!m_group->visible() || (!m_unlocking && !m_columnGroup->visible())) {
    return false;
  }
  return accountArea(m_place, m_scale)
      .meets({
          static_cast<float>(glass.x), static_cast<float>(glass.y), static_cast<float>(glass.width),
          static_cast<float>(glass.height)
      });
}

GlassCoverage AuthColumn::clockGlassMask(Renderer& renderer) const {
  GlassCoverage mask = clockShows() ? m_clock.mask(renderer, m_state, covering()) : GlassCoverage{};
  return meetsAccount(mask) ? GlassCoverage{} : mask;
}

void AuthColumn::setClockGlassDrawn(bool drawn) {
  m_glassDrawn = drawn;
  m_clock.setGlassDrawn(drawn || m_cutInk.shown());
}

GlassCoverage AuthColumn::clockInkMask(Renderer& renderer) const {
  if (m_state.clockGlass || !m_state.inkIsDigits() || !clockShows()) {
    return {};
  }
  ClockState covered = m_state;
  covered.clockGlass = true;
  return m_clock.mask(renderer, covered, covering());
}

void AuthColumn::setClockInkFront(Renderer& renderer, const GlassCoverage& mask, std::vector<std::uint8_t> front) {
  InkDrawn now;
  if (!front.empty() && front.size() == mask.alpha.size()) {
    now = {.mask = mask, .front = std::move(front), .ink = {}};
    if (m_state.clockGradientFrom != 0 || m_state.clockGradientTo != 0) {
      now.ink = {.colour = rgbaHex(m_state.clockGradientFrom), .gradientTo = rgbaHex(m_state.clockGradientTo)};
    } else {
      now.ink.colour = m_state.clockInk != 0 ? rgbaHex(m_state.clockInk) : lock_ink::ink1();
      now.ink.colour.a *= m_state.clockTint ? ClockView::kTintShare : 1.0F;
    }
  }
  if (now == m_inkDrawn) {
    return;
  }
  m_inkDrawn = std::move(now);
  // An empty front takes it away.
  m_cutInk.draw(renderer, m_inkDrawn.mask, {}, m_inkDrawn.front, m_inkDrawn.ink);
  m_clock.setGlassDrawn(m_glassDrawn || m_cutInk.shown());
}

void AuthColumn::setClockInkWhole(bool whole) { m_cutInk.setWhole(whole); }

void AuthColumn::dropClockInk() {
  m_inkDrawn = {};
  m_cutInk.drop();
}

void AuthColumn::setClockGlassInk(glass::Ink ink, bool animate) { m_clock.setGlassInk(ink, animate); }

void AuthColumn::layout(Renderer& renderer, float sw, float sh, float scale) {
  layout(
      renderer,
      placeAuth(
          {.sw = sw,
           .sh = sh,
           .scale = scale,
           .greeting = !m_state.greetingText.empty(),
           .logo = m_state.logo,
           .reasonCard = !m_state.reasonTitle.empty()}
      ),
      sw, scale
  );
}

void AuthColumn::layout(
    Renderer& renderer, const AuthPlacement& place, float sw, float scale, std::string_view shown
) {
  // An empty placeholder means the session is not locked (or blacked out): draw nothing.
  m_group->setVisible(!m_state.placeholder.empty());
  applyClock();
  if (m_state.placeholder.empty()) {
    m_eye.hide();
    return;
  }
  const float s = std::max(0.1F, scale);
  m_place = place;
  m_scale = s;
  const float cx = place.columnCx;
  const auto snap = [](float v) { return std::round(v); };

  const float capW = place.capsule.w;
  const float capH = place.capsule.h;
  const float capX = place.capsule.x;
  const float capY = place.capsule.y;
  m_capsuleRect = {capX, capY, capW, capH};

  m_capsuleGroup->setPosition(capX, capY);
  m_capsuleGroup->setOpacity(m_state.inputOff ? 0.6F : 1.0F);
  m_capsule->setPosition(0.0F, 0.0F);
  m_capsule->setSize(capW, capH);
  const bool inSheet = !place.sheet.empty();
  m_capsule->setStyle(
      RoundedRectStyle{
          // Concept C: the capsule is regular glass (40 %). Over the picture's shade it is clear, as the clock's is.
          .fill = m_fieldGlass     ? rgba(0.0F, 0.0F, 0.0F, 0.0F)
              : inSheet           ? lock_ink::fill1()
              : place.columnRests ? lock_ink::fill3()
                                  : lock_ink::glass(),
          .border = m_fieldGlass || inSheet ? Color{} : place.columnRests ? lock_ink::zoneEdge() : lock_ink::edge(),
          .radius = capH * 0.5F,
          .borderWidth = m_fieldGlass || inSheet ? 0.0F : (place.columnRests ? 1.0F : 0.5F) * s,
      }
  );

  const bool typing = m_state.passwordLength > 0;
  const bool plain = typing && !shown.empty();
  if (plain) {
    m_field->setSensitive(true);
  }
  m_field->setFontSize((typing && !plain ? Tokens::typeTitle3.size : Tokens::typeBody.size) * s);
  m_field->setColor(typing ? lock_ink::ink1() : lock_ink::ink3());
  if (plain) {
    m_field->setText(shown);
  } else {
    // The letters are wiped as sensitive text before the field takes anything else.
    m_field->setText(typing ? dots(m_state.passwordLength) : m_state.placeholder);
    m_field->setSensitive(false);
  }
  // The end holds the go button, or one 24 slot per unlock glyph, 4 apart.
  const int methodCount = m_state.trailing == Trailing::Methods
      ? static_cast<int>(m_state.face.shown) + static_cast<int>(m_state.fingerprint.shown)
      : 0;
  const float trailingW = m_state.trailing == Trailing::None ? 0.0F
      : m_state.trailing == Trailing::Methods
      ? static_cast<float>(methodCount) * kMethodSlot * s + static_cast<float>(std::max(0, methodCount - 1)) * kMethodGap * s
            + 8.0F * s
      : 24.0F * s + 8.0F * s;
  const bool peek = typing && m_state.peek && m_state.trailing == Trailing::Go;
  const float peekW = peek ? (kMethodSlot + kMethodGap) * s : 0.0F;
  // Picture: the avatar stands at the field's start, and the button fills its height as the avatar does.
  const float avatar = (place.columnRests ? 32.0F : 64.0F) * s;
  const float fieldPad = place.columnRests ? 8.0F * s : 0.0F;
  const float textX = place.columnRests ? fieldPad + avatar + 12.0F * s : 16.0F * s;
  m_field->setMaxWidth(capW - textX - trailingW - peekW - 8.0F * s);
  m_field->setMaxLines(1);
  // Of a long password what was typed last shows.
  m_field->setEllipsize(typing ? TextEllipsize::Start : TextEllipsize::End);
  m_field->measure(renderer);
  m_field->setPosition(snap(textX), snap((capH - m_field->height()) * 0.5F));

  const bool go = m_state.trailing == Trailing::Go || m_state.trailing == Trailing::Checking;
  const float goSize = (place.columnRests ? 32.0F : 24.0F) * s;
  const float goX = capW - 8.0F * s - goSize;
  const float goY = (capH - goSize) * 0.5F;
  m_go->setVisible(go);
  m_goGlyph->setVisible(go);
  m_go->setPosition(goX, goY);
  m_go->setSize(goSize, goSize);
  if (go) {
    m_go->setStyle(RoundedRectStyle{.fill = lock_ink::accent(), .radius = goSize * 0.5F});
    m_go->setOpacity(m_state.trailing == Trailing::Checking ? 0.5F : 1.0F);
    m_goGlyph->setGlyph("arrow-right");
    m_goGlyph->setGlyphSize((place.columnRests ? 16.0F : 12.0F) * s);
    m_goGlyph->setColor(lock_ink::onAccent());
    m_goGlyph->measure(renderer);
    m_goGlyph->setPosition(
        snap(goX + (goSize - m_goGlyph->width()) * 0.5F), snap(goY + (goSize - m_goGlyph->height()) * 0.5F)
    );
  }
  m_peekGlyph->setVisible(peek);
  m_peekRect = {};
  if (peek) {
    const float slot = kMethodSlot * s;
    const float x = snap(goX - peekW);
    const float y = snap((capH - slot) * 0.5F);
    m_peekRect = {capX + x, capY + y, slot, slot};
    m_peekGlyph->setGlyph(plain ? "eye-off" : "eye");
    m_peekGlyph->setGlyphSize(kMethodGlyph * s);
    m_peekGlyph->setColor(plain ? lock_ink::ink1() : lock_ink::ink2());
    m_peekGlyph->measure(renderer);
    m_peekGlyph->setPosition(
        snap(x + (slot - m_peekGlyph->width()) * 0.5F), snap(y + (slot - m_peekGlyph->height()) * 0.5F)
    );
  }
  layoutMethods(renderer, place.columnRests ? capW - 12.0F * s - 24.0F * s : goX, capH, s);

  // Name (title-3) 16 above the capsule, avatar 64 12 above the name; Minimal shows neither. Picture: the name 12 above
  // the field, the avatar in it.
  m_name->setVisible(place.account);
  m_avatar->setVisible(place.account);
  m_name->setFontSize(Tokens::typeTitle3.size * s);
  m_name->setLineHeight(Tokens::typeTitle3.line * s);
  m_name->setColor(lock_ink::ink1());
  m_name->setText(m_state.user);
  m_name->setMaxWidth(320.0F * s);
  m_name->setEllipsize(TextEllipsize::End);
  m_name->measure(renderer);
  const float nameH = Tokens::typeTitle3.line * s;
  const float nameY = capY - (place.columnRests ? 12.0F : 16.0F) * s - nameH;
  m_name->setPosition(snap(cx - m_name->width() * 0.5F), snap(nameY + (nameH - m_name->height()) * 0.5F));

  const float avatarX = snap(place.columnRests ? capX + fieldPad : cx - avatar * 0.5F);
  const float avatarY = snap(place.columnRests ? capY + (capH - avatar) * 0.5F : nameY - 12.0F * s - avatar);
  m_avatar->setPosition(avatarX, avatarY);
  m_avatar->setSize(avatar, avatar);
  m_avatar->setStyle(RoundedRectStyle{.fill = personColor(m_state.login), .radius = avatar * 0.5F});
  if (m_state.avatarPath != m_avatarShown) {
    m_avatarShown = !m_state.avatarPath.empty()
            && m_avatarImage->load(
                   renderer, m_state.avatarPath,
                   {.targetSize = static_cast<int>(avatar), .mipmap = true, .decode = {.centerSquareCrop = true}}
               ) != ImageLoad::Failed
        ? m_state.avatarPath
        : std::string{};
    if (m_avatarShown.empty()) {
      m_avatarImage->clear(renderer);
    }
  }
  const bool picture = place.account && !m_avatarShown.empty();
  m_avatarImage->setVisible(picture);
  m_initial->setVisible(place.account && !picture);
  m_avatarImage->setPosition(avatarX, avatarY);
  m_avatarImage->setSize(avatar, avatar);
  m_avatarImage->setRadius(avatar * 0.5F);
  m_initial->setFontSize((place.columnRests ? kInitialFontSize * 0.5F : kInitialFontSize) * s);
  m_initial->setColor(lock_ink::onAccent());
  m_initial->setText(personInitial(m_state.user));
  m_initial->measure(renderer);
  m_initial->setPosition(
      snap(avatarX + (avatar - m_initial->width()) * 0.5F), snap(avatarY + (avatar - m_initial->height()) * 0.5F)
  );

  // Hint (up to 2 lines) 12 below the capsule; owner message 24 below the hint. Both keep their place when empty.
  const float footLine = Tokens::typeFootnote.line * s;
  const float hintY = capY + capH + 12.0F * s;
  m_hint->setVisible(!m_state.hint.empty());
  if (!m_state.hint.empty()) {
    m_hint->setFontSize(Tokens::typeFootnote.size * s);
    m_hint->setLineHeight(footLine);
    m_hint->setColor(m_state.hintError ? lock_ink::dangerText() : lock_ink::ink2());
    m_hint->setText(m_state.hint);
    m_hint->setMaxWidth(320.0F * s);
    m_hint->setMaxLines(2);
    m_hint->setTextAlign(TextAlign::Center);
    m_hint->setEllipsize(TextEllipsize::End);
    m_hint->measure(renderer);
    m_hint->setPosition(snap(cx - m_hint->width() * 0.5F), snap(hintY));
  }
  const float hintH = m_state.hint.empty() ? footLine : std::max(footLine, m_hint->height());
  m_owner->setVisible(!m_state.ownerMessage.empty());
  if (!m_state.ownerMessage.empty()) {
    m_owner->setFontSize(Tokens::typeFootnote.size * s);
    m_owner->setLineHeight(footLine);
    m_owner->setColor(lock_ink::ink2());
    m_owner->setText(m_state.ownerMessage);
    m_owner->setMaxWidth(320.0F * s);
    m_owner->setMaxLines(2);
    m_owner->setTextAlign(TextAlign::Center);
    m_owner->measure(renderer);
    m_owner->setPosition(snap(cx - m_owner->width() * 0.5F), snap(hintY + hintH + 24.0F * s));
    // Glance: the sheet grows down to hold the owner message with its 24 bottom padding.
    if (!m_place.sheet.empty()) {
      m_place.sheet.h = snap(hintY + hintH + 24.0F * s + m_owner->height() + 24.0F * s - m_place.sheet.y);
    }
  }

  // Reason card (lock from phone): 360 wide, 32 above the avatar.
  const bool card = !m_state.reasonTitle.empty();
  m_card->setVisible(card);
  m_cardGlyph->setVisible(card);
  m_cardTitle->setVisible(card);
  m_cardBody->setVisible(card);
  if (card) {
    const float pad = 16.0F * s;
    const float cardW = 360.0F * s;
    const float titleLine = Tokens::typeTitle3.line * s;
    const float cardH = pad * 2.0F + titleLine + footLine;
    const float cardX = snap(cx - cardW * 0.5F);
    const float cardY = snap((place.columnRests ? place.cardBottom : avatarY - 32.0F * s) - cardH);
    m_card->setPosition(cardX, cardY);
    m_card->setSize(cardW, cardH);
    m_card->setStyle(RoundedRectStyle{.fill = lock_ink::glassThick(), .border = lock_ink::edge(), .radius = Style::scaledRadius(Tokens::radiusR24, s), .borderWidth = 0.5F * s});
    m_cardGlyph->setGlyph(m_state.reasonGlyph);
    m_cardGlyph->setGlyphSize(24.0F * s);
    m_cardGlyph->setColor(lock_ink::ink1());
    m_cardGlyph->measure(renderer);
    m_cardGlyph->setPosition(cardX + pad, snap(cardY + (cardH - m_cardGlyph->height()) * 0.5F));
    const float textX = cardX + pad + 24.0F * s + 12.0F * s;
    const float textW = cardX + cardW - pad - textX;
    m_cardTitle->setFontSize(Tokens::typeTitle3.size * s);
    m_cardTitle->setLineHeight(titleLine);
    m_cardTitle->setColor(lock_ink::ink1());
    m_cardTitle->setText(m_state.reasonTitle);
    m_cardTitle->setMaxWidth(textW);
    m_cardTitle->setEllipsize(TextEllipsize::End);
    m_cardTitle->measure(renderer);
    m_cardTitle->setPosition(textX, cardY + pad);
    m_cardBody->setFontSize(Tokens::typeFootnote.size * s);
    m_cardBody->setLineHeight(footLine);
    m_cardBody->setColor(lock_ink::ink2());
    m_cardBody->setText(m_state.reasonBody);
    m_cardBody->setMaxWidth(textW);
    m_cardBody->setEllipsize(TextEllipsize::End);
    m_cardBody->measure(renderer);
    m_cardBody->setPosition(textX, cardY + pad + titleLine);
  }

  // Status island: h 32, r 16, p 0 12 0 8, g 8, at top 8 / right 8; parts that have nothing to show drop out.
  {
    const Status& st = m_state.status;
    const float islandH = 32.0F * s;
    const float gap = 8.0F * s;
    struct Part {
      Node* node;
      bool show;
    };
    m_batteryGlyph->setVisible(!st.batteryGlyph.empty());
    m_batteryText->setVisible(!st.batteryText.empty());
    m_networkGlyph->setVisible(!st.networkGlyph.empty());
    m_layoutText->setVisible(!st.layoutLabel.empty());
    const bool batteryLow = !st.batteryLow.empty();
    for (Glyph* glyph : {m_batteryGlyph, m_networkGlyph}) {
      const std::string& name = glyph == m_batteryGlyph ? st.batteryGlyph : st.networkGlyph;
      if (name.empty()) {
        continue;
      }
      glyph->setGlyph(name);
      glyph->setGlyphSize(16.0F * s);
      glyph->setColor(batteryLow && glyph == m_batteryGlyph ? lock_ink::dangerText() : lock_ink::ink1());
      glyph->measure(renderer);
    }
    for (Label* label : {m_batteryText, m_layoutText}) {
      label->setFontSize(Tokens::typeHeadline.size * s);
      label->setLineHeight(Tokens::typeHeadline.line * s);
      const bool warns = batteryLow && label == m_batteryText;
      label->setColor(warns ? lock_ink::dangerText() : lock_ink::ink1());
      label->setText(warns ? st.batteryLow : label == m_batteryText ? st.batteryText : st.layoutLabel);
      label->measure(renderer);
    }
    const std::array<Part, 4> parts{{{m_batteryGlyph, !st.batteryGlyph.empty()},
                                     {m_batteryText, !st.batteryText.empty()},
                                     {m_networkGlyph, !st.networkGlyph.empty()},
                                     {m_layoutText, !st.layoutLabel.empty()}}};
    float contentW = 0.0F;
    int shown = 0;
    for (const Part& part : parts) {
      if (part.show) {
        contentW += part.node->width();
        ++shown;
      }
    }
    m_island->setVisible(place.chrome && shown > 0);
    for (const Part& part : parts) {
      part.node->setVisible(place.chrome && part.show);
    }
    if (shown > 0) {
      contentW += gap * static_cast<float>(shown - 1);
      const float islandW = snap(8.0F * s + contentW + 12.0F * s);
      const float islandX = snap(sw - 8.0F * s - islandW);
      const float islandY = snap(8.0F * s);
      m_island->setPosition(islandX, islandY);
      m_island->setSize(islandW, islandH);
      m_island->setStyle(RoundedRectStyle{.fill = lock_ink::glass(), .border = lock_ink::edge(), .radius = islandH * 0.5F, .borderWidth = 0.5F * s});
      float x = islandX + 8.0F * s;
      for (const Part& part : parts) {
        if (!part.show) {
          continue;
        }
        part.node->setPosition(snap(x), snap(islandY + (islandH - part.node->height()) * 0.5F));
        x += part.node->width() + gap;
      }
    }
  }

  // The date line stands 8 above the clock, or 8 below it (Minimal).
  m_clockPlace = {
      .shown = place.clock,
      .align = place.clockCentred ? ClockAlign::Centre : ClockAlign::Start,
      .x = place.clockX,
      .y = place.clockY,
      .size = place.clockSize,
      .lines = place.clockLines,
      .scale = s,
      .dateX = place.clockCentred ? place.date.x + place.date.w * 0.5F : place.date.x,
      .dateY = place.date.y,
      .dateLine = (place.columnRests ? Tokens::typeTitle2 : Tokens::typeTitle3).line * s,
      .dateSize = (place.columnRests ? Tokens::typeTitle2 : Tokens::typeTitle3).size * s,
      .dateInk = place.columnRests
          ? std::optional(place.dateDark && m_state.clockGlass ? glass::Ink::Black : glass::Ink::White)
          : std::nullopt,
      .dateSecondary = place.dateSecondary,
  };
  m_clock.layout(renderer, m_state, m_clockPlace);
  m_clock.setHalo(0.0F, place.dateHalo);
  // The logo and the greeting: when both play, the greeting's turn comes as the A draws itself.
  const bool playLogo =
      std::exchange(m_logoPlayed, m_state.logoPlay) != m_state.logoPlay && m_state.logo && !place.logo.empty();
  const bool playGreeting = std::exchange(m_greetingPlayed, m_state.greetingPlay) != m_state.greetingPlay
      && !place.greeting.empty()
      && !m_state.greetingText.empty();
  m_greetingAfterLogo = m_greetingAfterLogo || (playLogo && playGreeting);
  m_logo.setWaiting(m_state.logoWaiting);
  m_logo.layout(renderer, m_state.logo ? place.logo : AuthRect{}, place.outputH);
  // Greeting: the clock's ink, centred like the clock or starting where it starts.
  m_greeting.setWaiting(m_state.greetingWaiting || m_greetingAfterLogo);
  m_greeting.layout(
      renderer, place.greeting,
      {.text = m_state.greetingText,
       .family = m_state.greetingFamily,
       .weight = m_state.greetingWeight,
       .size = m_state.greetingSize * s,
       .minSize = 40.0F * s,
       .devanagari = m_state.greetingDevanagari,
       .animation = m_state.greetingAnimation,
       .fade = m_state.greetingFade,
       .centred = place.clockCentred,
       .ink = m_state.clockInk != 0 ? rgbaHex(m_state.clockInk) : lock_ink::ink1(),
       .accent = lock_ink::accentText()}
  );
  if (playLogo) {
    m_logo.play(m_state.logoPeeks, m_state.logoMotion, [this] {
      if (std::exchange(m_greetingAfterLogo, false)) {
        m_greeting.play(m_state.greetingMotion);
      }
    });
  } else if (playGreeting) {
    m_greeting.play(m_state.greetingMotion);
  }

  // The state's password length goes no further than "typed or not", which the field shows as well. It keeps its eyes
  // shut while the password is hidden, and looks while it is shown.
  m_eye.layout(
      renderer, place, sw, s,
      {.enabled = m_state.eye && !m_state.logo,
       .idle = m_state.eyeIdle,
       .typing = (m_state.passwordLength > 0 && !plain) || m_state.trailing == Trailing::Checking,
       .ownerMessage = !m_state.ownerMessage.empty(),
       .arrivals = m_state.eyeArrivals}
  );

  // Glance hint: footnote label_2, centred, its line 72 above the bottom.
  m_glanceHint->setVisible(inSheet && !m_state.glanceHint.empty());
  if (inSheet && !m_state.glanceHint.empty()) {
    m_glanceHint->setFontSize(Tokens::typeFootnote.size * s);
    m_glanceHint->setLineHeight(footLine);
    m_glanceHint->setColor(lock_ink::ink2());
    m_glanceHint->setText(m_state.glanceHint);
    m_glanceHint->measure(renderer);
    m_glanceHint->setPosition(snap(sw * 0.5F - m_glanceHint->width() * 0.5F), place.glanceHintY);
  }

  m_shakeAmplitude = 8.0F * s;
  m_clockOverField = false;
  if (!place.field.empty() && place.clock) {
    AuthRect digits = m_clock.digitsBounds(renderer);
    if (digits.empty()) {
      const float w = 3.0F * place.clockSize;
      digits = {place.clockX - w * 0.5F, place.clockY, w, place.clockHeight()};
    }
    m_clockOverField = digits.meets(place.field) || (!place.date.empty() && m_clock.dateBounds().meets(place.field));
  }
  applySheet();
}

float AuthColumn::unlockShown() const noexcept {
  if (MotionService::instance().reduced()) {
    return m_unlocking && !m_accepted ? 1.0F : 0.0F;
  }
  const float shown = std::clamp(m_sheetT, 0.0F, 1.0F);
  // The Return of an accepted login takes the column away by its opacity.
  return m_accepted ? shown * m_columnGroup->opacity() : shown;
}

float AuthColumn::clockGlassOpacity() const noexcept {
  return m_clockApart ? m_clockGroup->opacity() : m_glanceGroup->opacity() * m_clockGroup->opacity();
}

// A clock that stands apart from the glance layer recedes and hides with it all the same. One that the user put where
// the field comes makes room for it: its glass is drawn over the field.
void AuthColumn::applyClock() {
  const float room = m_clockOverField ? 1.0F - std::clamp(2.0F * m_sheetT, 0.0F, 1.0F) : 1.0F;
  const float shown = m_clockReady * (1.0F - m_clockGone) * room;
  m_clockGroup->setOpacity(m_clockApart ? shown * m_glanceGroup->opacity() : shown);
  m_clockGroup->setVisible(m_clockGone < 1.0F && (!m_clockApart || clockShows()));
}

void AuthColumn::setClockGone(float gone) {
  if (std::exchange(m_clockGone, gone) != gone) {
    applyClock();
  }
}

void AuthColumn::setClockWaiting(bool waiting) {
  if (std::exchange(m_clockWaiting, waiting) == waiting) {
    return;
  }
  const auto show = [this](float opacity) {
    m_clockReady = std::clamp(opacity, 0.0F, 1.0F);
    applyClock();
    notifyUnlockShown();
  };
  if (waiting || m_animations == nullptr) {
    if (m_animations != nullptr && m_clockAnim != 0) {
      m_animations->cancel(m_clockAnim);
      m_clockAnim = 0;
    }
    show(waiting ? 0.0F : 1.0F);
    return;
  }
  m_clockAnim = m_animations->drive(
      m_clockAnim, m_clockReady, 1.0F, Style::spring(Tokens::springFade), show, [this] { m_clockAnim = 0; },
      m_clockGroup
  );
}

AuthDimSlots AuthColumn::dimSlots(float scale) const {
  const Status& st = m_state.status;
  return {
      .scale = std::max(0.1F, scale),
      .glassClock = m_glassDrawn,
      .greeting = !m_state.greetingText.empty(),
      .restHint = !m_state.hint.empty(),
      .ownerMessage = !m_state.ownerMessage.empty(),
      .reasonCard = !m_state.reasonTitle.empty(),
      .status = !st.batteryGlyph.empty() || !st.batteryText.empty() || !st.networkGlyph.empty()
          || !st.layoutLabel.empty(),
  };
}

void AuthColumn::notifyUnlockShown() const {
  if (m_onUnlockShown) {
    m_onUnlockShown();
  }
}

void AuthColumn::setUnlocking(bool unlocking, bool instant) {
  // The Return of an accepted login runs on m_sheetAnim: replacing it would lose its `done`.
  if (m_accepted) {
    return;
  }
  m_unlocking = unlocking;
  notifyUnlockShown();
  const float target = unlocking ? 1.0F : 0.0F;
  if (instant || m_animations == nullptr) {
    if (m_animations != nullptr && m_sheetAnim != 0) {
      m_animations->cancel(m_sheetAnim);
    }
    m_sheetAnim = 0;
    m_sheetT = target;
    applySheet();
    return;
  }
  // Reduced motion: a plain fade (applySheet keeps the full size).
  const bool reduced = MotionService::instance().reduced();
  const auto& spring = reduced ? (unlocking ? Tokens::springFade : Tokens::springFadeOut)
                               : (unlocking ? Tokens::springOpen : Tokens::springClose);
  m_sheetAnim = m_animations->drive(
      m_sheetAnim, m_sheetT, target, Style::spring(spring),
      [this](float t) {
        m_sheetT = t;
        applySheet();
      },
      [this] { m_sheetAnim = 0; }, m_columnGroup
  );
}

void AuthColumn::playAccepted(Node* alongside, std::function<void()> done) {
  if (m_animations == nullptr) {
    if (done) {
      done();
    }
    return;
  }
  m_accepted = true;
  const bool reduced = MotionService::instance().reduced();
  m_columnGroup->setTransformOrigin(m_capsuleRect.x + m_capsuleRect.w * 0.5F, m_capsuleRect.y);
  m_sheetAnim = m_animations->drive(
      m_sheetAnim, 0.0F, 1.0F, Style::spring(reduced ? Tokens::springFadeOut : Tokens::springClose),
      [this, alongside, reduced](float t) {
        const float opacity = 1.0F - std::clamp(t, 0.0F, 1.0F);
        m_columnGroup->setOpacity(opacity);
        if (!reduced) {
          m_columnGroup->setScale(1.0F - 0.08F * t);
        }
        if (alongside != nullptr) {
          alongside->setOpacity(opacity);
        }
        notifyUnlockShown();
      },
      [this, done = std::move(done)] {
        m_sheetAnim = 0;
        if (done) {
          done();
        }
      },
      m_columnGroup
  );
}

// Glance: the sheet and its column grow from 60 % of their size at the sheet centre while the column fades in; the glance layer recedes
// to 40 % and its hint fades out. Other layouts: no sheet, everything at full opacity.
void AuthColumn::applySheet() {
  // After an accepted login the Return owns the column's opacity and scale until the process exits.
  if (m_accepted) {
    return;
  }
  const AuthRect& sheet = m_place.sheet;
  m_restGroup->setOpacity(1.0F);
  m_restGroup->setVisible(true);
  m_foot->setVisible(false);
  if (m_place.columnRests) {
    applyRest();
    notifyUnlockShown();
    return;
  }
  if (sheet.empty()) {
    m_sheet->setVisible(false);
    m_columnGroup->setVisible(true);
    m_columnGroup->setOpacity(1.0F);
    m_columnGroup->setScale(1.0F);
    m_glanceGroup->setOpacity(1.0F);
    applyClock();
    notifyUnlockShown();
    return;
  }
  const float t = std::clamp(m_sheetT, 0.0F, 1.0F);
  const float k = MotionService::instance().reduced() ? 1.0F : 0.6F + 0.4F * m_sheetT;
  m_sheet->setVisible(t > 0.0F);
  // The sheet fades in at twice the column's pace: it covers the glance layer before the column shows on it.
  m_sheet->setOpacity(std::min(1.0F, 2.0F * t));
  m_sheet->setPosition(std::round(sheet.x), std::round(sheet.y));
  m_sheet->setSize(std::round(sheet.w), std::round(sheet.h));
  // The sheet is in the column group: both grow together, so the content never overhangs the sheet.
  m_columnGroup->setTransformOrigin(sheet.x + sheet.w * 0.5F, sheet.y + sheet.h * 0.5F);
  m_columnGroup->setScale(k);
  const float s = sheet.w / 360.0F;
  m_sheet->setStyle(RoundedRectStyle{.fill = lock_ink::glassThick(), .border = lock_ink::edge(), .radius = Style::scaledRadius(Tokens::radiusR28, s), .borderWidth = 0.5F * s});
  m_columnGroup->setOpacity(t);
  m_columnGroup->setVisible(t > 0.0F);
  m_glanceGroup->setOpacity(1.0F - 0.6F * t);
  applyClock();
  m_glanceHint->setOpacity(1.0F - t);
  notifyUnlockShown();
}

// Picture: the field grows from its middle over a shade that comes with it, and what stood there fades out first. The
// clock stays as it is.
void AuthColumn::applyRest() {
  const float t = std::clamp(m_sheetT, 0.0F, 1.0F);
  m_sheet->setVisible(false);
  m_glanceGroup->setOpacity(1.0F);
  applyClock();
  m_restGroup->setOpacity(std::max(0.0F, 1.0F - 2.0F * t));
  m_restGroup->setVisible(t < 0.5F);
  m_columnGroup->setTransformOrigin(m_capsuleRect.x + m_capsuleRect.w * 0.5F, m_capsuleRect.y + m_capsuleRect.h * 0.5F);
  m_columnGroup->setScale(MotionService::instance().reduced() ? 1.0F : 0.8F + 0.2F * m_sheetT);
  m_columnGroup->setOpacity(t);
  m_columnGroup->setVisible(t > 0.0F);
  const AuthRect& foot = m_place.foot;
  m_foot->setVisible(t > 0.0F);
  m_foot->setPosition(foot.x, foot.y);
  m_foot->setSize(foot.w, foot.h);
  const Color clear = rgba(0.0F, 0.0F, 0.0F, 0.0F);
  const Color half = rgba(0.0F, 0.0F, 0.0F, m_place.footShade * 0.4F);
  const Color dark = rgba(0.0F, 0.0F, 0.0F, m_place.footShade);
  // Whole from the name's line down.
  const float whole = foot.h > 0.0F
      ? std::clamp((m_place.capsule.y - Tokens::typeTitle3.line * 1.6F * m_scale - foot.y) / foot.h, 0.01F, 1.0F)
      : 1.0F;
  m_foot->setStyle(RoundedRectStyle{
      .fillMode = FillMode::LinearGradient,
      .gradientDirection = GradientDirection::Vertical,
      .gradientStops = {{{0.0F, clear}, {whole * 0.5F, half}, {whole, dark}, {1.0F, dark}}}
  });
  m_foot->setOpacity(t);
}

void AuthColumn::finishIntro() {
  m_logo.finish();
  m_greeting.finish();
}

void AuthColumn::playRejected() {
  if (m_animations == nullptr) {
    return;
  }
  m_eye.playRejected();
  m_animations->cancelForOwner(this);
  const float baseX = m_capsuleRect.x;
  m_animations->animateSpring(
      1.0F, 0.0F, Style::spring(Tokens::springSnap),
      [this, baseX](float v) {
        // Three swings that shrink as the spring settles.
        const float swing = std::sin((1.0F - v) * 3.0F * 2.0F * std::numbers::pi_v<float>);
        m_capsuleGroup->setPosition(baseX + std::round(m_shakeAmplitude * v * swing), m_capsuleRect.y);
      },
      [this] { m_capsuleGroup->setPosition(m_capsuleRect.x, m_capsuleRect.y); }, this, 0.0F,
      Threshold::px(m_shakeAmplitude)
  );
}

const Node* AuthColumn::field() const noexcept { return m_capsule; }

bool AuthColumn::capsuleHit(float sceneX, float sceneY) const {
  return m_columnGroup->visible() && m_capsule->containsScenePoint(sceneX, sceneY);
}

bool AuthColumn::faceHit(float sceneX, float sceneY) const {
  const MethodGlyph& face = m_methods[0];
  return face.visible && face.slot != nullptr && face.slot->containsScenePoint(sceneX, sceneY);
}

// Only the ways in that are set up show: the last one takes the end slot (where the go button sits), face 4 to its
// left. Face scans while the camera looks; fingerprint reads while a finger is on the sensor and greets once when it
// appears; a match turns the glyph green; a miss flashes it red with a nudge for 1.5 s.
void AuthColumn::layoutMethods(Renderer& renderer, float goX, float capH, float s) {
  const std::array<const Method*, 2> states{&m_state.face, &m_state.fingerprint};
  const float slot = kMethodSlot * s;
  float x = goX;
  for (std::size_t n = m_methods.size(); n-- > 0;) {
    MethodGlyph& method = m_methods[n];
    const Method& state = *states[n];
    // A miss counts once it is seen; the first state and misses while hidden flash nothing.
    const bool newMiss = method.seen && state.misses != method.misses;
    method.misses = state.misses;
    method.seen = true;
    const bool visible = m_state.trailing == Trailing::Methods && state.shown;
    const bool appeared = visible && !method.setUp;
    method.setUp = state.shown;
    method.visible = visible;
    method.slot->setVisible(visible);
    const bool activityChanged = state.activity != method.activity;
    method.activity = state.activity;
    if (!visible) {
      stopMethodLoop(n);
      continue;
    }

    method.scale = s;
    method.slot->setPosition(std::round(x), std::round((capH - slot) * 0.5F));
    method.slot->setSize(slot, slot);
    x -= slot + kMethodGap * s;
    const char* name = n == 0 ? "face-id" : "fingerprint";
    for (Glyph* glyph : {method.base, method.overlay}) {
      if (glyph != nullptr) {
        glyph->setGlyph(name);
        glyph->setGlyphSize(kMethodGlyph * s);
        glyph->measure(renderer);
      }
    }
    method.boxW = method.base->width();
    method.boxH = method.base->height();
    method.boxX = std::round((slot - method.boxW) * 0.5F);
    method.boxY = std::round((slot - method.boxH) * 0.5F);
    method.base->setPosition(method.boxX, method.boxY);
    if (method.overlay != nullptr) {
      method.overlay->setColor(lock_ink::accentText());
    }
    if (method.line != nullptr) {
      const float lineH = std::max(1.0F, std::round(1.5F * s));
      method.line->setStyle(RoundedRectStyle{.fill = lock_ink::accentText(), .radius = lineH * 0.5F});
      method.line->setSize(method.boxW, lineH);
    }
    if (method.loop == 0) {
      stopMethodLoop(n); // places the clip on the glyph box
    }

    if (newMiss) {
      flashMethodMiss(n);
    }
    if (method.activity == BiometricActivity::Active) {
      if (activityChanged || method.loop == 0) {
        startMethodLoop(n, false);
      }
    } else if (appeared && n == 1) {
      startMethodLoop(n, true);
    } else if (activityChanged) {
      stopMethodLoop(n);
    }
    applyMethodLook(n);
  }
}

void AuthColumn::applyMethodLook(std::size_t index) {
  MethodGlyph& method = m_methods[index];
  const bool face = index == 0;
  Color color = lock_ink::ink2();
  if (method.missing) {
    color = lock_ink::danger();
  } else if (method.activity == BiometricActivity::Match) {
    color = lock_ink::success();
  } else if (method.activity == BiometricActivity::Active) {
    color = lock_ink::ink1();
  }
  method.base->setGlyph(face ? (method.missing ? "face-id-error" : "face-id") : "fingerprint");
  method.base->setColor(color);
}

// Reduced motion: no scan line, read or greeting; the glyph's colour still shows the state.
void AuthColumn::startMethodLoop(std::size_t index, bool once) {
  stopMethodLoop(index);
  if (m_animations == nullptr || MotionService::instance().reduced()) {
    return;
  }
  MethodGlyph& method = m_methods[index];
  const bool face = index == 0;
  Node* effect = face ? static_cast<Node*>(method.line) : static_cast<Node*>(method.overlay);
  effect->setVisible(true);
  effect->setOpacity(1.0F);
  const float duration = once ? kFingerGreetMs : face ? kFaceScanMs : kFingerReadMs;
  method.loop = m_animations->animateTimer(
      0.0F, 1.0F, duration, Easing::Linear,
      [this, index, face, once](float t) {
        MethodGlyph& m = m_methods[index];
        if (face) {
          // Down, then back up.
          const float there = t < 0.5F ? t * 2.0F : 2.0F - t * 2.0F;
          m.line->setPosition(0.0F, std::round(smoothstep(there) * (m.boxH - m.line->height())));
          return;
        }
        // The clip grows up from the glyph's bottom edge; the lit copy stays put inside it.
        const float reveal = once ? smoothstep(t / 0.75F) : smoothstep(t);
        const float hidden = m.boxH * (1.0F - reveal);
        m.clip->setPosition(m.boxX, m.boxY + hidden);
        m.clip->setSize(m.boxW, m.boxH - hidden);
        m.overlay->setPosition(0.0F, -hidden);
        m.overlay->setOpacity(once && t > 0.75F ? 1.0F - (t - 0.75F) / 0.25F : 1.0F);
      },
      [this, index, once] {
        MethodGlyph& m = m_methods[index];
        m.loop = 0;
        if (!once && m.visible && m.activity == BiometricActivity::Active) {
          startMethodLoop(index, false);
        } else {
          stopMethodLoop(index);
        }
      },
      &m_methods[index]
  );
}

void AuthColumn::stopMethodLoop(std::size_t index) {
  MethodGlyph& method = m_methods[index];
  if (method.loop != 0 && m_animations != nullptr) {
    m_animations->cancel(method.loop);
  }
  method.loop = 0;
  if (method.clip == nullptr) {
    return;
  }
  method.clip->setPosition(method.boxX, method.boxY);
  method.clip->setSize(method.boxW, method.boxH);
  if (method.overlay != nullptr) {
    method.overlay->setPosition(0.0F, 0.0F);
    method.overlay->setVisible(false);
  }
  if (method.line != nullptr) {
    method.line->setVisible(false);
  }
}

// Red (face: face-id-error) for 1.5 s, with 2 swings of 3 px on snap.
void AuthColumn::flashMethodMiss(std::size_t index) {
  MethodGlyph& method = m_methods[index];
  if (m_animations == nullptr) {
    return;
  }
  method.missing = true;
  if (method.hold != 0) {
    m_animations->cancel(method.hold);
  }
  method.hold = m_animations->animateTimer(
      0.0F, 1.0F, kMissHoldMs, Easing::Linear, [](float /*t*/) {},
      [this, index] {
        MethodGlyph& m = m_methods[index];
        m.hold = 0;
        m.missing = false;
        applyMethodLook(index);
      },
      &m_methods[index]
  );
  if (MotionService::instance().reduced()) {
    return;
  }
  if (method.nudge != 0) {
    m_animations->cancel(method.nudge);
  }
  const float amplitude = 3.0F * method.scale;
  method.nudge = m_animations->animateSpring(
      1.0F, 0.0F, Style::spring(Tokens::springSnap),
      [this, index, amplitude](float v) {
        const float swing = std::sin((1.0F - v) * 2.0F * 2.0F * std::numbers::pi_v<float>);
        m_methods[index].slot->setTranslation(std::round(amplitude * v * swing), 0.0F);
      },
      [this, index] {
        m_methods[index].nudge = 0;
        m_methods[index].slot->setTranslation(0.0F, 0.0F);
      },
      &m_methods[index]
  );
}
