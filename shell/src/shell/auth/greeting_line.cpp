#include "shell/auth/greeting_line.h"

#include "core/timer_manager.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/lock_ink.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>

namespace {

  // Write: the outline's width in em.
  constexpr float kOutlineEm = 0.018F;
  // Room around the line for script swashes that reach past its box, in em.
  constexpr float kOverhangEm = 0.35F;

  Label* addLabel(Node& parent, bool shadow) {
    auto label = std::make_unique<Label>();
    if (shadow) {
      label->setShadow(lock_ink::textShadow(), 0.0F, 1.0F);
    }
    return static_cast<Label*>(parent.addChild(std::move(label)));
  }

  Node* addClip(Node& parent) {
    Node* clip = parent.addChild(std::make_unique<Node>());
    clip->setClipChildren(true);
    return clip;
  }

} // namespace

// The hold dies with the scene, which the host may free before this line.
struct GreetingLine::Root final : Node {
  Timer hold;
};

void GreetingLine::build(Node& parent, AnimationManager& animations) {
  m_animations = &animations;
  auto line = std::make_unique<Root>();
  m_root = line.get();
  parent.addChild(std::move(line));
  m_clip = addClip(*m_root);
  for (Label*& ghost : m_ghosts) {
    ghost = addLabel(*m_clip, false);
  }
  m_outline = addLabel(*m_clip, false);
  m_fill = addLabel(*m_clip, true);
  m_bandClip = addClip(*m_root);
  m_band = addLabel(*m_bandClip, false);
  auto caret = std::make_unique<RectNode>();
  caret->setHitTestVisible(false);
  m_caret = static_cast<RectNode*>(m_root->addChild(std::move(caret)));
  m_clusterLabels.reserve(static_cast<std::size_t>(kGreetingMaxChars));
  for (int i = 0; i < kGreetingMaxChars; ++i) {
    m_clusterLabels.push_back(addLabel(*m_root, true));
  }
  m_measure = addLabel(*m_root, false);
  m_measure->setVisible(false);
  m_root->setVisible(false);
}

void GreetingLine::measure(Renderer& renderer) {
  m_clusters = greetingClusters(m_look.text);
  const auto style = [&](Label* label, float size) {
    label->setFontFamily(m_look.family);
    label->setFontWeight(static_cast<FontWeight>(m_look.weight));
    label->setFontSize(size);
    label->setLineHeight(std::round(size * 1.3F));
    label->setEllipsize(TextEllipsize::End);
  };
  float size = m_look.size;
  style(m_fill, size);
  m_fill->setMaxWidth(0.0F);
  m_fill->setText(m_look.text);
  m_fill->measure(renderer);
  if (m_fill->width() > m_box.w && m_fill->width() > 0.0F) {
    size = std::max(m_look.minSize, std::floor(size * m_box.w / m_fill->width()));
    style(m_fill, size);
    m_fill->setMaxWidth(m_box.w);
    m_fill->measure(renderer);
  }
  m_fontSize = size;
  m_textW = m_fill->width();
  m_textH = m_fill->height();
  m_textX = std::round(m_look.centred ? m_box.x + (m_box.w - m_textW) * 0.5F : m_box.x);
  m_textY = std::round(m_box.y + (m_box.h - m_textH) * 0.5F);

  for (Label* label : {m_outline, m_band, m_ghosts[0], m_ghosts[1], m_ghosts[2], m_ghosts[3]}) {
    style(label, size);
    label->setMaxWidth(m_box.w);
    label->setText(m_look.text);
    label->measure(renderer);
  }
  m_outline->setStroke(kOutlineEm);
  m_fill->setColor(m_look.ink);
  m_outline->setColor(m_look.ink);
  for (Label* ghost : m_ghosts) {
    ghost->setColor(m_look.ink);
  }
  // Shimmer's light: the ink lifted towards the accent.
  m_band->setColor(
      rgba((1.0F + m_look.accent.r) * 0.5F, (1.0F + m_look.accent.g) * 0.5F, (1.0F + m_look.accent.b) * 0.5F, 1.0F)
  );
  m_caret->setStyle(RoundedRectStyle{.fill = m_look.accent, .radius = Radii(std::max(1.0F, m_fontSize * 0.015F))});

  m_prefix.clear();
  style(m_measure, size);
  std::string prefix;
  for (std::size_t i = 0; i < m_clusters.size(); ++i) {
    prefix += m_clusters[i];
    m_measure->setText(prefix);
    m_measure->measure(renderer);
    m_prefix.push_back(std::min(m_measure->width(), m_textW));
    if (i < m_clusterLabels.size()) {
      Label* label = m_clusterLabels[i];
      style(label, size);
      label->setColor(m_look.ink);
      label->setText(m_clusters[i]);
      label->measure(renderer);
    }
  }
}

