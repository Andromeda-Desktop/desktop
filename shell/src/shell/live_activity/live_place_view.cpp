#include "shell/live_activity/live_place_view.h"

#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/countdown_ring.h"
#include "core/input/keybind_matcher.h"
#include "i18n/i18n.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/bar.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace {

  // Logical px, before the bar's content scale: a 40 lead cell, the text, then the button as far from the end as from
  // the place's top and bottom.
  constexpr float kLead = 40.0F;
  constexpr float kRing = 24.0F;
  constexpr float kRingStroke = 2.0F;
  constexpr float kRingGlyph = 12.0F;
  constexpr float kButton = 28.0F;
  constexpr float kButtonInset = (kLead - kButton) * 0.5F; // a place is as high as its lead cell
  constexpr float kButtonGlyph = 14.0F;
  const float& kTextGap = Tokens::spaceP8;

  // A pill, 32 high (rulebook 08 "Bar spacing"): a round button and its mirror image, the round lead, sit 4 from the
  // ends; a pill without a button is one centred group of symbol and words.
  constexpr float kPillRound = 24.0F;
  // The capsule of a menu bar is 24 high: everything round in it is 20, so its inset is 2.
  constexpr float kCapsuleRound = 20.0F;
  const float& kCapsuleInset = Tokens::spaceP2;
  const float& kCapsuleEnd = Tokens::spaceP12;
  const float& kPillInset = Tokens::spaceP4;
  const float& kPillGap = Tokens::spaceP8;
  constexpr float kPillEnd = 16.0F;
  const float& kPillValueGap = Tokens::spaceP4; // words to the value behind them

  ColorSpec toneColor(LivePlaceFace::Tone tone, ColorRole quiet) {
    return colorSpecFromRole(tone == LivePlaceFace::Tone::Good ? ColorRole::Success : quiet);
  }

} // namespace

std::string liveActionName(std::string_view glyph) {
  static constexpr auto kNames = std::to_array<std::pair<std::string_view, const char*>>({
      {"bell-off", "control-center.detail.phone.silence"},
      {"check", "live-activity.timer-done"},
      {"close", "timer.close"},
      {"download", "live-pill.download"},
      {"media-next", "desktop-widgets.cards.music.next"},
      {"media-pause", "desktop-widgets.cards.music.pause"},
      {"media-play", "desktop-widgets.cards.music.play"},
      {"media-prev", "desktop-widgets.cards.music.previous"},
      {"phone", "control-center.detail.phone.answer"},
      {"phone-off", "control-center.detail.phone.hang-up"},
      {"player-pause", "timer.pause"},
      {"player-play", "timer.resume"},
      {"player-stop", "timer.stop"},
  });
  const auto* name = std::ranges::find(kNames, glyph, &std::pair<std::string_view, const char*>::first);
  return name != kNames.end() ? i18n::tr(name->second) : std::string();
}

LivePlaceView::LivePlaceView(float contentScale, Callbacks callbacks, Form form)
    : m_scale(contentScale), m_form(form), m_callbacks(std::move(callbacks)) {
  auto root = ui::inputArea({.out = &m_root});
  m_root->setOnEnter([this](const InputArea::PointerData&) {
    m_overFace = true;
    setHovered(true);
  });
  m_root->setOnLeave([this] {
    m_overFace = false;
    setHovered(m_overAction);
  });
  m_root->setOnClick([this](const InputArea::PointerData&) {
    if (m_face.has_value() && m_face->opens && m_callbacks.open) {
      m_callbacks.open();
    }
  });
  // On a bar without islands a soft plate holds the words and their button together.
  if (m_form != Form::Pill) {
    m_root->addChild(ui::box({
        .out = &m_plate,
        .fill = colorSpecFromRole(ColorRole::Fill1),
        .radius = Style::scaledRadius(Tokens::radiusR12, m_scale),
        .visible = false,
        .configure = [](Box& box) { box.setHitTestVisible(false); },
    }));
  }
  m_root->addChild(ui::box({
      .out = &m_wash,
      .fill = colorSpecFromRole(ColorRole::Fill2),
      .radius = radius(),
      .opacity = 0.0F,
      .visible = false,
      .configure = [](Box& box) { box.setHitTestVisible(false); },
  }));
  build(m_sides[0]);
  build(m_sides[1]);
  m_owned = std::move(root);
}

