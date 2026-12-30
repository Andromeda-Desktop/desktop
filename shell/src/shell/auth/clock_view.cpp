#include "shell/auth/clock_view.h"

#include "render/animation/motion_service.h"
#include "render/core/color.h"
#include "render/scene/node.h"
#include "render/scene/text_node.h"
#include "shell/auth/clock_style.h"
#include "shell/auth/lock_ink.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <utility>

namespace {
  bool isDigit(char c) { return c >= '0' && c <= '9'; }

  // Clocks count in ASCII or in Devanagari digits (U+0966..U+096F, three bytes of UTF-8).
  bool isDevanagariDigit(std::string_view text, std::size_t at) {
    return text.substr(at).starts_with("\xE0\xA5")
        && at + 2 < text.size()
        && static_cast<unsigned char>(text[at + 2]) >= 0xA6
        && static_cast<unsigned char>(text[at + 2]) <= 0xAF;
  }

  bool hasDevanagariDigit(std::string_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (isDevanagariDigit(text, i)) {
        return true;
      }
    }
    return false;
  }

  bool hasDigit(std::string_view text) { return std::ranges::any_of(text, isDigit) || hasDevanagariDigit(text); }

  // The ten digits of `text`'s script, for the height its digits reach.
  std::string_view digitsOf(std::string_view text) { return hasDevanagariDigit(text) ? "०१२३४५६७८९" : "0123456789"; }
} // namespace

Label* addLockLabel(Node& parent, FontWeight weight, bool shadow) {
  auto label = std::make_unique<Label>();
  label->setFontWeight(weight);
  if (shadow) {
    label->setShadow(lock_ink::textShadow(), 0.0F, 1.0F);
  }
  return static_cast<Label*>(parent.addChild(std::move(label)));
}

void ClockView::build(Node& parent, AnimationManager& animations) {
  m_animations = &animations;
  m_morphAnim = 0;
  m_morphText.clear();
  m_dateAnim = 0;
  for (TextNode*& node : m_halos) {
    node = static_cast<TextNode*>(parent.addChild(std::make_unique<TextNode>()));
    node->setColor(rgba(0.0F, 0.0F, 0.0F, 0.0F));
    node->setVisible(false);
  }
  m_date = addLockLabel(parent, FontWeight::SemiBold, true);
  for (Label*& glow : m_glow) {
    glow = addLockLabel(parent, FontWeight::Light, false);
    glow->setFontFeatures("tnum");
  }
  for (Label*& line : m_lines) {
    line = addLockLabel(parent, FontWeight::Light, true);
    line->setFontFeatures("tnum");
  }
  for (std::size_t i = 0; i < m_gridDim.size(); ++i) {
    m_gridDim[i] = addLockLabel(parent, FontWeight::Medium, false);
    m_gridLit[i] = addLockLabel(parent, FontWeight::Medium, false);
  }
  m_caret = addLockLabel(parent, FontWeight::Light, false);
  m_accent = addLockLabel(parent, FontWeight::Light, true);
  m_accent->setFontFeatures("tnum");
  m_seconds = addLockLabel(parent, FontWeight::Medium, true);
  m_seconds->setFontFeatures("tnum");
  m_analog.build(parent);
  m_flip.build(parent, animations);
}

