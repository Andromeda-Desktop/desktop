#include "shell/lockscreen/lock_timer_card.h"

#include "i18n/i18n.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/countdown_ring_node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/lock_ink.h"
#include "time/time_format.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

  using namespace std::chrono_literals;

  // Values at scale 1.
  TOKENS_LIVE(kGapBelow, Tokens::spaceP32);
  constexpr float kCountingWidth = 196.0F;
  TOKENS_LIVE(kCountingPad, Tokens::spaceP12);
  TOKENS_LIVE(kRing, Tokens::sizeControlM);
  constexpr float kRingLine = 2.5F;
  constexpr float kEndedWidth = 400.0F;
  TOKENS_LIVE(kEndedPad, Tokens::spaceP16);
  TOKENS_LIVE(kDisc, Tokens::sizeControlXl);
  TOKENS_LIVE(kButton, Tokens::sizeControlL);
  TOKENS_LIVE(kButtonGap, Tokens::spaceP8);
  TOKENS_LIVE(kTextGap, Tokens::spaceP12);

  float snap(float v) { return std::round(v); }

  RectNode* addRect(Node& parent) {
    auto rect = std::make_unique<RectNode>();
    rect->setHitTestVisible(false);
    return static_cast<RectNode*>(parent.addChild(std::move(rect)));
  }

  Label* addLabel(Node& parent, FontWeight weight) {
    auto label = std::make_unique<Label>();
    label->setFontWeight(weight);
    label->setMaxLines(1);
    label->setEllipsize(TextEllipsize::End);
    return static_cast<Label*>(parent.addChild(std::move(label)));
  }

  void setText(Renderer& renderer, Label* label, const std::string& text, float size, Color color, float maxWidth) {
    label->setFontSize(size);
    label->setColor(color);
    (void)label->setText(text);
    label->setMaxWidth(maxWidth);
    label->measure(renderer);
  }

  // Two lines whose ink, from the top of the first line's capitals to the second one's baseline, has its middle on
  // `middle`. The font's line boxes hold room for accents and descenders and would put the text beside the centre.
  void placeLines(Renderer& renderer, Label* first, Label* second, float x, float middle, float lineStep) {
    const float cap = renderer.measureFont(first->fontSize(), first->font()).capHeight;
    const float top = middle - (cap + lineStep) * 0.5F;
    const float baseline = snap(top + cap);
    first->setPosition(x, baseline - first->baselineOffset());
    second->setPosition(x, baseline + snap(lineStep) - second->baselineOffset());
  }

  void centreGlyph(Renderer& renderer, Glyph* glyph, const char* name, float size, const AuthRect& box) {
    glyph->setGlyph(name);
    glyph->setGlyphSize(size);
    glyph->setColor(lock_ink::ink1());
    glyph->measure(renderer);
    glyph->setPosition(
        snap(box.x + (box.w - glyph->width()) * 0.5F), snap(box.y + (box.h - glyph->height()) * 0.5F)
    );
  }

  void placeButton(Renderer& renderer, RectNode* bg, Label* label, const char* text, Color fill, Color ink, const AuthRect& r, float s) {
    bg->setPosition(r.x, r.y);
    bg->setSize(r.w, r.h);
    bg->setStyle(RoundedRectStyle{.fill = fill, .radius = r.h * 0.5F});
    setText(renderer, label, i18n::tr(text), Tokens::typeBody.size * s, ink, r.w - Tokens::spaceP16 * s);
    label->setPosition(snap(r.x + (r.w - label->width()) * 0.5F), snap(r.y + (r.h - label->height()) * 0.5F));
  }

  // The line between the first text's baseline and the second one's: half of each line's box.
  float lineStep(float firstLine, float secondLine) { return (firstLine + secondLine) * 0.5F; }

} // namespace