std::unique_ptr<Node> LivePlaceView::takeRoot() { return std::move(m_owned); }

void LivePlaceView::build(Side& side) {
  auto root = std::make_unique<Node>();
  root->setVisible(false);
  const bool pill = m_form != Form::Place;
  const float round = m_form == Form::Capsule ? kCapsuleRound : kPillRound;
  const float buttonSize = pill ? round : kButton;
  root->addChild(ui::box({
      .out = &side.disc,
      .fill = colorSpecFromRole(ColorRole::Fill2),
      .radius = round * 0.5F * m_scale,
      .width = round * m_scale,
      .height = round * m_scale,
      .visible = false,
  }));
  const float ringSize = pill ? round : kRing;
  root->addChild(ui::box({
      .out = &side.track,
      .fill = clearColorSpec(),
      .border = colorSpecFromRole(ColorRole::Fill3),
      .borderWidth = kRingStroke * m_scale,
      .radius = ringSize * 0.5F * m_scale,
      .width = ringSize * m_scale,
      .height = ringSize * m_scale,
  }));
  auto ring = std::make_unique<CountdownRing>();
  ring->setRingSize(ringSize * m_scale);
  ring->setThickness(kRingStroke * m_scale);
  ring->setFontSize(0.0F);
  ring->setColor(colorSpecFromRole(ColorRole::Accent));
  side.ring = static_cast<CountdownRing*>(root->addChild(std::move(ring)));
  root->addChild(ui::glyph({.out = &side.glyph, .glyphSize = Tokens::componentBarIcon * m_scale}));
  const auto line = [&](Label*& out, float size, FontWeight weight, ColorRole color) {
    root->addChild(ui::label({
        .out = &out,
        .fontSize = size * m_scale,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = 1,
        .autoScroll = false,
    }));
  };
  line(side.title, Style::fontSizeBody, FontWeight::SemiBold, ColorRole::Label1);
  line(side.subtitle, pill ? Style::fontSizeBody : Style::fontSizeCaption, FontWeight::Medium, ColorRole::Label2);
  line(side.more, Style::fontSizeCaption, FontWeight::SemiBold, ColorRole::Label2);
  line(side.ringText, Tokens::typeCaption.size, FontWeight::SemiBold, ColorRole::Label1);
  side.ringText->setFontFeatures("tnum");
  side.subtitle->setFontFeatures("tnum"); // a running clock keeps its width
  side.title->setFontFeatures(pill ? "tnum" : "");
  const auto button = [&](Button*& out, std::function<void()> Callbacks::* press) {
    root->addChild(ui::button({
        .out = &out,
        .glyph = "close",
        .glyphSize = kButtonGlyph * m_scale,
        .variant = ButtonVariant::Tonal,
        .minHeight = buttonSize * m_scale,
        .radius = buttonSize * 0.5F * m_scale,
        .width = buttonSize * m_scale,
        .height = buttonSize * m_scale,
        .onClick =
            [this, press] {
              if (m_callbacks.*press) {
                (m_callbacks.*press)();
              }
            },
    }));
    out->setTabStop(false);
    out->setOnEnter([this] {
      m_overAction = true;
      setHovered(true);
    });
    out->setOnLeave([this] {
      m_overAction = false;
      setHovered(m_overFace);
    });
  };
  button(side.second, &Callbacks::second);
  button(side.action, &Callbacks::action);
  side.second->setVisible(false);
  side.root = m_root->addChild(std::move(root));
}

