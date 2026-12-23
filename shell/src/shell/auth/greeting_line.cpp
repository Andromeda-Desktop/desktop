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
#include <cstddef>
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
  for (Line& ghost : m_ghosts) {
    ghost = addLine(*m_clip, false);
  }
  m_outline = addLine(*m_clip, false);
  m_fill = addLine(*m_clip, true);
  m_bandClip = addClip(*m_root);
  m_band = addLine(*m_bandClip, false);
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

GreetingLine::Line GreetingLine::addLine(Node& parent, bool shadow) {
  return {.root = parent.addChild(std::make_unique<Node>()), .parts = {}, .shadow = shadow};
}

void GreetingLine::styleLabel(Label* label, bool devanagari, float size, std::string_view text) const {
  const Devanagari& face = m_look.devanagari;
  label->setFontFamily(devanagari ? face.family : m_look.family);
  label->setFontWeight(static_cast<FontWeight>(devanagari ? face.weight : m_look.weight));
  label->setFontSize(devanagari ? size * face.scale : size);
  label->setLineHeight(std::round(size * 1.3F));
  label->setEllipsize(TextEllipsize::End);
  label->setUseMarkup(devanagari);
  label->setText(devanagari ? greetingDevanagariMarkup(text, face.language) : std::string(text));
}

float GreetingLine::measureLine(Renderer& renderer, Line& line, float size, float maxWidth) {
  while (line.parts.size() < m_runs.size()) {
    line.parts.push_back(addLabel(*line.root, line.shadow));
  }
  float x = 0.0F;
  for (std::size_t i = 0; i < line.parts.size(); ++i) {
    Label* label = line.parts[i];
    // A run past the end of a line that fills its box has no room left.
    const bool shown = i < m_runs.size() && (maxWidth <= 0.0F || x < maxWidth);
    label->setVisible(shown);
    if (!shown) {
      continue;
    }
    styleLabel(label, m_runs[i].devanagari, size, m_runs[i].text);
    label->setMaxWidth(maxWidth > 0.0F ? maxWidth - x : 0.0F);
    label->measure(renderer);
    x += label->width();
  }
  return x;
}

void GreetingLine::colorLine(const Line& line, const Color& color) const {
  for (Label* label : line.parts) {
    label->setColor(color);
  }
}

void GreetingLine::placeLine(const Line& line, float x, float y) const {
  line.root->setPosition(x, y);
  line.root->setSize(m_textW, m_textH);
  for (std::size_t i = 0; i < m_runX.size(); ++i) {
    line.parts[i]->setPosition(m_runX[i], m_runY[i]);
  }
}

