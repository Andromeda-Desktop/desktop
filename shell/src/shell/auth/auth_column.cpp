#include "shell/auth/auth_column.h"

#include "shell/auth/clock_style.h"
#include "shell/auth/lock_ink.h"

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
#include <format>
#include <limits>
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

  Label* addLabel(Node& parent, FontWeight weight, bool shadow) {
    auto label = std::make_unique<Label>();
    label->setFontWeight(weight);
    if (shadow) {
      label->setShadow(lock_ink::textShadow(), 0.0F, 1.0F);
    }
    return static_cast<Label*>(parent.addChild(std::move(label)));
  }

  Glyph* addGlyph(Node& parent) { return static_cast<Glyph*>(parent.addChild(std::make_unique<Glyph>())); }

  // First letter of the name (UTF-8 aware), upper-cased when ASCII.
  std::string initialOf(const std::string& name) {
    if (name.empty()) {
      return {};
    }
    const auto lead = static_cast<unsigned char>(name[0]);
    const std::size_t len = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    std::string out = name.substr(0, len);
    if (len == 1 && out[0] >= 'a' && out[0] <= 'z') {
      out[0] = static_cast<char>(out[0] - 'a' + 'A');
    }
    return out;
  }

  std::string dots(std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
      out += "●";
    }
    return out;
  }

} // namespace

void AuthColumn::build(Node& root, AnimationManager& animations) {
  m_animations = &animations;
  m_morphAnim = 0;
  m_morphText.clear();
  m_dateAnim = 0;
  m_group = addGroup(root);
  m_group->setZIndex(6);

  m_island = addRect(*m_group);
  m_batteryGlyph = addGlyph(*m_group);
  m_batteryText = addLabel(*m_group, FontWeight::SemiBold, true);
  m_batteryText->setFontFeatures("tnum");
  m_networkGlyph = addGlyph(*m_group);
  m_layoutText = addLabel(*m_group, FontWeight::SemiBold, true);

  m_glanceGroup = addGroup(*m_group);
  m_date = addLabel(*m_glanceGroup, FontWeight::SemiBold, true);
  for (Label*& glow : m_clockGlow) {
    glow = addLabel(*m_glanceGroup, FontWeight::Light, false);
    glow->setFontFeatures("tnum");
  }
  for (Label*& line : m_clockLines) {
    line = addLabel(*m_glanceGroup, FontWeight::Light, true);
    line->setFontFeatures("tnum");
  }
  for (std::size_t i = 0; i < m_gridDim.size(); ++i) {
    m_gridDim[i] = addLabel(*m_glanceGroup, FontWeight::Medium, false);
    m_gridLit[i] = addLabel(*m_glanceGroup, FontWeight::Medium, false);
  }
  m_caret = addLabel(*m_glanceGroup, FontWeight::Light, false);
  m_clockAccent = addLabel(*m_glanceGroup, FontWeight::Light, true);
  m_clockAccent->setFontFeatures("tnum");
  m_clockSeconds = addLabel(*m_glanceGroup, FontWeight::Medium, true);
  m_clockSeconds->setFontFeatures("tnum");
  m_analog.build(*m_glanceGroup);
  m_flip.build(*m_glanceGroup, animations);
  m_greeting.build(*m_glanceGroup, animations);
  m_greetingPlayed = 0;
  m_logo.build(*m_glanceGroup, animations);
  m_logoPlayed = 0;
  m_greetingAfterLogo = false;
  m_glanceHint = addLabel(*m_glanceGroup, FontWeight::Medium, true);

  m_columnGroup = addGroup(*m_group);
  m_sheet = addRect(*m_columnGroup);
  m_card = addRect(*m_columnGroup);
  m_cardGlyph = addGlyph(*m_columnGroup);
  m_cardTitle = addLabel(*m_columnGroup, FontWeight::SemiBold, false);
  m_cardBody = addLabel(*m_columnGroup, FontWeight::Medium, false);

  m_avatar = addRect(*m_columnGroup);
  m_avatarImage = static_cast<Image*>(m_columnGroup->addChild(std::make_unique<Image>()));
  m_avatarShown.clear();
  m_initial = addLabel(*m_columnGroup, FontWeight::SemiBold, false);
  m_name = addLabel(*m_columnGroup, FontWeight::SemiBold, true);

  m_capsuleGroup = addGroup(*m_columnGroup);
  m_capsule = addRect(*m_capsuleGroup);
  m_field = addLabel(*m_capsuleGroup, FontWeight::Medium, false);
  m_go = addRect(*m_capsuleGroup);
  m_goGlyph = addGlyph(*m_capsuleGroup);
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

  m_hint = addLabel(*m_columnGroup, FontWeight::Medium, true);
  m_owner = addLabel(*m_columnGroup, FontWeight::Medium, true);
}

