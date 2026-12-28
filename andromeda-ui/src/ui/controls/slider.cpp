#include "ui/controls/slider.h"
#include "core/input/pointer_axis.h"

#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "render/core/render_styles.h"
#include "render/scene/input_area.h"
#include "render/scene/rect_node.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/accessible.h"

#include <algorithm>
#include <cmath>
#include "core/input/input_codes.h"
#include <memory>

namespace {

  constexpr double kValueEpsilon = 0.0001;

  // A ratio step's product, as short as a settings file keeps it.
  double thousandths(double value) { return std::round(value * 1000.0) / 1000.0; }

  RoundedRectStyle solidStyle(const Color& fill, float radius) {
    return RoundedRectStyle{
        .fill = fill,
        .border = fill,
        .fillMode = FillMode::Solid,
        .radius = radius,
        .softness = 1.0F,
        .borderWidth = 0.0F,
    };
  }

  Color resolved(const Node* node, ColorRole role, float alpha = 1.0F) { return colorForRole(role, alpha, node); }

} // namespace

double nearestStop(double value, double minValue, double maxValue, double step) noexcept {
  const double clamped = std::clamp(value, minValue, maxValue);
  if (step <= 0.0) {
    return clamped;
  }
  const double stop = std::clamp(minValue + std::round((clamped - minValue) / step) * step, minValue, maxValue);
  return maxValue - clamped < std::abs(clamped - stop) ? maxValue : stop;
}

double stopsAway(double from, double count, double minValue, double step) noexcept {
  const double steps = (from - minValue) / step;
  const double whole = std::round(steps);
  const bool between = std::abs(steps - whole) > kValueEpsilon;
  return minValue + ((between ? (count < 0.0 ? std::ceil(steps) : std::floor(steps)) : whole) + count) * step;
}

struct Slider::Sections final : Node {
  struct Segment {
    RectNode* track;
    RectNode* buffered;
    RectNode* played;
  };
  std::vector<float> cuts;
  std::vector<Segment> parts;
  std::function<void(std::optional<double>)> preview;
  float gap = 0.0F;
  float end = 0.0F;
};

struct Slider::Track final : RectNode {
  Sections* sections = nullptr;
};