void LockTimerCard::build(Node& parent) {
  m_group = parent.addChild(std::make_unique<Node>());
  // As the call card: above the auth column (z 6), whose Glance sheet it may touch.
  m_group->setZIndex(7);
  m_bg = addRect(*m_group);
  m_disc = addRect(*m_group);
  m_ring = static_cast<CountdownRingNode*>(m_group->addChild(std::make_unique<CountdownRingNode>()));
  m_ring->setHitTestVisible(false);
  m_glyph = static_cast<Glyph*>(m_group->addChild(std::make_unique<Glyph>()));
  m_title = addLabel(*m_group, FontWeight::SemiBold);
  m_title->setFontFeatures("tnum");
  m_detail = addLabel(*m_group, FontWeight::Normal);
  m_stop = addRect(*m_group);
  m_stopLabel = addLabel(*m_group, FontWeight::SemiBold);
  m_add = addRect(*m_group);
  m_addLabel = addLabel(*m_group, FontWeight::SemiBold);
}

float LockTimerCard::blockHeight() const {
  if (!m_state.timer.has_value()) {
    return 0.0F;
  }
  return kGapBelow + (ended() ? kEndedPad * 3.0F + kDisc + kButton : kCountingPad * 2.0F + kRing);
}

void LockTimerCard::layout(Renderer& renderer, float cx, float bottom, float scale, const countdown::Clock& now) {
  if (m_group == nullptr) {
    return;
  }
  m_group->setVisible(m_state.timer.has_value());
  m_stopRect = {};
  m_addRect = {};
  if (!m_state.timer.has_value()) {
    return;
  }
  const bool done = ended();
  m_ring->setVisible(!done);
  for (Node* node : std::initializer_list<Node*>{m_stop, m_stopLabel, m_add, m_addLabel}) {
    node->setVisible(done);
  }
  const float s = std::max(0.1F, scale);
  if (done) {
    layoutEnded(renderer, cx, bottom, s);
  } else {
    layoutCounting(renderer, cx, bottom, s, now);
  }
}

void LockTimerCard::layoutCounting(Renderer& renderer, float cx, float bottom, float s, const countdown::Clock& now) {
  const countdown::Item& timer = *m_state.timer;
  const float pad = kCountingPad * s;
  const float ring = kRing * s;
  const float w = kCountingWidth * s;
  const float h = pad * 2.0F + ring;
  const float x = snap(cx - w * 0.5F);
  const float y = snap(bottom - h);
  m_bg->setPosition(x, y);
  m_bg->setSize(w, h);
  m_bg->setStyle(RoundedRectStyle{
      .fill = lock_ink::glass(), .border = lock_ink::edge(), .radius = Style::scaledRadius(Tokens::radiusR16, s), .borderWidth = 0.5F * s
  });

  const bool paused = timer.state == countdown::State::Paused;
  const AuthRect box{x + pad, y + pad, ring, ring};
  m_disc->setPosition(box.x, box.y);
  m_disc->setSize(ring, ring);
  m_disc->setStyle(RoundedRectStyle{
      .fill = rgba(0.0F, 0.0F, 0.0F, 0.0F), .border = lock_ink::fill2(), .radius = ring * 0.5F, .borderWidth = kRingLine * s
  });
  m_ring->setPosition(box.x, box.y);
  m_ring->setFrameSize(ring, ring);
  m_ring->setThickness(kRingLine * s);
  m_ring->setColor(paused ? lock_ink::ink2() : lock_ink::accentText());
  const std::chrono::milliseconds left = countdown::left(timer, now);
  m_ring->setProgress(static_cast<float>(static_cast<double>(left.count()) / static_cast<double>(timer.total.count())));
  centreGlyph(renderer, m_glyph, "hourglass", Tokens::sizeSymbolInline * s, box);

  std::string name = m_state.showName && !timer.name.empty() ? timer.name : countdown::lengthText(timer.total);
  if (paused) {
    name = i18n::tr("timer.after-paused", "first", name);
  } else if (m_state.more > 0) {
    name = i18n::tr("timer.after-more", "first", name, "count", m_state.more);
  }
  const float textX = box.right() + kTextGap * s;
  const float textW = x + w - pad - textX;
  setText(renderer, m_title, countdown::clockText(left), Tokens::typeBody.size * s, lock_ink::ink1(), textW);
  setText(renderer, m_detail, name, Tokens::typeFootnote.size * s, lock_ink::ink2(), textW);
  placeLines(
      renderer, m_title, m_detail, textX, box.y + ring * 0.5F, lineStep(Tokens::typeBody.line, Tokens::typeFootnote.line) * s
  );
}