bool LivePlaceView::show(std::optional<LivePlaceFace> face) {
  if (m_shownOnce && face == m_face) {
    return false;
  }
  const bool crosses = !m_shownOnce || face.has_value() != m_face.has_value() || (face.has_value() && face->key != m_face->key);
  m_face = std::move(face);
  if (!m_face.has_value()) {
    m_overFace = false; // its area goes dead below, so it hears no leave
  }
  if (crosses || !m_face.has_value() || m_face->actionGlyph.empty()) {
    m_overAction = false;
  }
  if (crosses) {
    Side& old = m_sides[m_front];
    for (Button* button : {old.action, old.second}) {
      button->setEnabled(false);
      button->setTabStop(false);
    }
    m_waits = old.opacity > 0.0F && m_face.has_value();
    fade(old, 0.0F);
    m_front = 1 - m_front;
  }
  if (m_face.has_value()) {
    Side& front = m_sides[m_front];
    fill(front, *m_face);
    if (crosses) {
      fade(front, 1.0F);
    }
  }
  m_shownOnce = true;
  if (m_face.has_value() && !m_face->tooltip.empty()) {
    m_root->setTooltip(m_face->tooltip);
  } else {
    m_root->clearTooltip();
  }
  // An empty place is bare bar: the bar's own presses pass through it.
  m_root->setEnabled(m_face.has_value());
  setHovered(m_face.has_value() && (m_overFace || m_overAction));
  return true;
}

void LivePlaceView::fill(Side& side, const LivePlaceFace& face) {
  side.glyph->setGlyph(face.glyph);
  side.alert = face.tone == LivePlaceFace::Tone::Alert;
  const float glyph = face.progress.has_value() ? kRingGlyph : side.alert ? kButtonGlyph : Tokens::componentBarIcon;
  side.glyph->setGlyphSize(glyph * m_scale);
  side.glyph->setColor(
      side.alert ? colorSpecFromRole(ColorRole::OnAccent) : toneColor(face.tone, face.paused ? ColorRole::Label2 : ColorRole::Label1)
  );
  side.disc->setFill(colorSpecFromRole(side.alert ? ColorRole::Accent : ColorRole::Fill2));
  side.track->setVisible(face.progress.has_value());
  side.ring->setVisible(face.progress.has_value());
  side.ring->setProgress(face.progress.value_or(0.0F));
  side.ring->setColor(colorSpecFromRole(face.paused ? ColorRole::Label2 : ColorRole::Accent));
  side.ringText->setText(face.progress.has_value() ? face.ringText : std::string());
  side.ringText->setVisible(!side.ringText->text().empty());
  side.glyph->setVisible(!side.ringText->visible());
  side.title->setText(face.title);
  side.title->setColor(colorSpecFromRole(face.paused ? ColorRole::Label2 : ColorRole::Label1));
  side.subtitle->setText(face.subtitle);
  side.subtitle->setColor(toneColor(face.tone, ColorRole::Label2));
  side.more->setText(face.more > 0 ? "+" + std::to_string(face.more) : std::string());
  side.more->setVisible(face.more > 0 && !m_dot);
  side.action->setVisible(!face.actionGlyph.empty() && !m_dot);
  if (!face.actionGlyph.empty()) {
    side.action->setGlyph(face.actionGlyph);
    side.action->accessibleState().name = liveActionName(face.actionGlyph);
    side.action->setVariant(
        face.actionDestructive ? ButtonVariant::Destructive
            : face.actionGood  ? ButtonVariant::Good
                               : ButtonVariant::Tonal
    );
  }
  side.second->setVisible(!face.secondGlyph.empty() && !m_dot);
  if (!face.secondGlyph.empty()) {
    side.second->setGlyph(face.secondGlyph);
    side.second->accessibleState().name = liveActionName(face.secondGlyph);
    side.second->setVariant(face.secondDestructive ? ButtonVariant::Destructive : ButtonVariant::Tonal);
  }
  for (Button* button : {side.action, side.second}) {
    button->setEnabled(true);
    button->setTabStop(m_keys);
  }
}

void LivePlaceView::takeKeys() {
  m_keys = true;
  const auto ring = [this] {
    syncRing();
    if (m_callbacks.redraw) {
      m_callbacks.redraw();
    }
  };
  m_root->setFocusable(true);
  m_root->setOnFocusGain(ring);
  m_root->setOnFocusLoss(ring);
  m_root->setOnFocusVisibleChange(ring);
  // Enter opens the row; on a row that opens nothing it presses its button.
  m_root->setOnKeyDown([this](const InputArea::KeyData& key) {
    if (!key.pressed || !m_face.has_value() || !KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
      return;
    }
    if (const auto& press = m_face->opens ? m_callbacks.open : m_callbacks.action; press) {
      press();
    }
  });
}