void AuthColumn::setState(State state) { m_state = std::move(state); }

GlassCoverage AuthColumn::clockGlassMask(Renderer& renderer) const { return drawClockMask(renderer, 0, nullptr); }

std::vector<GlassCoverage> AuthColumn::clockGlassFaces(Renderer& renderer) const {
  std::vector<GlassCoverage> faces;
  const bool counts = std::ranges::any_of(m_clockLines, [](const Label* label) {
    return label->visible() && std::ranges::any_of(label->text(), [](char c) { return c >= '0' && c <= '9'; });
  });
  const GlassCoverage shown = counts ? clockGlassMask(renderer) : GlassCoverage{};
  if (shown.alpha.empty()) {
    return faces;
  }
  for (char digit = '0'; digit <= '9'; ++digit) {
    faces.push_back(drawClockMask(renderer, digit, &shown));
  }
  return faces;
}

std::string AuthColumn::clockPlace() const {
  std::string place = std::format(
      "{} {} {} {} {} {}", static_cast<int>(m_place.layout), m_state.clockFamily, m_state.clockTracking,
      m_state.clockStroke, m_state.clockStretch, m_state.clockSplit
  );
  if (!m_state.clockBreathes) {
    place += std::format(" {} {}", m_state.clockWeight, m_state.clockVariations);
  }
  for (const Label* label : {m_clockLines[0], m_clockLines[1], m_clockLines[2], m_clockAccent}) {
    if (!label->visible()) {
      continue;
    }
    std::string text = label->text();
    std::ranges::replace_if(text, [](char c) { return c >= '0' && c <= '9'; }, '0');
    place += std::format("\n{} {} {}", label->fontSize(), label->y(), text);
  }
  return place;
}