void LockTimerCard::layoutEnded(Renderer& renderer, float cx, float bottom, float s) {
  const countdown::Item& timer = *m_state.timer;
  const float pad = kEndedPad * s;
  const float disc = kDisc * s;
  const float button = kButton * s;
  const float w = kEndedWidth * s;
  const float h = pad * 3.0F + disc + button;
  const float x = snap(cx - w * 0.5F);
  const float y = snap(bottom - h);
  m_bg->setPosition(x, y);
  m_bg->setSize(w, h);
  m_bg->setStyle(RoundedRectStyle{
      .fill = lock_ink::glassThick(), .border = lock_ink::edge(), .radius = Style::scaledRadius(Tokens::radiusR24, s), .borderWidth = 0.5F * s
  });

  const AuthRect box{x + pad, y + pad, disc, disc};
  m_disc->setPosition(box.x, box.y);
  m_disc->setSize(disc, disc);
  m_disc->setStyle(RoundedRectStyle{.fill = lock_ink::fill2(), .radius = disc * 0.5F});
  centreGlyph(renderer, m_glyph, "bell-ringing", Tokens::spaceP24 * s, box);

  std::string name = m_state.showName && !timer.name.empty() ? timer.name : countdown::lengthText(timer.total);
  const std::string time =
      formatLocalUnixTime(std::chrono::floor<std::chrono::seconds>(timer.end.wall).count(), m_state.timeFormat);
  const float textX = box.right() + kTextGap * s;
  const float textW = x + w - pad - textX;
  setText(renderer, m_title, i18n::tr("timer.done"), Tokens::typeTitle3.size * s, lock_ink::ink1(), textW);
  setText(
      renderer, m_detail, i18n::tr("timer.after-ended", "first", name, "time", time), Tokens::typeFootnote.size * s,
      lock_ink::ink2(), textW
  );
  placeLines(
      renderer, m_title, m_detail, textX, box.y + disc * 0.5F, lineStep(Tokens::typeTitle3.line, Tokens::typeFootnote.line) * s
  );

  // Two equal capsules, as on the call card.
  const float by = box.bottom() + pad;
  const float bw = snap((w - pad * 2.0F - kButtonGap * s) * 0.5F);
  m_stopRect = {x + pad, by, bw, button};
  m_addRect = {x + w - pad - bw, by, bw, button};
  placeButton(renderer, m_stop, m_stopLabel, "timer.stop", lock_ink::accent(), lock_ink::onAccent(), m_stopRect, s);
  placeButton(renderer, m_add, m_addLabel, "timer.one-more", lock_ink::fill2(), lock_ink::ink1(), m_addRect, s);
}

LockTimerCard::Hit LockTimerCard::hitTest(float x, float y) const {
  return !m_stopRect.empty() && m_stopRect.contains(x, y) ? Hit::Stop
      : !m_addRect.empty() && m_addRect.contains(x, y)    ? Hit::AddMinute
                                                          : Hit::None;
}

std::optional<std::chrono::milliseconds> LockTimerCard::nextChange(const countdown::Clock& now) const {
  if (!m_state.timer.has_value() || m_state.timer->state != countdown::State::Running) {
    return std::nullopt;
  }
  const std::chrono::milliseconds left = countdown::left(*m_state.timer, now);
  if (left <= 0ms) {
    return std::nullopt; // the shell says when it ended
  }
  return std::max((left - 1ms) % 1000 + 1ms, 20ms);
}