// Inside the row: the card clips what stands out of it.
void LivePlaceView::syncRing() {
  const float in = Style::focusRingGap + Style::focusRingWidth;
  const FocusRing::Shape shape{
      .x = in, .y = in, .width = m_root->width() - in - in, .height = m_root->height() - in - in, .radius = radius() - in
  };
  m_ring.sync(*m_root, FocusRing::wanted(m_root), shape);
}

float LivePlaceView::radius() const noexcept {
  return Style::scaledRadius(m_form == Form::Pill ? Tokens::radiusR16 : Tokens::radiusR12, m_scale);
}

bool LivePlaceView::hasFocus() const noexcept {
  const Side& front = m_sides[m_front];
  return m_root->focused() || front.action->inputArea()->focused() || front.second->inputArea()->focused();
}

void LivePlaceView::fade(Side& side, float to) {
  const auto apply = [this, &side](float opacity) {
    side.opacity = opacity;
    side.root->setOpacity(opacity);
    side.root->setVisible(opacity > 0.001F);
    if (m_callbacks.redraw) {
      m_callbacks.redraw();
    }
  };
  if (m_animations == nullptr || !m_shownOnce) {
    apply(to);
    return;
  }
  if (to > 0.0F) {
    side.root->setVisible(true);
  }
  m_animations->cancelForOwner(side.root);
  if (to > 0.0F && m_waits) {
    // Both faces stand in the same place: the new words come when the old ones are all but gone.
    constexpr float kGate = 0.5F;
    m_animations->animateSpring(
        side.opacity > 0.0F ? kGate + side.opacity * (1.0F - kGate) : 0.0F, 1.0F, Style::spring(Tokens::springFade),
        [apply](float v) { apply(std::clamp((v - kGate) / (1.0F - kGate), 0.0F, 1.0F)); }, {}, side.root
    );
  } else {
    m_animations->animateSpring(
        side.opacity, to, Style::spring(to > 0.0F ? Tokens::springFade : Tokens::springFadeOut), apply, {}, side.root
    );
  }
  if (m_callbacks.redraw) {
    m_callbacks.redraw();
  }
}

void LivePlaceView::setHovered(bool hovered) {
  const bool washed = hovered && m_face.has_value() && m_face->opens;
  const float to = washed ? 1.0F : 0.0F;
  const auto apply = [this](float shown) {
    m_washShown = shown;
    m_wash->setVisible(shown > 0.001F);
    m_wash->setOpacity(std::clamp(shown, 0.0F, 1.0F));
    if (m_callbacks.redraw) {
      m_callbacks.redraw();
    }
  };
  if (m_animations == nullptr) {
    apply(to);
  } else if (m_washShown != to) {
    m_animations->cancelForOwner(m_wash);
    m_animations->animateSpring(
        m_washShown, to, Style::spring(washed ? Tokens::springFade : Tokens::springFadeOut), apply, {}, m_wash
    );
    if (m_callbacks.redraw) {
      m_callbacks.redraw();
    }
  }
  if (m_hovered == hovered) {
    return;
  }
  m_hovered = hovered;
  if (m_callbacks.hover) {
    m_callbacks.hover(hovered);
  }
}

void LivePlaceView::layout(Renderer& renderer, float x, float width, float height) {
  m_root->setPosition(x, 0.0F);
  m_root->setSize(width, height);
  m_wash->setPosition(0.0F, 0.0F);
  m_wash->setSize(width, height);
  if (std::exchange(m_dot, width <= height) != m_dot) {
    for (Side& side : m_sides) {
      side.title->setVisible(!m_dot);
      side.subtitle->setVisible(!m_dot);
    }
    if (m_face.has_value()) {
      fill(m_sides[m_front], *m_face);
    }
  }
  if (m_plate != nullptr) {
    m_plate->setSize(width, height);
    m_plate->setVisible(m_face.has_value());
  }
  if (m_keys) {
    syncRing();
  }
  for (Side& side : m_sides) {
    side.root->setPosition(0.0F, 0.0F);
    side.root->setSize(width, height);
    if (side.root->visible() || &side == &m_sides[m_front]) { // a face that waits for the old one is not visible yet
      layoutSide(renderer, side, width);
    }
  }
}

