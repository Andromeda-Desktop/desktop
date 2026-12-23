#include "shell/live_activity/live_place_view.h"

#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/countdown_ring.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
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

  ColorSpec toneColor(LivePlaceFace::Tone tone, ColorRole quiet) {
    return colorSpecFromRole(tone == LivePlaceFace::Tone::Good ? ColorRole::Success : quiet);
  }

} // namespace

LivePlaceView::LivePlaceView(float contentScale, Callbacks callbacks)
    : m_scale(contentScale), m_callbacks(std::move(callbacks)) {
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
  m_root->addChild(ui::box({
      .out = &m_wash,
      .fill = colorSpecFromRole(ColorRole::Fill2),
      .radius = Tokens::radiusR12 * m_scale,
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
  root->addChild(ui::box({
      .out = &side.track,
      .fill = clearColorSpec(),
      .border = colorSpecFromRole(ColorRole::Fill3),
      .borderWidth = kRingStroke * m_scale,
      .radius = kRing * 0.5F * m_scale,
      .width = kRing * m_scale,
      .height = kRing * m_scale,
  }));
  auto ring = std::make_unique<CountdownRing>();
  ring->setRingSize(kRing * m_scale);
  ring->setThickness(kRingStroke * m_scale);
  ring->setFontSize(0.0F);
  ring->setColor(colorSpecFromRole(ColorRole::Accent));
  side.ring = static_cast<CountdownRing*>(root->addChild(std::move(ring)));
  root->addChild(ui::glyph({.out = &side.glyph, .glyphSize = Style::baseGlyphSize * m_scale}));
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
  line(side.subtitle, Style::fontSizeCaption, FontWeight::Medium, ColorRole::Label2);
  line(side.more, Style::fontSizeCaption, FontWeight::SemiBold, ColorRole::Label2);
  side.subtitle->setFontFeatures("tnum"); // a running clock keeps its width
  root->addChild(ui::button({
      .out = &side.action,
      .glyph = "close",
      .glyphSize = kButtonGlyph * m_scale,
      .variant = ButtonVariant::Tonal,
      .minHeight = kButton * m_scale,
      .radius = kButton * 0.5F * m_scale,
      .width = kButton * m_scale,
      .height = kButton * m_scale,
      .onClick =
          [this] {
            if (m_callbacks.action) {
              m_callbacks.action();
            }
          },
  }));
  side.action->setTabStop(false);
  side.action->setOnEnter([this] {
    m_overAction = true;
    setHovered(true);
  });
  side.action->setOnLeave([this] {
    m_overAction = false;
    setHovered(m_overFace);
  });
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
    old.action->setEnabled(false);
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
  side.glyph->setGlyphSize((face.progress.has_value() ? kRingGlyph : Style::baseGlyphSize) * m_scale);
  side.glyph->setColor(toneColor(face.tone, ColorRole::Label1));
  side.track->setVisible(face.progress.has_value());
  side.ring->setVisible(face.progress.has_value());
  side.ring->setProgress(face.progress.value_or(0.0F));
  side.title->setText(face.title);
  side.subtitle->setText(face.subtitle);
  side.subtitle->setColor(toneColor(face.tone, ColorRole::Label2));
  side.more->setText(face.more > 0 ? "+" + std::to_string(face.more) : std::string());
  side.more->setVisible(face.more > 0);
  side.action->setVisible(!face.actionGlyph.empty());
  if (!face.actionGlyph.empty()) {
    side.action->setGlyph(face.actionGlyph);
    side.action->setVariant(face.actionDestructive ? ButtonVariant::Destructive : ButtonVariant::Tonal);
  }
  side.action->setEnabled(true);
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
  m_animations->animateSpring(
      side.opacity, to, Style::spring(to > 0.0F ? Tokens::springFade : Tokens::springFadeOut), apply, {}, side.root
  );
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
  for (Side& side : m_sides) {
    side.root->setPosition(0.0F, 0.0F);
    side.root->setSize(width, height);
    if (side.root->visible()) {
      layoutSide(renderer, side, width);
    }
  }
}

void LivePlaceView::layoutSide(Renderer& renderer, Side& side, float width) {
  const float height = side.root->height();
  const float lead = kLead * m_scale;
  const auto centre = [&](Node& node, float w, float h) {
    node.setPosition(std::round((lead - w) * 0.5F), std::round((height - h) * 0.5F));
  };
  const float ring = kRing * m_scale;
  centre(*side.track, ring, ring);
  side.ring->setSize(ring, ring);
  centre(*side.ring, ring, ring);
  side.ring->layout(renderer);
  side.glyph->measure(renderer);
  centre(*side.glyph, side.glyph->width(), side.glyph->height());

  float textEnd = width - kButtonInset * m_scale;
  if (side.action->visible()) {
    const float button = kButton * m_scale;
    side.action->setSize(button, button);
    side.action->layout(renderer);
    side.action->setPosition(width - button - kButtonInset * m_scale, std::round((height - button) * 0.5F));
    textEnd = side.action->x() - kTextGap * m_scale;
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