GlassCoverage AuthColumn::drawClockMask(Renderer& renderer, char digit, const GlassCoverage* box) const {
  GlassCoverage mask;
  if (!m_state.clockGlass || !m_group->visible() || !m_glanceGroup->visible()) {
    return mask;
  }
  struct Part {
    TextAlphaRaster raster;
    float x = 0.0F;
    float y = 0.0F;
  };
  std::vector<Part> parts;
  float left = std::numeric_limits<float>::max();
  float top = std::numeric_limits<float>::max();
  float right = std::numeric_limits<float>::lowest();
  float bottom = std::numeric_limits<float>::lowest();
  const auto cover = [&](float x0, float y0, float x1, float y1) {
    left = std::min(left, x0);
    top = std::min(top, y0);
    right = std::max(right, x1);
    bottom = std::max(bottom, y1);
  };
  for (const Label* label : {m_clockLines[0], m_clockLines[1], m_clockLines[2], m_clockAccent}) {
    if (!label->visible() || label->text().empty()) {
      continue;
    }
    std::string text = label->text();
    if (digit != 0) {
      std::ranges::replace_if(text, [](char c) { return c >= '0' && c <= '9'; }, digit);
    }
    Part part{renderer.rasterizeTextAlpha(text, label->fontSize(), label->font())};
    if (part.raster.alpha.empty()) {
      continue;
    }
    part.x = label->x() + label->textBaseX() + part.raster.left;
    part.y = label->y() + label->baselineOffset() + part.raster.top;
    // The box also holds the line's place and the ink of every digit, so it stays the same when only the time
    // changes: what stands in front of the clock is then not sent again each minute (ClockDepth).
    const TextMetrics digits = renderer.measureText("0123456789", label->fontSize(), label->font());
    const float margin =
        (2.0F + std::ceil(label->font().stroke * label->fontSize() * part.raster.scale)) / part.raster.scale;
    float steadyTop = label->y() + label->baselineOffset() + digits.inkTop - margin;
    float steadyBottom = label->y() + label->baselineOffset() + digits.inkBottom + margin;
    // A stretched line is scaled vertically about the label's centre (styleLine): stretch its mask the same way.
    if (const float stretch = std::max(1.0F, m_state.clockStretch); stretch > 1.0F) {
      const float centre = label->y() + label->height() * 0.5F;
      steadyTop = centre + (steadyTop - centre) * stretch;
      steadyBottom = centre + (steadyBottom - centre) * stretch;
      const int rows = std::max(1, static_cast<int>(std::lround(static_cast<float>(part.raster.height) * stretch)));
      std::vector<std::uint8_t> tall(static_cast<std::size_t>(part.raster.width) * static_cast<std::size_t>(rows));
      for (int y = 0; y < rows; ++y) {
        const int from = std::min(part.raster.height - 1, static_cast<int>(static_cast<float>(y) / stretch));
        std::copy_n(part.raster.alpha.begin() + static_cast<std::ptrdiff_t>(from) * part.raster.width,
                    part.raster.width, tall.begin() + static_cast<std::ptrdiff_t>(y) * part.raster.width);
      }
      part.raster.alpha = std::move(tall);
      part.raster.height = rows;
      part.y = centre + (part.y - centre) * stretch;
    }
    const float w = static_cast<float>(part.raster.width) / part.raster.scale;
    const float h = static_cast<float>(part.raster.height) / part.raster.scale;
    cover(part.x, part.y, part.x + w, part.y + h);
    cover(label->x() - margin, steadyTop, label->x() + label->width() + margin, steadyBottom);
    parts.push_back(std::move(part));
  }
  if (parts.empty()) {
    return mask;
  }
  const float scale = parts.front().raster.scale;
  mask.x = static_cast<int>(std::floor(left)) - kGlassShapeMargin;
  mask.y = static_cast<int>(std::floor(top)) - kGlassShapeMargin;
  mask.width = static_cast<int>(std::ceil(right)) + kGlassShapeMargin - mask.x;
  mask.height = static_cast<int>(std::ceil(bottom)) + kGlassShapeMargin - mask.y;
  mask.pixelWidth = static_cast<int>(std::ceil(static_cast<float>(mask.width) * scale));
  mask.pixelHeight = static_cast<int>(std::ceil(static_cast<float>(mask.height) * scale));
  // The glass is drawn over the surface: where an open sheet reaches the clock, the digits stay ink under the sheet.
  const AuthRect& sheet = m_place.sheet;
  if (box != nullptr) {
    mask = {.pixelWidth = box->pixelWidth, .pixelHeight = box->pixelHeight, .x = box->x, .y = box->y,
            .width = box->width, .height = box->height};
  } else if (m_unlocking
             && !sheet.empty()
             && static_cast<float>(mask.x) < sheet.right()
             && static_cast<float>(mask.x + mask.width) > sheet.x
             && static_cast<float>(mask.y) < sheet.bottom()
             && static_cast<float>(mask.y + mask.height) > sheet.y) {
    return {};
  }
  mask.alpha.assign(static_cast<std::size_t>(mask.pixelWidth) * static_cast<std::size_t>(mask.pixelHeight), 0);
  for (const Part& part : parts) {
    const int ox = static_cast<int>(std::lround((part.x - static_cast<float>(mask.x)) * scale));
    const int oy = static_cast<int>(std::lround((part.y - static_cast<float>(mask.y)) * scale));
    for (int y = 0; y < part.raster.height; ++y) {
      const int ty = oy + y;
      if (ty < 0 || ty >= mask.pixelHeight) {
        continue;
      }
      for (int x = 0; x < part.raster.width; ++x) {
        const int tx = ox + x;
        if (tx < 0 || tx >= mask.pixelWidth) {
          continue;
        }
        std::uint8_t& dst = mask.alpha[static_cast<std::size_t>(ty) * static_cast<std::size_t>(mask.pixelWidth)
                                        + static_cast<std::size_t>(tx)];
        dst = std::max(dst, part.raster.alpha[static_cast<std::size_t>(y) * static_cast<std::size_t>(part.raster.width)
                                              + static_cast<std::size_t>(x)]);
      }
    }
  }
  return mask;
}

void AuthColumn::setClockGlassDrawn(bool drawn) {
  for (Label* label : {m_clockLines[0], m_clockLines[1], m_clockLines[2], m_clockAccent}) {
    label->setOpacity(drawn ? 0.0F : 1.0F);
  }
  if (std::exchange(m_clockGlassDrawn, drawn) != drawn) {
    moveDateTone(false);
  }
}

void AuthColumn::setClockGlassInk(glass::Ink ink, bool animate) {
  m_clockGlassInk = ink;
  moveDateTone(animate);
}

void AuthColumn::moveDateTone(bool animate) {
  const float tone = m_clockGlassDrawn && m_clockGlassInk == glass::Ink::Black ? 1.0F : 0.0F;
  if (m_animations != nullptr && m_dateAnim != 0) {
    m_animations->cancel(m_dateAnim);
  }
  m_dateAnim = 0;
  if (!animate || m_animations == nullptr) {
    m_dateTone = tone;
    applyDateInk();
    return;
  }
  m_dateAnim = m_animations->animateSpring(
      m_dateTone, tone, Style::spring(Tokens::springAdapt),
      [this](float value) {
        m_dateTone = std::clamp(value, 0.0F, 1.0F);
        applyDateInk();
      },
      [this] { m_dateAnim = 0; }, &m_dateTone
  );
}

void AuthColumn::applyDateInk() {
  const bool secondary = m_place.dateSecondary;
  m_date->setColor(lerpColor(
      secondary ? lock_ink::ink2() : lock_ink::ink1(), secondary ? lock_ink::darkInk2() : lock_ink::darkInk1(),
      m_dateTone
  ));
  const Color shadow = lock_ink::textShadow();
  m_date->setShadow(withAlpha(shadow, shadow.a * (1.0F - m_dateTone)), 0.0F, 1.0F);
}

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