void ClockView::layout(Renderer& renderer, const ClockState& state, const ClockPlacement& place) {
  const auto snap = [](float v) { return std::round(v); };
  // Clock: hero role at the placement's size (line height = size).
  const float heroLine = place.size;
  const float clockY = place.y;
  const float s = place.scale;
  const auto alignedX = [&](float x, float width) {
    switch (place.align) {
    case ClockAlign::Centre:
      return snap(x - width * 0.5F);
    case ClockAlign::End:
      return snap(x - width);
    case ClockAlign::Start:
      break;
    }
    return snap(x);
  };
  const auto lineX = [&](float width) { return alignedX(place.x, width); };
  m_date->setVisible(place.shown && !state.date.empty());
  const std::vector<std::string> lines =
      state.clockLines.empty() ? std::vector<std::string>{state.time} : state.clockLines;
  const auto weight = static_cast<FontWeight>(state.clockWeight);
  // Stretch: a font 1/stretch of its box, scaled back up vertically about its centre, fills the box. A stretched
  // single line (its second line empty) spans the whole clock block; stacked lines each fill their own line.
  const float stretch = std::max(1.0F, state.clockStretch);
  const bool tallLine = stretch > 1.0F && lines.size() == 2 && lines[1].empty();
  const float lineBox = tallLine ? heroLine * static_cast<float>(std::max(1, place.lines)) : heroLine;
  const char* const figures = state.clockProportional ? "" : "tnum";
  m_scale = s;
  m_words = state.clockWords;
  // Neon and the unlit segments draw their own outlines on the glow labels.
  m_grow = state.clockNeon || state.clockGhost ? 0.0F : place.grow;
  m_steadyWidth = place.steadyWidth;
  m_steadyX = lineX(place.steadyWidth);
  const auto styleLine = [&](Label* label, const std::string& text, Color color, float stroke) {
    label->setFontFamily(state.clockFamily);
    label->setFontWeight(weight);
    label->setFontSize(lineBox / stretch);
    label->setFontFeatures(figures);
    label->setTracking(state.clockTracking);
    label->setStroke(stroke);
    label->setVariations(state.clockVariations);
    label->setGradient(state.clockGradientFrom, state.clockGradientTo);
    label->setLineHeight(lineBox / stretch);
    label->setScale(1.0F, stretch);
    label->setColor(color);
    label->setText(text);
    label->measure(renderer);
  };
  m_accent->setVisible(false);
  Color ink = state.clockNeon ? lock_ink::accentText()
      : state.clockInk != 0   ? rgbaHex(state.clockInk)
                              : lock_ink::ink1();
  if (state.clockTint || state.clockGlass) {
    ink = withAlpha(ink, ink.a * kTintShare);
  }
  const bool analog = place.shown && state.analogHour >= 0;
  m_analog.setVisible(analog);
  if (analog) {
    const float diameter = snap(heroLine * static_cast<float>(place.lines));
    if (state.orbit) {
      m_analog.layoutOrbit(
          lineX(diameter), snap(clockY), diameter, state.analogHour, state.analogMinute, ink, lock_ink::accentText()
      );
    } else {
      m_analog.layout(lineX(diameter), snap(clockY), diameter, state.analogHour, state.analogMinute, ink);
    }
  }
  // Word grid: 10 rows of 11 monospace letters in the clock block; unlit letters at 18 %.
  const bool grid = place.shown && !state.wordGridLit.empty();
  const auto rowsText = clockWordGrid();
  for (std::size_t r = 0; r < m_gridDim.size(); ++r) {
    const bool row = grid && r < rowsText.size() && r < state.wordGridLit.size();
    m_gridDim[r]->setVisible(row);
    m_gridLit[r]->setVisible(row);
    if (!row) {
      continue;
    }
    const float rowH = heroLine * static_cast<float>(place.lines) / static_cast<float>(rowsText.size());
    for (Label* label : {m_gridDim[r], m_gridLit[r]}) {
      label->setFontFamily(state.clockFamily);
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
    m_gridLit[r]->setText(state.wordGridLit[r]);
    m_gridLit[r]->measure(renderer);
    const float x = lineX(m_gridDim[r]->width());
    const float y = snap(clockY + rowH * static_cast<float>(r));
    m_gridDim[r]->setPosition(x, y);
    m_gridLit[r]->setPosition(x, y);
  }
  const std::size_t flipColon = lines.empty() ? std::string::npos : lines.front().find(':');
  const bool flip = place.shown && state.flip && flipColon != std::string::npos;
  m_flip.setVisible(flip);
  if (flip) {
    const std::string& text = lines.front();
    const std::size_t end = text.find(':', flipColon + 1);
    m_flip.layout(
        renderer, lineX(FlipClock::widthFor(heroLine)), snap(clockY), heroLine, text.substr(0, flipColon),
        text.substr(flipColon + 1, end == std::string::npos ? std::string::npos : end - flipColon - 1), ink
    );
  }
  for (std::size_t i = 0; i < m_lines.size(); ++i) {
    Label* label = m_lines[i];
    const bool shown = !analog
        && !flip
        && !grid
        && place.shown
        && i < lines.size()
        && i < static_cast<std::size_t>(place.lines)
        && !lines[i].empty();
    label->setVisible(shown);
    m_glow[i]->setVisible(shown && (state.clockNeon || state.clockGhost || m_grow > 0.0F));
    m_glow[i]->setOpacity(m_grow > 0.0F && m_glassDrawn ? 0.0F : 1.0F);
    if (!shown) {
      continue;
    }
    const float y = clockY + (place.linePitch > 0.0F ? place.linePitch : heroLine) * static_cast<float>(i);
    const std::size_t colon = lines[i].find(':');
    if ((state.clockTwoTone || state.clockSplit) && colon != std::string::npos) {
      styleLine(label, lines[i].substr(0, colon + 1), ink, state.clockStroke);
      // Split draws the minutes as outlines in the same ink; two-tone fills them in accent.
      styleLine(
          m_accent, lines[i].substr(colon + 1), state.clockSplit ? ink : lock_ink::accentText(),
          state.clockSplit ? 0.025F : state.clockStroke
      );
      m_accent->setVisible(true);
      const float x = lineX(label->width() + m_accent->width());
      label->setPosition(x, snap(y + (heroLine - label->height()) * 0.5F));
      m_accent->setPosition(x + label->width(), snap(y + (heroLine - m_accent->height()) * 0.5F));
      continue;
    }
    // Neon: a hollow accent tube.
    styleLine(label, lines[i], ink, state.clockNeon ? 0.035F : state.clockStroke);
    const float lineY = snap(y + (lineBox / stretch - label->height()) * 0.5F + (lineBox - lineBox / stretch) * 0.5F);
    label->setPosition(lineX(label->width()), lineY);
    if (state.clockNeon) {
      // The glow: a wide faint accent outline under the line.
      styleLine(m_glow[i], lines[i], withAlpha(lock_ink::accentText(), 0.16F), 0.07F);
      m_glow[i]->setPosition(lineX(m_glow[i]->width()), lineY);
    } else if (state.clockGhost) {
      // DSEG digits share one width, so "8" in every digit place lights every segment under the time.
      std::string unlit = lines[i];
      std::ranges::replace_if(unlit, isDigit, '8');
      styleLine(m_glow[i], unlit, withAlpha(ink, 0.1F), 0.0F);
      m_glow[i]->setGradient(0U, 0U);
      m_glow[i]->setPosition(lineX(m_glow[i]->width()), lineY);
    } else if (m_grow > 0.0F) {
      // An outline in the same ink, just outside the letters, thickens their strokes.
      styleLine(m_glow[i], lines[i], ink, m_grow / (lineBox / stretch));
      m_glow[i]->setPosition(label->x(), label->y());
    }
    if (i == 0 && state.clockMorph && m_animations != nullptr) {
      if (!m_morphText.empty() && m_morphText != lines[i]) {
        if (m_morphAnim != 0) {
          m_animations->cancel(m_morphAnim);
        }
        const bool fades = MotionService::instance().reduced();
        m_morphAnim = m_animations->animateSpring(
            0.0F, 1.0F, Style::spring(fades ? Tokens::springFade : Tokens::springMorph),
            [this, label, fades](float t) {
              label->setScale(1.0F, fades ? 1.0F : 0.25F + 0.75F * t);
              label->setOpacity(m_glassDrawn ? 0.0F : std::min(t, 1.0F));
            },
            [this, label] {
              m_morphAnim = 0;
              label->setScale(1.0F, 1.0F);
              label->setOpacity(m_glassDrawn ? 0.0F : 1.0F);
            },
            this
        );
      }
      m_morphText = lines[i];
    }
  }
  // Typewriter: a caret after the first line, shown on the blink's on seconds.
  const bool caret = place.shown && state.clockCaret && m_lines[0]->visible();
  m_caret->setVisible(caret);
  if (caret) {
    styleLine(m_caret, "_", ink, 0.0F);
    m_caret->setPosition(snap(m_lines[0]->x() + m_lines[0]->width()), m_lines[0]->y());
  }
  const bool seconds = place.shown && !analog && !flip && !state.liveSeconds.empty() && m_lines[0]->visible();
  m_seconds->setVisible(seconds);
  if (seconds) {
    Label* first = m_lines[0];
    m_seconds->setFontSize(heroLine * 20.0F / 64.0F);
    m_seconds->setColor(lock_ink::ink2());
    m_seconds->setText(state.liveSeconds);
    m_seconds->measure(renderer);
    // Top-aligned superscript; the line keeps its centre, so the seconds hang off the right edge.
    m_seconds->setPosition(snap(first->x() + first->width() + 4.0F * s), snap(first->y() + 8.0F * s));
  }

  m_date->setFontWeight(place.dateWeight);
  m_date->setFontSize(place.dateSize);
  m_date->setLineHeight(place.dateLine);
  m_dateSecondary = place.dateSecondary;
  if (std::exchange(m_dateInk, place.dateInk) != place.dateInk) {
    moveDateTone(false);
  }
  applyDateInk();
  m_date->setText(state.date);
  m_date->measure(renderer);
  m_date->setPosition(
      alignedX(place.dateX.value_or(place.x), m_date->width()),
      snap(place.dateY + (place.dateLine - m_date->height()) * 0.5F)
  );
  applyHalo();
}

void ClockView::setHalo(float digits, float date) {
  if (digits == m_digitsHalo && date == m_dateHalo) {
    return;
  }
  m_digitsHalo = digits;
  m_dateHalo = date;
  applyHalo();
}

void ClockView::applyHalo() {
  // How far past a letter's edge the outline reaches, and the blur that makes it soft.
  constexpr float kDateReach = 2.5F;
  constexpr float kDigitReach = 3.5F;
  constexpr float kBlur = 6.0F;
  const std::array<Label*, 4> labels{m_date, m_lines[0], m_lines[1], m_lines[2]};
  for (std::size_t i = 0; i < labels.size(); ++i) {
    const Label* label = labels[i];
    TextNode* node = m_halos[i];
    const float alpha = i == 0 ? m_dateHalo : m_digitsHalo;
    const bool shown = alpha > 0.0F && label->visible() && !label->text().empty();
    node->setVisible(shown);
    if (!shown) {
      continue;
    }
    const float reach = ((i == 0 ? kDateReach : kDigitReach) * m_scale) + (i == 0 ? 0.0F : m_grow);
    const TextFont font = label->font();
    node->setText(label->text());
    node->setFontSize(label->fontSize());
    node->setFontFamily(font.family);
    node->setFontWeight(font.weight);
    node->setFontFeatures(font.features);
    node->setTracking(font.tracking);
    node->setVariations(font.variations);
    node->setStroke(reach / label->fontSize());
    node->setShadow(rgba(0.0F, 0.0F, 0.0F, alpha), 0.0F, 0.0F, kBlur * m_scale);
    const float x = label->textBaseX();
    const float y = label->baselineOffset();
    node->setPosition(label->x() + x, label->y() + y);
    const float out = reach + 2.0F * kBlur * m_scale;
    node->setPaintExtent({-x - out, -y - out, label->width() - x + out, label->height() - y + out});
  }
}

std::vector<ClockView::Line> ClockView::shownLines(Renderer& renderer, const ClockState& state) const {
  std::vector<Line> lines;
  if (!state.clockGlass) {
    return lines;
  }
  const auto add = [&](const Label* label, float outline) {
    if (!label->visible() || label->text().empty()) {
      return;
    }
    TextFont font = label->font();
    const TextMetrics digits = renderer.measureText(inkText(*label), label->fontSize(), font);
    if (outline > 0.0F) {
      // The coverage draws an outline centred on the letters' edge: twice as wide reaches as far out as on screen.
      font.stroke = outline;
    }
    const bool steady = m_steadyWidth > 0.0F;
    lines.push_back(
        {.text = label->text(),
         .fontSize = label->fontSize(),
         .font = std::move(font),
         .x = label->x(),
         .y = label->y(),
         .width = label->width(),
         .height = label->height(),
         .textX = label->textBaseX(),
         .baseline = label->baselineOffset(),
         .inkTop = digits.inkTop,
         .inkBottom = digits.inkBottom,
         .holdX = steady ? m_steadyX : label->x(),
         .holdWidth = steady ? m_steadyWidth : label->width()}
    );
  };
  for (const Label* label : {m_lines[0], m_lines[1], m_lines[2], m_accent}) {
    add(label, 0.0F);
  }
  if (m_grow > 0.0F) {
    for (const Label* label : m_glow) {
      add(label, label->font().stroke * 2.0F);
    }
  }
  return lines;
}

std::string ClockView::withDigit(std::string text, char digit) {
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (isDigit(text[i])) {
      text[i] = digit;
    } else if (isDevanagariDigit(text, i)) {
      text[i + 2] = static_cast<char>(0xA6 + (digit - '0'));
      i += 2;
    }
  }
  return text;
}