Slider::Slider() {
  setAccessible({.role = AccessibleRole::Slider});
  accessibleState().setValue = [this](double value) {
    setValue(value);
    if (m_onDragEnd) {
      m_onDragEnd();
    }
  };
  auto track = std::make_unique<Track>();
  m_track = static_cast<Track*>(addChild(std::move(track)));

  auto fill = std::make_unique<RectNode>();
  m_fill = static_cast<RectNode*>(addChild(std::move(fill)));

  auto thumb = std::make_unique<RectNode>();
  m_thumb = static_cast<RectNode*>(addChild(std::move(thumb)));

  auto area = std::make_unique<InputArea>();
  area->setOnEnter([this](const InputArea::PointerData& data) {
    preview(data.localX);
    applyVisualState();
    markPaintDirty();
  });
  area->setOnCancel([this] {
    m_grabOffset = 0.0F;
    endPreview();
    applyVisualState();
    markPaintDirty();
  });
  area->setOnLeave([this] {
    endPreview();
    applyVisualState();
    markPaintDirty();
  });
  area->setOnPress([this](const InputArea::PointerData& data) {
    if (!m_enabled || data.button != BTN_LEFT) {
      return;
    }
    if (!data.pressed) {
      m_grabOffset = 0.0F;
      applyVisualState();
      markPaintDirty();
      if (m_onDragEnd) {
        m_onDragEnd();
      }
      return;
    }
    applyVisualState();
    const float offset = data.localX - valueX();
    const bool onKnob = !m_filled && std::abs(offset) <= m_thumbSizePx * 0.5F;
    m_grabOffset = onKnob ? offset : 0.0F;
    if (!onKnob) {
      updateFromLocalX(data.localX);
    }
    markPaintDirty();
  });
  area->setOnMotion([this](const InputArea::PointerData& data) {
    preview(data.localX - m_grabOffset);
    if (!m_enabled || m_inputArea == nullptr || !m_inputArea->pressed()) {
      return;
    }
    updateFromLocalX(data.localX - m_grabOffset);
  });
  area->setOnAxisHandler([this](const InputArea::PointerData& data) {
    if (!m_enabled || !m_wheelAdjustEnabled || data.axis != PointerAxis::Vertical) {
      return false;
    }
    const auto lines = static_cast<double>(data.scrollSteps());
    if (lines == 0.0) {
      return false;
    }
    if (m_max <= m_min) {
      return false;
    }
    // Wayland convention: positive axisLines = scroll down. Scroll up should increase.
    setValue(stepped(m_value, -lines));
    if (m_onDragEnd) {
      m_onDragEnd();
    }
    return true;
  });
  area->setFocusable(true);
  area->setOnFocusGain([this] { syncFocusRing(); });
  area->setOnFocusLoss([this] { syncFocusRing(); });
  area->setOnFocusVisibleChange([this] { syncFocusRing(); });
  area->setOnKeyDown([this](const InputArea::KeyData& key) {
    if (!key.pressed || !m_enabled || m_max <= m_min) {
      return;
    }
    if (KeybindMatcher::matches(KeybindAction::Left, key.sym, key.modifiers)) {
      setValue(stepped(m_value, Style::rtl() ? 1.0 : -1.0));
      if (m_onDragEnd) {
        m_onDragEnd();
      }
    } else if (KeybindMatcher::matches(KeybindAction::Right, key.sym, key.modifiers)) {
      setValue(stepped(m_value, Style::rtl() ? -1.0 : 1.0));
      if (m_onDragEnd) {
        m_onDragEnd();
      }
    } else if (KeySymbol::isPageDown(key.sym)) {
      setValue(stepped(m_value, -10.0));
      if (m_onDragEnd) {
        m_onDragEnd();
      }
    } else if (KeySymbol::isPageUp(key.sym)) {
      setValue(stepped(m_value, 10.0));
      if (m_onDragEnd) {
        m_onDragEnd();
      }
    } else if (KeySymbol::isHome(key.sym)) {
      setValue(m_min);
      if (m_onDragEnd) {
        m_onDragEnd();
      }
    } else if (KeySymbol::isEnd(key.sym)) {
      setValue(m_max);
      if (m_onDragEnd) {
        m_onDragEnd();
      }
    }
  });
  m_inputArea = static_cast<InputArea*>(addChild(std::move(area)));

  m_paletteConn = paletteChanged().connect([this] {
    applyVisualState();
    markPaintDirty();
  });
  applyVisualState();
}

void Slider::setRange(double minValue, double maxValue) {
  if (maxValue < minValue) {
    std::swap(minValue, maxValue);
  }
  if (m_min == minValue && m_max == maxValue) {
    return;
  }
  m_min = minValue;
  m_max = maxValue;
  const double next = snapped(m_value);
  const bool valueChanged = std::abs(next - m_value) >= kValueEpsilon;
  m_value = next;
  updateGeometry();
  markPaintDirty();
  if (valueChanged && m_onValueChanged) {
    m_onValueChanged(m_value);
  }
}

void Slider::setStep(double step) {
  m_step = std::max(step, 0.0);
  const double next = snapped(m_value);
  const bool valueChanged = std::abs(next - m_value) >= kValueEpsilon;
  m_value = next;
  updateGeometry();
  markPaintDirty();
  if (valueChanged && m_onValueChanged) {
    m_onValueChanged(m_value);
  }
}

void Slider::setStepRatio(double ratio) {
  m_stepRatio = ratio > 1.0 ? ratio : 0.0;
  updateGeometry();
  markPaintDirty();
}

double Slider::stepped(double from, double count) const noexcept {
  if (m_stepRatio > 0.0) {
    return thousandths(std::clamp(from * std::pow(m_stepRatio, count), m_min, m_max));
  }
  return m_step > 0.0 ? stopsAway(from, count, m_min, m_step) : from + count * (m_max - m_min) * 0.05;
}

double Slider::positionOf(double value) const noexcept {
  if (m_max <= m_min) {
    return 0.0;
  }
  const double clamped = std::clamp(value, m_min, m_max);
  if (m_stepRatio > 0.0 && m_min > 0.0) {
    return std::log(clamped / m_min) / std::log(m_max / m_min);
  }
  return (clamped - m_min) / (m_max - m_min);
}