void AuthColumn::layout(Renderer& renderer, const AuthPlacement& place, float sw, float scale) {
  // An empty placeholder means the session is not locked (or blacked out): draw nothing.
  m_group->setVisible(!m_state.placeholder.empty());
  if (m_state.placeholder.empty()) {
    return;
  }
  const float s = std::max(0.1F, scale);
  m_place = place;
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
          .fill = inSheet ? lock_ink::fill1() : lock_ink::glass(), // concept C: the capsule is regular glass (40 %)
          .border = inSheet ? Color{} : lock_ink::edge(),
          .radius = capH * 0.5F,
          .borderWidth = inSheet ? 0.0F : 0.5F * s,
      }
  );

  const bool typing = m_state.passwordLength > 0;
  m_field->setFontSize((typing ? Tokens::typeTitle3.size : Tokens::typeBody.size) * s);
  m_field->setColor(typing ? lock_ink::ink1() : lock_ink::ink3());
  m_field->setText(typing ? dots(m_state.passwordLength) : m_state.placeholder);
  // The end holds the go button, or one 24 slot per unlock glyph, 4 apart.
  const int methodCount = m_state.trailing == Trailing::Methods
      ? static_cast<int>(m_state.face.shown) + static_cast<int>(m_state.fingerprint.shown)
      : 0;
  const float trailingW = m_state.trailing == Trailing::None ? 0.0F
      : m_state.trailing == Trailing::Methods
      ? static_cast<float>(methodCount) * kMethodSlot * s + static_cast<float>(std::max(0, methodCount - 1)) * kMethodGap * s
            + 8.0F * s
      : 24.0F * s + 8.0F * s;
  m_field->setMaxWidth(capW - 16.0F * s - trailingW - 8.0F * s);
  m_field->setEllipsize(TextEllipsize::End);
  m_field->measure(renderer);
  m_field->setPosition(snap(16.0F * s), snap((capH - m_field->height()) * 0.5F));

  const bool go = m_state.trailing == Trailing::Go || m_state.trailing == Trailing::Checking;
  const float goSize = 24.0F * s;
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
    m_goGlyph->setGlyphSize(12.0F * s);
    m_goGlyph->setColor(lock_ink::onAccent());
    m_goGlyph->measure(renderer);
    m_goGlyph->setPosition(
        snap(goX + (goSize - m_goGlyph->width()) * 0.5F), snap(goY + (goSize - m_goGlyph->height()) * 0.5F)
    );
  }
  layoutMethods(renderer, goX, capH, s);

  // Name (title-3) 16 above the capsule, avatar 64 12 above the name; Minimal shows neither.
  const bool row = place.account && m_state.accounts.size() > 1;
  const bool single = place.account && !row;
  m_name->setVisible(single);
  m_avatar->setVisible(single);
  m_name->setFontSize(Tokens::typeTitle3.size * s);
  m_name->setLineHeight(Tokens::typeTitle3.line * s);
  m_name->setColor(lock_ink::ink1());
  m_name->setText(m_state.user);
  m_name->setMaxWidth(320.0F * s);
  m_name->setEllipsize(TextEllipsize::End);
  m_name->measure(renderer);
  const float nameH = Tokens::typeTitle3.line * s;
  const float nameY = capY - 16.0F * s - nameH;
  m_name->setPosition(snap(cx - m_name->width() * 0.5F), snap(nameY + (nameH - m_name->height()) * 0.5F));

  const float avatar = 64.0F * s;
  const float avatarY = snap(nameY - 12.0F * s - avatar);
  m_avatar->setPosition(snap(cx - avatar * 0.5F), avatarY);
  m_avatar->setSize(avatar, avatar);
  m_avatar->setStyle(
      RoundedRectStyle{
          .fill = lock_ink::avatarFrom(),
          .fillMode = FillMode::LinearGradient,
          .gradientDirection = GradientDirection::Horizontal,
          .gradientStops = {GradientStop{0.0F, lock_ink::avatarFrom()}, GradientStop{1.0F, lock_ink::avatarTo()}, GradientStop{1.0F, lock_ink::avatarTo()},
                            GradientStop{1.0F, lock_ink::avatarTo()}},
          .radius = avatar * 0.5F,
      }
  );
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
  const bool picture = single && !m_avatarShown.empty();
  m_avatarImage->setVisible(picture);
  m_initial->setVisible(single && !picture);
  m_avatarImage->setPosition(snap(cx - avatar * 0.5F), avatarY);
  m_avatarImage->setSize(avatar, avatar);
  m_avatarImage->setRadius(avatar * 0.5F);
  m_initial->setFontSize(kInitialFontSize * s);
  m_initial->setColor(lock_ink::onAccent());
  m_initial->setText(initialOf(m_state.user));
  m_initial->measure(renderer);
  m_initial->setPosition(
      snap(cx - m_initial->width() * 0.5F), snap(avatarY + (avatar - m_initial->height()) * 0.5F)
  );

  layoutAccounts(renderer, cx, capY - 16.0F * s, s, row);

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
    const float cardY = snap(avatarY - 32.0F * s - cardH);
    m_card->setPosition(cardX, cardY);
    m_card->setSize(cardW, cardH);
    m_card->setStyle(RoundedRectStyle{.fill = lock_ink::glassThick(), .border = lock_ink::edge(), .radius = Style::scaledRadius(Tokens::radiusR24, s), .borderWidth = 0.5F * s});
    m_cardGlyph->setGlyph("device-mobile");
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

  // Clock: hero role at the layout's size (line height = size); the date line 8 above it, or 8 below (Minimal).
  const float heroLine = place.clockSize;
  const float clockY = place.clockY;
  const auto lineX = [&](float width) { return snap(place.clockCentred ? place.clockX - width * 0.5F : place.clockX); };
  m_date->setVisible(place.clock && !m_state.date.empty());
  const std::vector<std::string> lines =
      m_state.clockLines.empty() ? std::vector<std::string>{m_state.time} : m_state.clockLines;
  const auto weight = static_cast<FontWeight>(m_state.clockWeight);
  // Stretch: a font 1/stretch of its box, scaled back up vertically about its centre, fills the box. A stretched
  // single line (its second line empty) spans the whole clock block; stacked lines each fill their own line.
  const float stretch = std::max(1.0F, m_state.clockStretch);
  const bool tallLine = stretch > 1.0F && lines.size() == 2 && lines[1].empty();
  const float lineBox = tallLine ? heroLine * static_cast<float>(std::max(1, place.clockLines)) : heroLine;
  const auto styleLine = [&](Label* label, const std::string& text, Color color, float stroke) {
    label->setFontFamily(m_state.clockFamily);
    label->setFontWeight(weight);
    label->setFontSize(lineBox / stretch);
    label->setTracking(m_state.clockTracking);
    label->setStroke(stroke);
    label->setVariations(m_state.clockVariations);
    label->setGradient(m_state.clockGradientFrom, m_state.clockGradientTo);
    label->setLineHeight(lineBox / stretch);
    label->setScale(1.0F, stretch);
    label->setColor(color);
    label->setText(text);
    label->measure(renderer);
  };
  m_clockAccent->setVisible(false);
  Color ink = m_state.clockNeon ? lock_ink::accentText()
      : m_state.clockInk != 0   ? rgbaHex(m_state.clockInk)
                                : lock_ink::ink1();
  if (m_state.clockTint || m_state.clockGlass) {
    ink = withAlpha(ink, ink.a * 0.55F);
  }
  const bool analog = place.clock && m_state.analogHour >= 0;
  m_analog.setVisible(analog);
  if (analog) {
    const float diameter = snap(heroLine * static_cast<float>(place.clockLines));
    if (m_state.orbit) {
      m_analog.layoutOrbit(
          lineX(diameter), snap(clockY), diameter, m_state.analogHour, m_state.analogMinute, ink, lock_ink::accentText()
      );
    } else {
      m_analog.layout(lineX(diameter), snap(clockY), diameter, m_state.analogHour, m_state.analogMinute, ink);
    }
  }
  // Word grid: 10 rows of 11 monospace letters in the clock block; unlit letters at 18 %.
  const bool grid = place.clock && !m_state.wordGridLit.empty();
  const auto rowsText = clockWordGrid();
  for (std::size_t r = 0; r < m_gridDim.size(); ++r) {
    const bool row = grid && r < rowsText.size() && r < m_state.wordGridLit.size();
    m_gridDim[r]->setVisible(row);
    m_gridLit[r]->setVisible(row);
    if (!row) {
      continue;
    }
    const float rowH = heroLine * static_cast<float>(place.clockLines) / static_cast<float>(rowsText.size());
    for (Label* label : {m_gridDim[r], m_gridLit[r]}) {
      label->setFontFamily(m_state.clockFamily);
      label->setFontWeight(label == m_gridLit[r] ? FontWeight::SemiBold : FontWeight::Medium);
      label->setFontSize(rowH * 0.62F);
      label->setLineHeight(rowH);
      label->setTracking(0.6F);
      label->setStroke(0.0F);
      label->setVariations({});
      label->setGradient(0, 0);
      label->setScale(1.0F, 1.0F);
    }
    m_gridDim[r]->setColor(withAlpha(ink, 0.18F));
    m_gridDim[r]->setText(rowsText[r]);
    m_gridDim[r]->measure(renderer);
    m_gridLit[r]->setColor(ink);
    m_gridLit[r]->setText(m_state.wordGridLit[r]);
    m_gridLit[r]->measure(renderer);
    const float x = lineX(m_gridDim[r]->width());
    const float y = snap(clockY + rowH * static_cast<float>(r));
    m_gridDim[r]->setPosition(x, y);
    m_gridLit[r]->setPosition(x, y);
  }
  const std::size_t flipColon = lines.empty() ? std::string::npos : lines.front().find(':');
  const bool flip = place.clock && m_state.flip && flipColon != std::string::npos;
  m_flip.setVisible(flip);
  if (flip) {
    const std::string& text = lines.front();
    const std::size_t end = text.find(':', flipColon + 1);
    m_flip.layout(
        renderer, lineX(FlipClock::widthFor(heroLine)), snap(clockY), heroLine, text.substr(0, flipColon),
        text.substr(flipColon + 1, end == std::string::npos ? std::string::npos : end - flipColon - 1), ink
    );
  }
  for (std::size_t i = 0; i < m_clockLines.size(); ++i) {
    Label* label = m_clockLines[i];
    const bool shown = !analog && !flip && !grid && place.clock && i < lines.size()
        && i < static_cast<std::size_t>(place.clockLines) && !lines[i].empty();
    label->setVisible(shown);
    m_clockGlow[i]->setVisible(shown && (m_state.clockNeon || m_state.clockGhost));
    if (!shown) {
      continue;
    }
    const float y = clockY + heroLine * static_cast<float>(i);
    const std::size_t colon = lines[i].find(':');
    if ((m_state.clockTwoTone || m_state.clockSplit) && colon != std::string::npos) {
      styleLine(label, lines[i].substr(0, colon + 1), ink, m_state.clockStroke);
      // Split draws the minutes as outlines in the same ink; two-tone fills them in accent.
      styleLine(
          m_clockAccent, lines[i].substr(colon + 1), m_state.clockSplit ? ink : lock_ink::accentText(),
          m_state.clockSplit ? 0.025F : m_state.clockStroke
      );
      m_clockAccent->setVisible(true);
      const float x = lineX(label->width() + m_clockAccent->width());
      label->setPosition(x, snap(y + (heroLine - label->height()) * 0.5F));
      m_clockAccent->setPosition(x + label->width(), snap(y + (heroLine - m_clockAccent->height()) * 0.5F));
      continue;
    }
    // Neon: a hollow accent tube.
    styleLine(label, lines[i], ink, m_state.clockNeon ? 0.035F : m_state.clockStroke);
    const float lineY = snap(y + (lineBox / stretch - label->height()) * 0.5F + (lineBox - lineBox / stretch) * 0.5F);
    label->setPosition(lineX(label->width()), lineY);
    if (m_state.clockNeon) {
      // The glow: a wide faint accent outline under the line.
      styleLine(m_clockGlow[i], lines[i], withAlpha(lock_ink::accentText(), 0.16F), 0.07F);
      m_clockGlow[i]->setPosition(lineX(m_clockGlow[i]->width()), lineY);
    } else if (m_state.clockGhost) {
      // DSEG digits share one width, so "8" in every digit place lights every segment under the time.
      std::string unlit = lines[i];
      std::ranges::replace_if(unlit, [](char c) { return c >= '0' && c <= '9'; }, '8');
      styleLine(m_clockGlow[i], unlit, withAlpha(ink, 0.1F), 0.0F);
      m_clockGlow[i]->setGradient(0U, 0U);
      m_clockGlow[i]->setPosition(lineX(m_clockGlow[i]->width()), lineY);
    }
    if (i == 0 && m_state.clockMorph && m_animations != nullptr) {
      if (!m_morphText.empty() && m_morphText != lines[i]) {
        if (m_morphAnim != 0) {
          m_animations->cancel(m_morphAnim);
        }
        m_morphAnim = m_animations->animateSpring(
            0.0F, 1.0F, Style::spring(Tokens::springMorph),
            [this, label](float t) {
              label->setScale(1.0F, 0.25F + 0.75F * t);
              label->setOpacity(m_clockGlassDrawn ? 0.0F : std::min(t, 1.0F));
            },
            [this, label] {
              m_morphAnim = 0;
              label->setScale(1.0F, 1.0F);
              label->setOpacity(m_clockGlassDrawn ? 0.0F : 1.0F);
            },
            this
        );
      }
      m_morphText = lines[i];
    }
  }
  // Typewriter: a caret after the first line, shown on the blink's on seconds.
  const bool caret = place.clock && m_state.clockCaret && m_clockLines[0]->visible();
  m_caret->setVisible(caret);
  if (caret) {
    styleLine(m_caret, "_", ink, 0.0F);
    m_caret->setPosition(snap(m_clockLines[0]->x() + m_clockLines[0]->width()), m_clockLines[0]->y());
  }
  const bool seconds = place.clock && !analog && !flip && !m_state.liveSeconds.empty() && m_clockLines[0]->visible();
  m_clockSeconds->setVisible(seconds);
  if (seconds) {
    Label* first = m_clockLines[0];
    m_clockSeconds->setFontSize(heroLine * 20.0F / 64.0F);
    m_clockSeconds->setColor(lock_ink::ink2());
    m_clockSeconds->setText(m_state.liveSeconds);
    m_clockSeconds->measure(renderer);
    // Top-aligned superscript; the line keeps its centre, so the seconds hang off the right edge.
    m_clockSeconds->setPosition(snap(first->x() + first->width() + 4.0F * s), snap(first->y() + 8.0F * s));
  }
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

  const float dateLine = Tokens::typeTitle3.line * s;
  m_date->setFontSize(Tokens::typeTitle3.size * s);
  m_date->setLineHeight(dateLine);
  applyDateInk();
  m_date->setText(m_state.date);
  m_date->measure(renderer);
  m_date->setPosition(lineX(m_date->width()), snap(place.date.y + (dateLine - m_date->height()) * 0.5F));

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