std::string_view ClockView::inkText(const Label& label) const {
  return m_words ? std::string_view(label.text()) : digitsOf(label.text());
}

bool ClockView::counts() const {
  return std::ranges::any_of(m_lines, [](const Label* label) { return label->visible() && hasDigit(label->text()); });
}

AuthRect ClockView::digitsBounds(Renderer& renderer) const {
  float left = std::numeric_limits<float>::max();
  float top = std::numeric_limits<float>::max();
  float right = std::numeric_limits<float>::lowest();
  float bottom = std::numeric_limits<float>::lowest();
  for (const Label* label : {m_lines[0], m_lines[1], m_lines[2], m_accent}) {
    if (!label->visible() || label->text().empty()) {
      continue;
    }
    const TextMetrics digits = renderer.measureText(inkText(*label), label->fontSize(), label->font());
    const float baseline = label->y() + label->baselineOffset();
    left = std::min(left, label->x());
    right = std::max(right, label->x() + label->width());
    top = std::min(top, baseline + digits.inkTop);
    bottom = std::max(bottom, baseline + digits.inkBottom);
  }
  if (right < left) {
    return {};
  }
  return {.x = left, .y = top, .w = right - left, .h = bottom - top};
}

AuthRect ClockView::dateBounds() const {
  if (!m_date->visible()) {
    return {};
  }
  return {.x = m_date->x(), .y = m_date->y(), .w = m_date->width(), .h = m_date->height()};
}