void GreetingLine::measure(Renderer& renderer) {
  m_clusters = greetingClusters(m_look.text);
  if (m_look.devanagari.family.empty()) {
    m_runs = {{.text = m_look.text, .devanagari = false, .clusters = static_cast<int>(m_clusters.size())}};
  } else {
    m_runs = greetingRuns(m_clusters);
  }
  float size = m_look.size;
  m_textW = measureLine(renderer, m_fill, size, 0.0F);
  if (m_textW > m_box.w && m_textW > 0.0F) {
    size = std::max(m_look.minSize, std::floor(size * m_box.w / m_textW));
    m_textW = measureLine(renderer, m_fill, size, m_box.w);
  }
  m_fontSize = size;
  m_textX = std::round(m_look.centred ? m_box.x + (m_box.w - m_textW) * 0.5F : m_box.x);

  m_runX.assign(m_runs.size(), 0.0F);
  m_runY.assign(m_runs.size(), 0.0F);
  float baseline = 0.0F;
  float x = 0.0F;
  for (std::size_t i = 0; i < m_runs.size(); ++i) {
    m_runX[i] = x;
    x += m_fill.parts[i]->visible() ? m_fill.parts[i]->width() : 0.0F;
    baseline = std::max(baseline, m_fill.parts[i]->baselineOffset());
  }
  m_textH = m_fill.parts.front()->height();
  m_textY = std::round(m_box.y + (m_box.h - m_textH) * 0.5F);
  m_caretH = std::round(m_fontSize * 0.75F);
  m_caretMid = m_textY + m_textH * 0.5F;
  if (std::ranges::any_of(m_runs, &GreetingRun::devanagari)) {
    // Signs above and below the headline differ from word to word and font to font: centre the ink itself, so no sign
    // comes near the clock or the avatar.
    float top = 0.0F;
    float bottom = 0.0F;
    for (std::size_t i = 0; i < m_runs.size(); ++i) {
      const Label* label = m_fill.parts[i];
      if (!label->visible()) {
        continue;
      }
      const TextMetrics ink = renderer.measureText(
          label->text(), label->fontSize(), label->font(), 0.0F, 0, TextAlign::Start, TextEllipsize::End,
          m_runs[i].devanagari
      );
      top = std::min(top, ink.inkTop);
      bottom = std::max(bottom, ink.inkBottom);
      m_runY[i] = std::round(baseline - label->baselineOffset());
    }
    m_textY = std::round(m_box.y + (m_box.h - (bottom - top)) * 0.5F - top - baseline);
    m_caretMid = m_box.y + m_box.h * 0.5F;
    if (std::ranges::all_of(m_runs, &GreetingRun::devanagari)) {
      m_caretH = std::round(m_fontSize * m_look.devanagari.scale);
    }
  }

  for (Line* line : {&m_outline, &m_band, &m_ghosts[0], &m_ghosts[1], &m_ghosts[2], &m_ghosts[3]}) {
    measureLine(renderer, *line, size, m_box.w);
    colorLine(*line, m_look.ink);
  }
  for (std::size_t i = 0; i < m_runs.size(); ++i) {
    // The same pen for every run, whatever its text size.
    m_outline.parts[i]->setStroke(m_runs[i].devanagari ? kOutlineEm / m_look.devanagari.scale : kOutlineEm);
  }
  colorLine(m_fill, m_look.ink);
  // Shimmer's light: the ink lifted towards the accent.
  colorLine(
      m_band,
      rgba((1.0F + m_look.accent.r) * 0.5F, (1.0F + m_look.accent.g) * 0.5F, (1.0F + m_look.accent.b) * 0.5F, 1.0F)
  );
  m_caret->setStyle(RoundedRectStyle{.fill = m_look.accent, .radius = Radii(std::max(1.0F, m_fontSize * 0.015F))});

  m_prefix.clear();
  m_clusterRun.clear();
  m_pieces = m_look.devanagari.family.empty() ? std::vector<int>(m_clusters.size(), 1) : greetingPieces(m_clusters);
  std::size_t at = 0;
  for (std::size_t r = 0; r < m_runs.size(); ++r) {
    const GreetingRun& run = m_runs[r];
    std::string prefix;
    for (int k = 0; k < run.clusters; ++k, ++at) {
      prefix += m_clusters[at];
      styleLabel(m_measure, run.devanagari, size, prefix);
      m_measure->measure(renderer);
      m_prefix.push_back(std::min(m_runX[r] + m_measure->width(), m_textW));
      m_clusterRun.push_back(r);
      if (at < m_clusterLabels.size() && m_pieces[at] > 0) {
        Label* label = m_clusterLabels[at];
        std::string piece;
        for (int i = 0; i < m_pieces[at]; ++i) {
          piece += m_clusters[at + static_cast<std::size_t>(i)];
        }
        styleLabel(label, run.devanagari, size, piece);
        label->setColor(m_look.ink);
        label->measure(renderer);
      }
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
  placeLine(m_fill, lx, ly);
  m_fill.root->setOpacity(std::clamp(frame.fill, 0.0F, 1.0F));
  m_fill.root->setScale(frame.scale);
  placeLine(m_outline, lx, ly);
  m_outline.root->setVisible(frame.outline > 0.0F);
  m_outline.root->setOpacity(std::clamp(frame.outline, 0.0F, 1.0F));
  const float d = frame.spread * m_fontSize;
  const std::array<std::array<float, 2>, 4> offsets{{{-d, 0.0F}, {d, 0.0F}, {0.0F, -d}, {0.0F, d}}};
  for (std::size_t i = 0; i < m_ghosts.size(); ++i) {
    m_ghosts[i].root->setVisible(frame.ghost > 0.0F);
    placeLine(m_ghosts[i], lx + offsets[i][0], ly + offsets[i][1]);
    m_ghosts[i].root->setOpacity(frame.ghost);
    m_ghosts[i].root->setScale(frame.scale);
  }

  // Shimmer: the band is a fifth of the line plus a little, centred on frame.band.
  m_bandClip->setVisible(frame.bandAlpha > 0.0F);
  if (frame.bandAlpha > 0.0F) {
    const float bandW = std::round(m_textW * 0.2F + m_fontSize * 0.4F);
    const float bandX = std::round(m_textX + frame.band * m_textW - bandW * 0.5F);
    m_bandClip->setPosition(bandX, clipY);
    m_bandClip->setSize(bandW, m_textH * 3.0F);
    placeLine(m_band, m_textX - bandX, m_textY - clipY);
    m_band.root->setOpacity(frame.bandAlpha);
  }

  // Type: the caret after the shown characters.
  m_caret->setVisible(frame.caret > 0.0F && frame.shown >= 0);
  if (frame.caret > 0.0F && frame.shown >= 0) {
    const float prefix = frame.shown <= 0 ? 0.0F : m_prefix[static_cast<std::size_t>(std::min(frame.shown, n) - 1)];
    const float w = std::max(2.0F, std::round(m_fontSize * 0.04F));
    m_caret->setPosition(std::round(m_textX + prefix + m_fontSize * 0.05F), std::round(m_caretMid - m_caretH * 0.5F));
    m_caret->setSize(w, m_caretH);
    m_caret->setOpacity(frame.caret);
  }

  // Type: a run waits for its first character, or a swash that reaches back over the space before it shows early.
  for (std::size_t i = 0, first = 0; i < m_runs.size(); ++i) {
    const bool started = frame.shown < 0 || static_cast<std::size_t>(frame.shown) > first;
    m_fill.parts[i]->setOpacity(started ? 1.0F : 0.0F);
    first += static_cast<std::size_t>(m_runs[i].clusters);
  }

  // Rise: each character (or joined word) from its own place in the line, until the whole line takes over.
  for (std::size_t i = 0; i < m_clusterLabels.size(); ++i) {
    Label* label = m_clusterLabels[i];
    const bool on = frame.perCluster && i < m_prefix.size() && m_pieces[i] > 0 && frame.fill < 1.0F;
    label->setVisible(on);
    if (!on) {
      continue;
    }
    const GreetingCluster c = greetingClusterAt(m_elapsed, static_cast<int>(i));
    const std::size_t run = m_clusterRun[i];
    // A run's first cluster starts where the run does.
    const float x = i == 0 || m_clusterRun[i - 1] != run ? m_runX[run] : m_prefix[i - 1];
    label->setPosition(std::round(m_textX + x), std::round(m_textY + m_runY[run] + c.drop * m_fontSize));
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