void Slider::setValue(double value) {
  const double next = snapped(value);
  if (std::abs(next - m_value) < kValueEpsilon) {
    return;
  }
  m_value = next;
  updateGeometry();
  if (m_filled) {
    applyVisualState();
  }
  markPaintDirty();
  if (m_onValueChanged) {
    m_onValueChanged(m_value);
  }
  if (m_onLevelChanged) {
    m_onLevelChanged();
  }
}

void Slider::setEnabled(bool enabled) {
  accessibleState().disabled = !enabled;
  if (m_enabled == enabled) {
    return;
  }
  m_enabled = enabled;
  if (m_inputArea != nullptr) {
    m_inputArea->setEnabled(enabled);
  }
  if (!enabled) {
    m_grabOffset = 0.0F;
    endPreview();
  }
  setOpacity(Style::enabledOpacity(enabled));
  applyVisualState();
  syncFocusRing();
  markPaintDirty();
}

void Slider::setTrackHeight(float height) {
  m_trackHeight = std::max(1.0F, height);
  updateGeometry();
  markLayoutDirty();
}

void Slider::setThumbSize(float size) {
  m_thumbSizePx = std::max(1.0F, size);
  updateGeometry();
  markLayoutDirty();
}

void Slider::setThumbPressScale(float scale) {
  m_thumbPressScale = std::max(1.0F, scale);
  applyVisualState();
}

void Slider::setControlHeight(float height) {
  m_controlHeightPx = std::max(1.0F, height);
  updateGeometry();
  markLayoutDirty();
}

void Slider::setFilled(bool filled) {
  m_filled = filled;
  updateGeometry();
  applyVisualState();
  markLayoutDirty();
}

void Slider::setTrackRadius(float radius) {
  m_trackRadius = radius;
  updateGeometry();
  applyVisualState();
}

void Slider::setColors(ColorRole fill, ColorRole track) {
  m_colors = Colors{.fill = fill, .track = track};
  applyVisualState();
}

void Slider::setWheelAdjustEnabled(bool enabled) { m_wheelAdjustEnabled = enabled; }

void Slider::setOnValueChanged(std::function<void(double)> callback) { m_onValueChanged = std::move(callback); }

void Slider::setOnDragEnd(std::function<void()> callback) { m_onDragEnd = std::move(callback); }

bool Slider::dragging() const noexcept { return m_inputArea != nullptr && m_inputArea->pressed(); }

void Slider::doLayout(Renderer& /*renderer*/) {
  updateGeometry();
  applyVisualState();
}

LayoutSize Slider::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
  return measureByLayout(renderer, constraints);
}

void Slider::doArrange(Renderer& renderer, const LayoutRect& rect) { arrangeByLayout(renderer, rect); }

void Slider::updateGeometry() {
  const double step = m_stepRatio > 0.0 ? m_value * (m_stepRatio - 1.0) : m_step;
  accessibleState().value = AccessibleValue{.current = m_value, .minimum = m_min, .maximum = m_max, .step = step};
  const float widthPx = width() > 0.0F ? width() : Style::sliderDefaultWidth;
  const float heightPx =
      m_filled ? m_controlHeightPx : std::max({m_thumbSizePx, m_trackHeight, m_controlHeightPx});
  setSize(widthPx, heightPx);

  const float trackH = m_filled ? heightPx : m_trackHeight;
  const float pad = m_filled ? 0.0F : Style::sliderHorizontalPadding;
  const float trackY = (heightPx - trackH) * 0.5F;
  const float trackX = pad;
  const float trackW = std::max(0.0F, widthPx - pad * 2.0F);
  const float thumbX = valueX();
  const float thumbY = (heightPx - m_thumbSizePx) * 0.5F;

  m_track->setPosition(trackX, trackY);
  m_track->setFrameSize(trackW, trackH);

  float fillX = Style::rtl() ? thumbX : trackX;
  float fillWidth = Style::rtl() ? trackX + trackW - thumbX : thumbX - trackX;
  const float capWidth = m_trackRadius > 0.0F ? std::min(m_trackRadius * 2.0F, trackH) : trackH;
  if (m_filled && fillWidth > 0.0F && fillWidth < capWidth) {
    // Keep a full round cap at the start edge for low values; 0 shows no fill.
    fillWidth = std::min(capWidth, trackW);
    fillX = Style::rtl() ? trackX + trackW - fillWidth : trackX;
  }
  m_fill->setPosition(fillX, trackY);
  m_fill->setFrameSize(std::max(0.0F, fillWidth), trackH);

  m_thumb->setPosition(thumbX - m_thumbSizePx * 0.5F, thumbY);
  m_thumb->setFrameSize(m_thumbSizePx, m_thumbSizePx);

  m_inputArea->setPosition(0.0F, 0.0F);
  m_inputArea->setFrameSize(widthPx, heightPx);
  updateSections();
  syncFocusRing();
}