GlassCoverage ClockView::compose(
    const std::vector<Line>& lines, std::vector<TextAlphaRaster> rasters, float stretch, const AuthRect* covered,
    const GlassCoverage* box
) {
  GlassCoverage mask;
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
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const Line& line = lines[i];
    Part part{std::move(rasters[i])};
    if (part.raster.alpha.empty()) {
      continue;
    }
    part.x = line.x + line.textX + part.raster.left;
    part.y = line.y + line.baseline + part.raster.top;
    // The box also holds the line's place and the ink of every digit, so it stays the same when only the time
    // changes: what stands in front of the clock is then not sent again each minute (ClockDepth).
    const float margin = (2.0F + std::ceil(line.font.stroke * line.fontSize * part.raster.scale)) / part.raster.scale;
    float steadyTop = line.y + line.baseline + line.inkTop - margin;
    float steadyBottom = line.y + line.baseline + line.inkBottom + margin;
    // A stretched line is scaled vertically about the label's centre (layout): stretch its mask the same way.
    if (stretch > 1.0F) {
      const float centre = line.y + line.height * 0.5F;
      steadyTop = centre + (steadyTop - centre) * stretch;
      steadyBottom = centre + (steadyBottom - centre) * stretch;
      const int rows = std::max(1, static_cast<int>(std::lround(static_cast<float>(part.raster.height) * stretch)));
      std::vector<std::uint8_t> tall(static_cast<std::size_t>(part.raster.width) * static_cast<std::size_t>(rows));
      for (int y = 0; y < rows; ++y) {
        const int from = std::min(part.raster.height - 1, static_cast<int>(static_cast<float>(y) / stretch));
        std::copy_n(
            part.raster.alpha.begin() + static_cast<std::ptrdiff_t>(from) * part.raster.width, part.raster.width,
            tall.begin() + static_cast<std::ptrdiff_t>(y) * part.raster.width
        );
      }
      part.raster.alpha = std::move(tall);
      part.raster.height = rows;
      part.y = centre + (part.y - centre) * stretch;
    }
    const float w = static_cast<float>(part.raster.width) / part.raster.scale;
    const float h = static_cast<float>(part.raster.height) / part.raster.scale;
    cover(part.x, part.y, part.x + w, part.y + h);
    cover(line.holdX - margin, steadyTop, line.holdX + line.holdWidth + margin, steadyBottom);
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
  if (box != nullptr) {
    mask = {
        .pixelWidth = box->pixelWidth,
        .pixelHeight = box->pixelHeight,
        .x = box->x,
        .y = box->y,
        .width = box->width,
        .height = box->height
    };
  } else if (
      covered != nullptr
      && static_cast<float>(mask.x) < covered->right()
      && static_cast<float>(mask.x + mask.width) > covered->x
      && static_cast<float>(mask.y) < covered->bottom()
      && static_cast<float>(mask.y + mask.height) > covered->y
  ) {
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
        std::uint8_t& dst = mask.alpha
                                [static_cast<std::size_t>(ty) * static_cast<std::size_t>(mask.pixelWidth)
                                 + static_cast<std::size_t>(tx)];
        dst = std::max(
            dst,
            part.raster.alpha
                [static_cast<std::size_t>(y) * static_cast<std::size_t>(part.raster.width)
                 + static_cast<std::size_t>(x)]
        );
      }
    }
  }
  return mask;
}