// Narrower than high it is on its way in or out, and its fill goes with it.
void LivePlaceView::stretch(float x, float width) {
  m_root->setPosition(x, 0.0F);
  m_root->setFrameSize(width, m_root->height());
  m_root->setClipChildren(true);
  m_root->setOpacity(std::clamp(width / std::max(1.0F, m_root->height()), 0.0F, 1.0F));
  holdEnd(width);
  m_wash->setFrameSize(width, m_root->height());
  if (m_plate != nullptr) {
    m_plate->setFrameSize(width, m_root->height());
    m_plate->setVisible(width > 0.0F);
  }
}

void LivePlaceView::holdEnd(float width) {
  const float height = m_root->height();
  for (Side& side : m_sides) {
    // It never passes the lead: in a pill that narrow it is not there yet.
    const float moved = std::max(width - side.root->width(), height - side.root->width());
    side.action->setTranslation(moved, 0.0F);
    side.action->setOpacity(std::clamp((width - height) / std::max(1.0F, height), 0.0F, 1.0F));
  }
}

void LivePlaceView::layoutSide(Renderer& renderer, Side& side, float width) {
  if (m_dot) {
    layoutDot(renderer, side, width);
    return;
  }
  if (m_form != Form::Place) {
    layoutPill(renderer, side, width);
    return;
  }
  const float height = side.root->height();
  const float lead = kLead * m_scale;
  side.disc->setVisible(side.alert);
  layoutLead(renderer, side, lead * 0.5F, kRing * m_scale);

  float textEnd = width - kButtonInset * m_scale;
  if (side.action->visible()) {
    const float button = kButton * m_scale;
    side.action->setSize(button, button);
    side.action->layout(renderer);
    side.action->setPosition(width - button - kButtonInset * m_scale, std::round((height - button) * 0.5F));
    textEnd = side.action->x() - kTextGap * m_scale;
  }
  if (side.second->visible()) {
    const float button = kButton * m_scale;
    side.second->setSize(button, button);
    side.second->layout(renderer);
    side.second->setPosition(textEnd - button, std::round((height - button) * 0.5F));
    textEnd = side.second->x() - kTextGap * m_scale;
  }
  float subtitleEnd = textEnd;
  if (side.more->visible()) {
    side.more->measure(renderer);
    subtitleEnd = textEnd - side.more->width() - kTextGap * m_scale;
  }
  side.title->setMaxWidth(std::max(1.0F, textEnd - lead));
  side.title->measure(renderer);
  side.subtitle->setMaxWidth(std::max(1.0F, subtitleEnd - lead));
  side.subtitle->measure(renderer);
  const bool two = !side.subtitle->text().empty();
  const float block = side.title->height() + (two ? side.subtitle->height() : 0.0F);
  const float top = std::round((height - block) * 0.5F);
  side.title->setPosition(lead, top);
  side.subtitle->setPosition(lead, top + side.title->height());
  if (side.more->visible()) {
    side.more->setPosition(textEnd - side.more->width(), side.subtitle->y());
  }
}

// Everything round before the words shares one middle: the disc, the ring with its track, and the symbol or count in it.
void LivePlaceView::layoutLead(Renderer& renderer, Side& side, float middle, float size) {
  const float height = side.root->height();
  const auto centre = [&](Node& node) {
    node.setPosition(std::round(middle - node.width() * 0.5F), std::round((height - node.height()) * 0.5F));
  };
  for (Node* round : std::initializer_list<Node*>{side.disc, side.track, side.ring}) {
    round->setSize(size, size);
    centre(*round);
  }
  side.ring->layout(renderer);
  side.glyph->measure(renderer);
  centre(*side.glyph);
  if (side.ringText->visible()) {
    side.ringText->measure(renderer);
    side.ringText->setPosition(
        std::round(middle - side.ringText->width() * 0.5F), std::floor((height - side.ringText->height()) * 0.5F)
    );
  }
}

void LivePlaceView::layoutDot(Renderer& renderer, Side& side, float width) {
  side.disc->setVisible(side.alert);
  layoutLead(renderer, side, width * 0.5F, side.track->width());
}

void LivePlaceView::setPillWords(Side& side) {
  if (&side == &m_sides[m_front] && m_face.has_value()) {
    const bool swap = m_hovered && !m_face->hoverTitle.empty();
    side.title->setText(swap ? m_face->hoverTitle : m_face->title);
    side.subtitle->setText(swap ? std::string() : m_face->subtitle);
  }
}