float Slider::thumbInset(float trackWidth) const noexcept {
  return m_filled ? 0.0F : std::min(m_thumbSizePx, trackWidth) * 0.5F;
}

Slider::Travel Slider::travel() const noexcept {
  const float widthPx = width() > 0.0F ? width() : Style::sliderDefaultWidth;
  const float pad = m_filled ? 0.0F : Style::sliderHorizontalPadding;
  const float trackW = std::max(0.0F, widthPx - pad * 2.0F);
  const float inset = thumbInset(trackW);
  return {.start = pad + inset, .length = trackW - inset * 2.0F};
}

float Slider::xAt(float normalized) const noexcept {
  const auto [start, length] = travel();
  return start + (Style::rtl() ? 1.0F - normalized : normalized) * length;
}

void Slider::syncFocusRing() {
  const float height = m_filled ? this->height() : m_thumbSizePx;
  const float radius = m_filled && m_trackRadius > 0.0F ? std::min(m_trackRadius, height * 0.5F) : height * 0.5F;
  m_focusRing.sync(
      *this, m_enabled && FocusRing::wanted(m_inputArea),
      m_filled ? FocusRing::Shape{.width = width(), .height = height, .radius = radius}
               : FocusRing::Shape{.x = m_thumb->x(), .y = m_thumb->y(), .width = height, .height = height,
                                  .radius = radius}
  );
}

double Slider::valueAt(float x) const {
  const auto [start, length] = travel();
  if (length <= 0.0F) {
    return m_value;
  }
  const double raw = static_cast<double>(std::clamp((x - start) / length, 0.0F, 1.0F));
  const double t = Style::rtl() ? 1.0 - raw : raw;
  if (m_stepRatio > 0.0 && m_min > 0.0) {
    const double count = std::round(t * std::log(m_max / m_min) / std::log(m_stepRatio));
    const double step = stepped(m_min, count);
    // The maximum is a stop of its own, past the last power.
    return std::abs(1.0 - t) < std::abs(positionOf(step) - t) ? m_max : step;
  }
  return m_min + t * (m_max - m_min);
}

void Slider::updateFromLocalX(float x) { setValue(valueAt(x)); }

void Slider::setSections(std::vector<float> cuts, float gap) {
  if (m_track->sections == nullptr) {
    m_track->sections = static_cast<Sections*>(insertChildAt(2, std::make_unique<Sections>()));
    m_track->setVisible(false);
    m_fill->setVisible(false);
  }
  std::erase_if(cuts, [](float p) { return !(p > 0.0F && p < 1.0F); });
  std::ranges::sort(cuts);
  m_track->sections->cuts = std::move(cuts);
  m_track->sections->gap = std::max(gap, 0.0F);
  updateGeometry();
  markPaintDirty();
}

void Slider::setBuffered(float end) {
  if (m_track->sections != nullptr && m_track->sections->end != end) {
    m_track->sections->end = std::clamp(end, 0.0F, 1.0F);
    updateSections();
    markPaintDirty();
  }
}

void Slider::setOnPreview(std::function<void(std::optional<double>)> callback) {
  if (m_track->sections == nullptr) {
    setSections({}, 0.0F);
  }
  m_track->sections->preview = std::move(callback);
}

void Slider::preview(float x) {
  if (m_enabled && m_track->sections && m_track->sections->preview) {
    m_track->sections->preview(valueAt(x));
  }
}

void Slider::endPreview() {
  if (m_track->sections && m_track->sections->preview) {
    m_track->sections->preview(std::nullopt);
  }
}