GlassCoverage ClockView::mask(Renderer& renderer, const ClockState& state, const AuthRect* covered) const {
  const std::vector<Line> lines = shownLines(renderer, state);
  std::vector<TextAlphaRaster> rasters;
  for (const Line& line : lines) {
    rasters.push_back(renderer.rasterizeTextAlpha(line.text, line.fontSize, line.font));
  }
  return compose(lines, std::move(rasters), state.clockStretch, covered, nullptr);
}

std::vector<GlassCoverage>
ClockView::faces(Renderer& renderer, const ClockState& state, const AuthRect* covered) const {
  std::vector<GlassCoverage> faces;
  const GlassCoverage shown = counts() ? mask(renderer, state, covered) : GlassCoverage{};
  if (shown.alpha.empty()) {
    return faces;
  }
  const std::vector<Line> lines = shownLines(renderer, state);
  for (char digit = '0'; digit <= '9'; ++digit) {
    std::vector<TextAlphaRaster> rasters;
    for (const Line& line : lines) {
      rasters.push_back(renderer.rasterizeTextAlpha(withDigit(line.text, digit), line.fontSize, line.font));
    }
    faces.push_back(compose(lines, std::move(rasters), state.clockStretch, nullptr, &shown));
  }
  return faces;
}

std::function<GlassCoverage()> ClockView::maskJob(Renderer& renderer, const ClockState& state) const {
  std::vector<Line> lines = shownLines(renderer, state);
  std::vector<std::function<TextAlphaRaster()>> glyphs;
  for (const Line& line : lines) {
    glyphs.push_back(renderer.deferTextAlpha(line.text, line.fontSize, line.font));
  }
  return [lines = std::move(lines), glyphs = std::move(glyphs), stretch = state.clockStretch] {
    std::vector<TextAlphaRaster> rasters;
    for (const auto& glyph : glyphs) {
      rasters.push_back(glyph ? glyph() : TextAlphaRaster{});
    }
    return compose(lines, std::move(rasters), stretch, nullptr, nullptr);
  };
}