float AuthColumn::clockGlassOpacity() const noexcept { return m_glanceGroup->opacity(); }

AuthDimSlots AuthColumn::dimSlots(float scale) const {
  const Status& st = m_state.status;
  return {
      .scale = std::max(0.1F, scale),
      .glassClock = m_clockGlassDrawn,
      .greeting = !m_state.greetingText.empty(),
      .restHint = !m_state.hint.empty(),
      .ownerMessage = !m_state.ownerMessage.empty(),
      .reasonCard = !m_state.reasonTitle.empty(),
      .status = !st.batteryGlyph.empty() || !st.batteryText.empty() || !st.networkGlyph.empty()
          || !st.layoutLabel.empty(),
      .accounts = m_state.accounts.size(),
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
  if (sheet.empty()) {
    m_sheet->setVisible(false);
    m_columnGroup->setVisible(true);
    m_columnGroup->setOpacity(1.0F);
    m_columnGroup->setScale(1.0F);
    m_glanceGroup->setOpacity(1.0F);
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
  m_glanceHint->setOpacity(1.0F - t);
  notifyUnlockShown();
}

void AuthColumn::finishIntro() {
  m_logo.finish();
  m_greeting.finish();
}

void AuthColumn::playRejected() {
  if (m_animations == nullptr) {
    return;
  }
  m_animations->cancelForOwner(this);
  const float baseX = m_capsuleRect.x;
  m_animations->animateSpring(
      1.0F, 0.0F, Style::spring(Tokens::springSnap),
      [this, baseX](float v) {
        // Three swings that shrink as the spring settles.
        const float swing = std::sin((1.0F - v) * 3.0F * 2.0F * std::numbers::pi_v<float>);
        m_capsuleGroup->setPosition(baseX + std::round(m_shakeAmplitude * v * swing), m_capsuleRect.y);
      },
      [this] { m_capsuleGroup->setPosition(m_capsuleRect.x, m_capsuleRect.y); }, this
  );
}

std::string accountPicturePath(const std::string& login, const std::string& home) {
  std::error_code ec;
  if (!login.empty() && login.find('/') == std::string::npos) {
    const std::filesystem::path icon = std::filesystem::path("/var/lib/AccountsService/icons") / login;
    if (std::filesystem::is_regular_file(icon, ec)) {
      return icon.string();
    }
  }
  if (!home.empty()) {
    const std::filesystem::path face = std::filesystem::path(home) / ".face";
    if (std::filesystem::is_regular_file(face, ec)) {
      return face.string();
    }
  }
  return {};
}

// Concept C .o-ub: avatar, g 8, headline name, p 8, r 20; the row ends 16 above the capsule (kAccountHead).
void AuthColumn::layoutAccounts(Renderer& renderer, float cx, float bottom, float s, bool visible) {
  const auto snap = [](float v) { return std::round(v); };
  const std::size_t count = visible ? m_state.accounts.size() : 0;
  while (m_accounts.size() < count) {
    AccountItem item;
    item.fill = addRect(*m_columnGroup);
    item.avatar = addRect(*m_columnGroup);
    item.image = static_cast<Image*>(m_columnGroup->addChild(std::make_unique<Image>()));
    item.initial = addLabel(*m_columnGroup, FontWeight::SemiBold, false);
    item.name = addLabel(*m_columnGroup, FontWeight::SemiBold, true);
    m_accounts.push_back(item);
  }
  const float pad = Tokens::spaceP8 * s;
  const float avatar = Tokens::componentLockRowAvatar * s;
  const float nameLine = Tokens::typeHeadline.line * s;
  const float itemH = pad + avatar + pad + nameLine + pad;
  const float gap = 16.0F * s;
  const float maxName = 120.0F * s;
  std::vector<float> widths(count);
  float total = 0.0F;
  for (std::size_t i = 0; i < count; ++i) {
    Label& name = *m_accounts[i].name;
    name.setFontSize(Tokens::typeHeadline.size * s);
    name.setLineHeight(nameLine);
    name.setColor(lock_ink::ink1());
    name.setText(m_state.accounts[i].name);
    name.setMaxWidth(maxName);
    name.setEllipsize(TextEllipsize::End);
    name.measure(renderer);
    widths[i] = std::max(avatar, name.width()) + 2.0F * pad;
    total += widths[i] + (i > 0 ? gap : 0.0F);
  }
  const float y = snap(bottom - itemH);
  float x = cx - total * 0.5F;
  for (std::size_t i = 0; i < m_accounts.size(); ++i) {
    AccountItem& item = m_accounts[i];
    const bool shown = i < count;
    item.fill->setVisible(shown);
    item.avatar->setVisible(shown);
    item.name->setVisible(shown);
    if (!shown) {
      item.image->setVisible(false);
      item.initial->setVisible(false);
      continue;
    }
    const Account& account = m_state.accounts[i];
    const bool on = i == m_state.selectedAccount;
    const float w = widths[i];
    const float mid = x + w * 0.5F;
    const float opacity = on ? 1.0F : Tokens::componentLockRowDim;
    item.fill->setPosition(snap(x), y);
    item.fill->setSize(snap(w), snap(itemH));
    item.fill->setStyle(RoundedRectStyle{.fill = rgba(1.0F, 1.0F, 1.0F, on ? Tokens::componentLockRowSelected : 0.0F),
                                         .radius = Style::scaledRadius(Tokens::radiusR20, s)});
    const float ax = snap(mid - avatar * 0.5F);
    const float ay = snap(y + pad);
    item.avatar->setPosition(ax, ay);
    item.avatar->setSize(avatar, avatar);
    item.avatar->setStyle(
        RoundedRectStyle{
            .fill = lock_ink::avatarFrom(),
            .fillMode = FillMode::LinearGradient,
            .gradientDirection = GradientDirection::Horizontal,
            .gradientStops = {GradientStop{0.0F, lock_ink::avatarFrom()}, GradientStop{1.0F, lock_ink::avatarTo()},
                              GradientStop{1.0F, lock_ink::avatarTo()}, GradientStop{1.0F, lock_ink::avatarTo()}},
            .radius = avatar * 0.5F,
        }
    );
    item.avatar->setOpacity(opacity);
    if (account.avatarPath != item.shown) {
      item.shown = !account.avatarPath.empty()
              && item.image->load(
                     renderer, account.avatarPath,
                     {.targetSize = static_cast<int>(avatar), .mipmap = true, .decode = {.centerSquareCrop = true}}
                 ) != ImageLoad::Failed
          ? account.avatarPath
          : std::string{};
      if (item.shown.empty()) {
        item.image->clear(renderer);
      }
    }
    const bool picture = !item.shown.empty();
    item.image->setVisible(picture);
    item.image->setPosition(ax, ay);
    item.image->setSize(avatar, avatar);
    item.image->setRadius(avatar * 0.5F);
    item.image->setOpacity(opacity);
    item.initial->setVisible(!picture);
    item.initial->setFontSize(kInitialFontSize * Tokens::componentLockRowAvatar / Tokens::componentLockAvatar * s);
    item.initial->setColor(lock_ink::onAccent());
    item.initial->setText(initialOf(account.name));
    item.initial->measure(renderer);
    item.initial->setPosition(
        snap(mid - item.initial->width() * 0.5F), snap(ay + (avatar - item.initial->height()) * 0.5F)
    );
    item.initial->setOpacity(opacity);
    const float nameY = ay + avatar + pad;
    item.name->setPosition(
        snap(mid - item.name->width() * 0.5F), snap(nameY + (nameLine - item.name->height()) * 0.5F)
    );
    item.name->setOpacity(opacity);
    x += w + gap;
  }
}

bool AuthColumn::accountRowShown() const { return !m_accounts.empty() && m_accounts.front().fill->visible(); }

int AuthColumn::accountAt(float sceneX, float sceneY) const {
  if (m_place.layout == AuthLayout::Glance && !m_unlocking) {
    return -1;
  }
  const std::size_t count = std::min(m_accounts.size(), m_state.accounts.size());
  for (std::size_t i = 0; i < count; ++i) {
    if (m_accounts[i].fill->visible() && m_accounts[i].fill->containsScenePoint(sceneX, sceneY)) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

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