void Slider::updateSections() {
  if (m_track->sections == nullptr) {
    return;
  }
  auto& section = *m_track->sections;
  const float w = m_track->width();
  const float h = m_track->height();
  const bool rtl = Style::rtl();
  const float gap = section.gap;
  const float inset = thumbInset(w);
  const auto at = [&](float t) { return inset + t * (w - inset * 2.0F); };
  const float played = at(normalizedValue());
  const float cached = at(section.end);
  section.setPosition(m_track->x(), m_track->y());
  section.setSize(w, h);
  std::size_t count = 0;
  float start = 0.0F;
  auto buffered = m_fill->style();
  buffered.fill.a *= Style::disabledOutlineAlpha;
  const auto draw = [&](float end) {
    if (section.parts.size() == count) {
      auto add = [&] { return static_cast<RectNode*>(section.addChild(std::make_unique<RectNode>())); };
      section.parts.push_back({add(), add(), add()});
    }
    auto& part = section.parts[count++];
    const auto span = [&](RectNode& node, float left, float right, const RoundedRectStyle& style) {
      node.setVisible(right > left);
      if (right > left) {
        node.setPosition(rtl ? w - right : left, 0.0F);
        node.setFrameSize(right - left, h);
        node.setStyle(style);
      }
    };
    span(*part.track, start, end, m_track->style());
    span(*part.buffered, std::max(start, played), std::min(end, cached), buffered);
    span(*part.played, start, std::min(end, played), m_fill->style());
    start = end + gap;
  };
  for (const float cut : section.cuts) {
    const float end = at(cut) - gap * 0.5F;
    if (end >= start + h && end + gap + h <= w) {
      draw(end);
    }
  }
  draw(w);
  for (; count < section.parts.size(); ++count) {
    auto& part = section.parts[count];
    part.track->setVisible(false);
    part.buffered->setVisible(false);
    part.played->setVisible(false);
  }
}

void Slider::applyVisualState() {
  const bool hovering = m_inputArea != nullptr && m_inputArea->hovered();
  const bool pressing = m_inputArea != nullptr && m_inputArea->pressed();

  Color trackColor = resolved(this, ColorRole::Stroke);
  Color fillColor = resolved(this, ColorRole::Accent);
  const Color thumbColor = resolved(this, ColorRole::OnAccent);
  const Color thumbBorder = resolved(this, m_enabled && hovering && !pressing ? ColorRole::Fill3 : ColorRole::Stroke);
  m_thumb->setVisible(!m_filled);

  if (m_filled) {
    // The parent pill (a glass piece) is the track; the level is a lighter glass (slider_fill), ink on it is
    // on_slider_fill.
    trackColor = Color{.a = 0.0F};
    fillColor = resolved(this, ColorRole::SliderFill);
  }
  if (m_colors) {
    fillColor = resolved(this, m_colors->fill);
    trackColor = resolved(this, m_colors->track);
  }
  const float trackH = m_filled ? m_track->height() : m_trackHeight;

  const float radius = m_trackRadius > 0.0F ? std::min(m_trackRadius, trackH * 0.5F) : trackH * 0.5F;
  auto trackStyle = solidStyle(trackColor, radius);
  m_track->setStyle(trackStyle);

  auto fillStyle = solidStyle(fillColor, radius);
  if (m_filled) {
    // No edge on an empty level: a 0-wide fill would draw a stray hairline.
    fillStyle.border = resolved(this, ColorRole::SliderEdge);
    fillStyle.borderWidth = !m_colors && normalizedValue() > 0.0F ? Style::borderWidth : 0.0F;
  }
  m_fill->setStyle(fillStyle);

  auto thumbStyle = solidStyle(thumbColor, m_thumbSizePx * 0.5F);
  thumbStyle.border = thumbBorder;
  thumbStyle.borderWidth = Style::borderWidth;
  m_thumb->setStyle(thumbStyle);
  m_thumb->setTransformOrigin(m_thumbSizePx * 0.5F, m_thumbSizePx * 0.5F);
  m_thumb->setScale(pressing && m_enabled ? m_thumbPressScale : 1.0F);
  updateSections();
}

float Slider::normalizedValue() const noexcept { return static_cast<float>(positionOf(m_value)); }

double Slider::snapped(double value) const noexcept {
  return nearestStop(value, m_min, m_max, m_stepRatio > 0.0 ? 0.0 : m_step);
}