ClockFacesJob ClockView::facesJob(Renderer& renderer, const ClockState& state) const {
  if (state.clockWords) {
    return [mask = maskJob(renderer, state)] { return std::vector<GlassCoverage>{mask()}; };
  }
  std::vector<Line> lines = counts() ? shownLines(renderer, state) : std::vector<Line>{};
  // The shown time first, for the box, then the ten digits.
  std::vector<std::vector<std::function<TextAlphaRaster()>>> glyphs(11);
  for (std::size_t face = 0; face < glyphs.size(); ++face) {
    for (const Line& line : lines) {
      const std::string text =
          face == 0 ? line.text : withDigit(line.text, static_cast<char>('0' + static_cast<int>(face) - 1));
      glyphs[face].push_back(renderer.deferTextAlpha(text, line.fontSize, line.font));
    }
  }
  return [lines = std::move(lines), glyphs = std::move(glyphs), stretch = state.clockStretch] {
    const auto drawn = [&](std::size_t face, const GlassCoverage* box) {
      std::vector<TextAlphaRaster> rasters;
      for (const auto& glyph : glyphs[face]) {
        rasters.push_back(glyph ? glyph() : TextAlphaRaster{});
      }
      return compose(lines, std::move(rasters), stretch, nullptr, box);
    };
    std::vector<GlassCoverage> faces;
    const GlassCoverage shown = drawn(0, nullptr);
    if (shown.alpha.empty()) {
      return faces;
    }
    for (std::size_t face = 1; face < glyphs.size(); ++face) {
      faces.push_back(drawn(face, &shown));
    }
    return faces;
  };
}