void GreetingLine::layout(Renderer& renderer, const AuthRect& box, const Look& look) {
  const bool shown = !box.empty() && !look.text.empty();
  if (!shown) {
    cancel();
    m_phase = Phase::Rest;
    m_root->setVisible(false);
    m_look = look;
    m_box = box;
    return;
  }
  if (!(look == m_look) || box.x != m_box.x || box.y != m_box.y || box.w != m_box.w || box.h != m_box.h) {
    const bool fadeChanged = look.fade != m_look.fade;
    m_look = look;
    m_box = box;
    measure(renderer);
    if (fadeChanged && m_phase == Phase::Rest && look.fade) {
      m_phase = Phase::Gone;
    } else if (fadeChanged && !look.fade && (m_phase == Phase::Gone || m_phase == Phase::Holding)) {
      cancel();
      m_phase = Phase::Rest;
      m_holdAlpha = 1.0F;
    }
  }
  const int n = static_cast<int>(m_clusters.size());
  apply(m_phase == Phase::Playing ? greetingFrameAt(m_look.animation, m_elapsed, n) : greetingRestFrame());
}

void GreetingLine::apply(const GreetingFrame& frame) {
  const bool visible = m_phase != Phase::Gone
      && (m_phase != Phase::Rest || !m_look.fade)
      && (!m_waiting || m_phase == Phase::Playing)
      && !m_clusters.empty();
  m_root->setVisible(visible);
  if (!visible) {
    return;
  }
  m_root->setOpacity(m_phase == Phase::Holding ? m_holdAlpha : 1.0F);
  const float overhang = std::round(kOverhangEm * m_fontSize);
  const float fullW = m_textW + overhang * 2.0F;
  float clipW = fullW * std::clamp(frame.reveal, 0.0F, 1.0F);
  const int n = static_cast<int>(m_prefix.size());
  if (frame.shown >= 0) {
    clipW = frame.shown <= 0 ? 0.0F
        : frame.shown >= n   ? fullW
                             : overhang + m_prefix[static_cast<std::size_t>(frame.shown - 1)];
  }
  const float clipX = m_textX - overhang;
  const float clipY = m_textY - m_textH;
  m_clip->setPosition(clipX, clipY);
  m_clip->setSize(std::round(clipW), m_textH * 3.0F);
  const float lx = m_textX - clipX;
  const float ly = m_textY - clipY;
  m_fill->setPosition(lx, ly);
  m_fill->setOpacity(std::clamp(frame.fill, 0.0F, 1.0F));
  m_fill->setScale(frame.scale);
  m_outline->setPosition(lx, ly);
  m_outline->setVisible(frame.outline > 0.0F);
  m_outline->setOpacity(std::clamp(frame.outline, 0.0F, 1.0F));
  const float d = frame.spread * m_fontSize;
  const std::array<std::array<float, 2>, 4> offsets{{{-d, 0.0F}, {d, 0.0F}, {0.0F, -d}, {0.0F, d}}};
  for (std::size_t i = 0; i < m_ghosts.size(); ++i) {
    m_ghosts[i]->setVisible(frame.ghost > 0.0F);
    m_ghosts[i]->setPosition(lx + offsets[i][0], ly + offsets[i][1]);
    m_ghosts[i]->setOpacity(frame.ghost);
    m_ghosts[i]->setScale(frame.scale);
  }

  // Shimmer: the band is a fifth of the line plus a little, centred on frame.band.
  m_bandClip->setVisible(frame.bandAlpha > 0.0F);
  if (frame.bandAlpha > 0.0F) {
    const float bandW = std::round(m_textW * 0.2F + m_fontSize * 0.4F);
    const float bandX = std::round(m_textX + frame.band * m_textW - bandW * 0.5F);
    m_bandClip->setPosition(bandX, clipY);
    m_bandClip->setSize(bandW, m_textH * 3.0F);
    m_band->setPosition(m_textX - bandX, m_textY - clipY);
    m_band->setOpacity(frame.bandAlpha);
  }

  // Type: the caret after the shown characters.
  m_caret->setVisible(frame.caret > 0.0F && frame.shown >= 0);
  if (frame.caret > 0.0F && frame.shown >= 0) {
    const float prefix = frame.shown <= 0 ? 0.0F : m_prefix[static_cast<std::size_t>(std::min(frame.shown, n) - 1)];
    const float w = std::max(2.0F, std::round(m_fontSize * 0.04F));
    const float h = std::round(m_fontSize * 0.75F);
    m_caret->setPosition(std::round(m_textX + prefix + m_fontSize * 0.05F), std::round(m_textY + (m_textH - h) * 0.5F));
    m_caret->setSize(w, h);
    m_caret->setOpacity(frame.caret);
  }

  // Rise: each character from its own place in the line, until the whole line takes over.
  for (std::size_t i = 0; i < m_clusterLabels.size(); ++i) {
    Label* label = m_clusterLabels[i];
    const bool on = frame.perCluster && i < m_prefix.size() && frame.fill < 1.0F;
    label->setVisible(on);
    if (!on) {
      continue;
    }
    const GreetingCluster c = greetingClusterAt(m_elapsed, static_cast<int>(i));
    const float x = i == 0 ? 0.0F : m_prefix[i - 1];
    label->setPosition(std::round(m_textX + x), std::round(m_textY + c.drop * m_fontSize));
    label->setOpacity(c.alpha * (1.0F - frame.fill));
  }
}