float LivePlaceView::pillWidth(Renderer& renderer) {
  constexpr float kWhole = 10000.0F;
  Side& side = m_sides[m_front];
  setPillWords(side);
  const bool action = side.action->visible();
  const bool capsule = m_form == Form::Capsule;
  const float end = capsule ? kCapsuleEnd : kPillEnd;
  const float round = (capsule ? kCapsuleInset + kCapsuleRound : kPillInset + kPillRound) + kPillGap;
  float width = 0.0F;
  if (action || side.ring->visible() || side.alert) {
    width = (round + (action ? round : end)) * m_scale;
  } else {
    side.glyph->measure(renderer);
    width = (2.0F * end + kPillGap) * m_scale + side.glyph->width();
  }
  side.title->setMaxWidth(kWhole);
  side.title->measure(renderer);
  width += side.title->width();
  if (!side.subtitle->text().empty()) {
    side.subtitle->setMaxWidth(kWhole);
    side.subtitle->measure(renderer);
    width += side.subtitle->width() + kPillValueGap * m_scale;
  }
  if (side.more->visible()) {
    side.more->measure(renderer);
    width += side.more->width() + kTextGap * m_scale;
  }
  return std::ceil(width);
}

void LivePlaceView::layoutPill(Renderer& renderer, Side& side, float width) {
  const float height = side.root->height();
  const bool capsule = m_form == Form::Capsule;
  const float roundSize = capsule ? kCapsuleRound : kPillRound;
  const float inset = capsule ? kCapsuleInset : kPillInset;
  const float end = capsule ? kCapsuleEnd : kPillEnd;
  const float round = roundSize * m_scale;
  setPillWords(side);
  const bool action = side.action->visible();
  const bool ring = side.ring->visible();
  const bool roundLead = action || ring || side.alert;
  side.disc->setVisible(roundLead && !ring);
  side.glyph->measure(renderer);
  if (action) {
    side.action->setSize(round, round);
    side.action->layout(renderer);
    side.action->setPosition(width - round - inset * m_scale, std::round((height - round) * 0.5F));
  }
  const float more = side.more->visible() ? (side.more->measure(renderer), side.more->width() + kTextGap * m_scale) : 0.0F;
  float from = end * m_scale;
  float to = width - end * m_scale;
  if (roundLead) {
    layoutLead(renderer, side, inset * m_scale + round * 0.5F, round);
    from = (inset + roundSize + kPillGap) * m_scale;
    if (action) {
      to = width - from; // the words are centred between the lead and its mirror image
    }
  }
  const float symbol = roundLead ? 0.0F : side.glyph->width() + kPillGap * m_scale;
  // The value stays whole; the words in front of it give way.
  side.subtitle->setMaxWidth(std::max(1.0F, to - from - symbol - more));
  side.subtitle->measure(renderer);
  float value = side.subtitle->text().empty() ? 0.0F : side.subtitle->width() + kPillValueGap * m_scale;
  const float room = std::max(1.0F, to - from - symbol - value - more);
  if (more > 0.0F && value > 0.0F) {
    side.title->setMaxWidth(width);
    side.title->measure(renderer);
    if (side.title->width() > room) {
      side.title->setText(std::string()); // beside a count the symbol and the value say it; two letters of a name do not
      value = side.subtitle->width();
    }
  }
  side.title->setMaxWidth(room);
  side.title->measure(renderer);
  const float group = symbol + side.title->width() + value + more;
  float x = std::round((from + to - group) * 0.5F);
  if (!roundLead) {
    side.glyph->setPosition(x, std::round((height - side.glyph->height()) * 0.5F));
    x += symbol;
  }
  const Label& words = side.title->text().empty() ? *side.subtitle : *side.title;
  const float line = std::floor((height - words.height()) * 0.5F); // the line of the bar's other labels
  side.title->setPosition(std::round(x), line);
  side.subtitle->setPosition(std::round(x + side.title->width() + value - side.subtitle->width()), line);
  if (side.more->visible()) {
    side.more->setPosition(
        std::round(x + side.title->width() + value + kTextGap * m_scale), std::round((height - side.more->height()) * 0.5F)
    );
  }
}