std::string ClockView::placeName(const ClockState& state, std::string_view where) const {
  std::string place = std::format(
      "{} {} {} {} {} {}", where, state.clockFamily, state.clockTracking, state.clockStroke, state.clockStretch,
      state.clockSplit
  );
  if (!state.clockBreathes) {
    place += std::format(" {} {}", state.clockWeight, state.clockVariations);
  }
  for (const Label* label : {m_lines[0], m_lines[1], m_lines[2], m_accent}) {
    if (!label->visible()) {
      continue;
    }
    place += std::format("\n{} {} {}", label->fontSize(), label->y(), withDigit(label->text(), '0'));
  }
  return place;
}

void ClockView::setGlassDrawn(bool drawn) {
  for (Label* label : {m_lines[0], m_lines[1], m_lines[2], m_accent}) {
    label->setOpacity(drawn ? 0.0F : 1.0F);
  }
  if (m_grow > 0.0F) {
    for (Label* label : m_glow) {
      label->setOpacity(drawn ? 0.0F : 1.0F);
    }
  }
  if (std::exchange(m_glassDrawn, drawn) != drawn) {
    moveDateTone(false);
  }
}

void ClockView::setGlassInk(glass::Ink ink, bool animate) {
  m_glassInk = ink;
  moveDateTone(animate);
}

void ClockView::moveDateTone(bool animate) {
  const bool dark = m_dateInk ? *m_dateInk == glass::Ink::Black : m_glassDrawn && m_glassInk == glass::Ink::Black;
  const float tone = dark ? 1.0F : 0.0F;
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

void ClockView::applyDateInk() {
  const bool secondary = m_dateSecondary;
  m_date->setColor(lerpColor(
      secondary ? lock_ink::ink2() : lock_ink::ink1(), secondary ? lock_ink::darkInk2() : lock_ink::darkInk1(),
      m_dateTone
  ));
  const Color shadow = lock_ink::textShadow();
  m_date->setShadow(withAlpha(shadow, shadow.a * (1.0F - m_dateTone)), 0.0F, 1.0F);
}