void GreetingLine::cancel() {
  if (m_animations != nullptr && m_anim != 0) {
    m_animations->cancel(m_anim);
  }
  m_anim = 0;
  m_root->hold.stop();
}

void GreetingLine::setWaiting(bool waiting) { m_waiting = waiting; }

void GreetingLine::play(bool motion) {
  cancel();
  m_waiting = false;
  m_holdAlpha = 1.0F;
  if (m_clusters.empty() || m_animations == nullptr) {
    return;
  }
  if (!motion) {
    m_phase = Phase::Rest;
    apply(greetingRestFrame());
    if (m_look.fade) {
      startHold();
    }
    return;
  }
  m_phase = Phase::Playing;
  m_elapsed = 0.0F;
  const int n = static_cast<int>(m_clusters.size());
  const float total = greetingDurationMs(m_look.animation, n);
  apply(greetingFrameAt(m_look.animation, 0.0F, n));
  m_anim = m_animations->animateTimer(
      0.0F, total, total, Easing::Linear,
      [this, n](float ms) {
        m_elapsed = ms;
        apply(greetingFrameAt(m_look.animation, ms, n));
      },
      [this] {
        m_anim = 0;
        finish();
      },
      m_root
  );
}

void GreetingLine::finish() {
  if (m_phase != Phase::Playing) {
    return;
  }
  cancel();
  m_phase = Phase::Rest;
  apply(greetingRestFrame());
  if (m_look.fade) {
    startHold();
  }
}

void GreetingLine::startHold() {
  m_phase = Phase::Holding;
  m_holdAlpha = 1.0F;
  apply(greetingRestFrame());
  m_root->hold.start(std::chrono::milliseconds(static_cast<std::int64_t>(kGreetingHoldMs)), [this] { fadeOut(); });
}

void GreetingLine::fadeOut() {
  m_anim = m_animations->animateTimer(
      1.0F, 0.0F, kGreetingFadeMs, Easing::Linear,
      [this](float alpha) {
        m_holdAlpha = alpha;
        m_root->setOpacity(alpha);
      },
      [this] {
        m_anim = 0;
        m_phase = Phase::Gone;
        m_root->setVisible(false);
      },
      m_root
  );
}
