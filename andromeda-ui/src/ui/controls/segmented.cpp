#include "ui/controls/segmented.h"

#include "render/animation/animation_manager.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/controls/lens_track.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/controls/separator.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/accessible.h"
#include "tokens/segmented.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>
#include <utility>

namespace {
  constexpr FontWeight kSelectedWeight = FontWeight::SemiBold;
}

Segmented::Segmented() {
  setAccessible({.role = AccessibleRole::TabList});
  setDirection(FlexDirection::Horizontal);
  setAlign(FlexAlign::Stretch);
  setGap(0.0F);
  applyOuterStyle();

  // First child: the lens draws over the track and under every segment.
  m_lens = std::make_unique<LensTrack>();
  m_lens->attach(*this, animationManager(), false, m_scale);
  m_paletteConn = paletteChanged().connect([this] { restyleLens(); });

  auto area = std::make_unique<InputArea>();
  area->setFocusable(true);
  area->setHitTestVisible(false);
  m_focusArea = static_cast<InputArea*>(addChild(std::move(area)));
  m_focusArea->setParticipatesInLayout(false);
  m_focusArea->setZIndex(2);

  m_rovingNav.setOptions(
      RovingListNavController::Options{
          .axis = RovingListNavAxis::Horizontal,
          .mode = RovingListNavMode::FollowFocus,
          .scrollIntoView = {},
          .syncIndexFromSelection = [this] { return m_selected < m_buttons.size() ? m_selected : 0; },
      }
  );
  m_rovingNav.bindFocusArea(m_focusArea);
  m_focusArea->setOnFocusGain([this] {
    m_rovingNav.onFocusGain();
    syncFocusRing();
  });
  m_focusArea->setOnFocusLoss([this] {
    m_rovingNav.onFocusLoss();
    syncFocusRing();
  });
  m_focusArea->setOnFocusVisibleChange([this] { syncFocusRing(); });
}

Segmented::~Segmented() = default;

void Segmented::setAnimationManager(AnimationManager* animations) {
  m_lens->setAnimations(animations);
  Flex::setAnimationManager(animations);
}

std::size_t Segmented::addOption(std::string_view label) { return addOption(label, std::string_view{}); }

std::size_t Segmented::addOption(std::string_view label, std::string_view glyph) {
  const std::size_t index = m_buttons.size();
  if (index > 0) {
    auto sep = makeSegmentSeparator();
    m_separators.push_back(sep.get());
    addChild(std::move(sep));
  }
  auto btn = makeSegmentButton(label, glyph, index);
  Button* raw = btn.get();
  m_buttons.push_back(raw);
  m_rovingNav.registerItem(raw, [this, index] { setSelectedIndex(index); });
  addChild(std::move(btn));
  refreshVariants();
  applyWeights();
  return index;
}

void Segmented::setSelectedIndex(std::size_t index) {
  if (index >= m_buttons.size() || index == m_selected) {
    return;
  }
  m_selected = index;
  refreshVariants();
  crossWeights();
  placeLens(true);
  m_rovingNav.notifyExternalSelectionChanged();
  if (m_onChange) {
    m_onChange(index);
  }
}

void Segmented::clearSelection() {
  if (m_selected >= m_buttons.size()) {
    return;
  }
  m_selected = m_buttons.size();
  refreshVariants();
  crossWeights();
  placeLens(true);
}

void Segmented::setText(Text text) {
  m_text = text;
  const float fs = effectiveFontSize();
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      btn->setFontSize(fs);
      btn->setGlyphSize(fs);
    }
  }
}

void Segmented::setScale(float scale) {
  m_scale = std::max(0.1F, scale);
  applyOuterStyle();
  const float fs = effectiveFontSize();
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      applyButtonMetrics(*btn);
      btn->setFontSize(fs);
      btn->setGlyphSize(fs);
    }
  }
  const float ruleW = std::max(1.0F, Style::borderWidth * m_scale);
  for (Separator* sep : m_separators) {
    if (sep != nullptr) {
      sep->setThickness(ruleW);
    }
  }
  refreshVariants();
  restyleLens();
  markLayoutDirty();
}

void Segmented::setCompact(bool compact) {
  if (m_compact == compact) {
    return;
  }
  m_compact = compact;
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      applyButtonMetrics(*btn);
    }
  }
  markLayoutDirty();
}

void Segmented::setPadding(float padding) {
  m_outerPadding = padding;
  Flex::setPadding(padding);
}

void Segmented::setPadding(float vertical, float horizontal) {
  m_outerPadding = vertical;
  Flex::setPadding(vertical, horizontal);
}

void Segmented::setPadding(float top, float right, float bottom, float left) {
  m_outerPadding = top;
  Flex::setPadding(top, right, bottom, left);
}

void Segmented::setOptionTooltip(std::size_t index, std::string_view text) {
  if (index < m_buttons.size() && m_buttons[index] != nullptr) {
    m_buttons[index]->setTooltip(text);
  }
}

void Segmented::clearOptions() {
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      (void)removeChild(btn);
    }
  }
  for (Separator* sep : m_separators) {
    if (sep != nullptr) {
      (void)removeChild(sep);
    }
  }
  m_buttons.clear();
  m_separators.clear();
  m_rovingNav.clearItems();
  m_lens->hide();
  m_selected = 0;
  markLayoutDirty();
}

void Segmented::setOnChange(std::function<void(std::size_t)> callback) { m_onChange = std::move(callback); }

void Segmented::setSurfaceOpacity(float opacity) {
  const float clamped = std::clamp(opacity, 0.0F, 1.0F);
  if (m_surfaceOpacity == clamped) {
    return;
  }
  m_surfaceOpacity = clamped;
  applyOuterStyle();
}

void Segmented::setSurfaceRole(ColorRole role) {
  if (m_surfaceRole == role) {
    return;
  }
  m_surfaceRole = role;
  applyOuterStyle();
}

void Segmented::setSurfaceStroke(ColorRole role) {
  m_surfaceStroke = role;
  applyOuterStyle();
}

void Segmented::setThumbRoles(ColorRole fill, ColorRole label) {
  if (m_thumbFill == fill && m_thumbLabel == label) {
    return;
  }
  m_thumbFill = fill;
  m_thumbLabel = label;
  refreshVariants();
  restyleLens();
}

void Segmented::setGlassThumb(bool glass) {
  m_lens->setGlass(glass);
  restyleLens();
}

void Segmented::setEnabled(bool enabled) {
  if (m_enabled == enabled) {
    return;
  }
  m_enabled = enabled;
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      btn->setEnabled(enabled);
    }
  }
  setOpacity(Style::enabledOpacity(enabled));
  syncFocusRing();
}

std::unique_ptr<Separator> Segmented::makeSegmentSeparator() {
  auto sep = std::make_unique<Separator>();
  sep->setOrientation(SeparatorOrientation::VerticalRule);
  sep->setThickness(std::max(1.0F, Style::borderWidth * m_scale));
  sep->setColor(colorSpecFromRole(ColorRole::Stroke));
  sep->setFlexGrow(0.0F);
  return sep;
}

std::unique_ptr<Button>
Segmented::makeSegmentButton(std::string_view label, std::string_view glyph, std::size_t index) {
  auto btn = std::make_unique<Button>();
  if (!glyph.empty()) {
    btn->setGlyph(glyph);
    btn->setGlyphSize(effectiveFontSize());
  }
  if (!label.empty()) {
    btn->setText(label);
    btn->setFontSize(effectiveFontSize());
  }
  applyButtonMetrics(*btn);
  btn->setOnClick([this, index] { setSelectedIndex(index); });
  btn->setOnEnter([this, index] { paintSegment(index); });
  btn->setOnLeave([this, index] { paintSegment(index); });
  btn->setTabStop(false);
  btn->setFlexGrow(m_equalSegmentWidths ? 1.0F : 0.0F);
  btn->setContentAlign(ButtonContentAlign::Center);
  btn->setEnabled(m_enabled);
  return btn;
}

void Segmented::setSegmentWidth(float width) {
  m_segmentWidth = width;
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      applyButtonMetrics(*btn);
    }
  }
  markLayoutDirty();
}

void Segmented::addMark(std::size_t index, std::unique_ptr<Node> mark) {
  mark->setParticipatesInLayout(false);
  mark->setHitTestVisible(false);
  m_buttons.at(index)->addChild(std::move(mark));
}

void Segmented::applyButtonMetrics(Button& button) const {
  if (m_segmentWidth > 0.0F) {
    button.setMinHeight((Tokens::componentSegmentedHeight - Tokens::componentSegmentedInset - Tokens::componentSegmentedInset) * m_scale);
    button.setPadding(0.0F, 0.0F);
    button.setMinWidth(m_segmentWidth * m_scale);
    button.setMaxWidth(m_segmentWidth * m_scale);
    return;
  }
  if (m_compact) {
    button.setMinHeight(Style::controlHeight * m_scale);
    button.setPadding(Style::spaceXs * m_scale, Style::spaceSm * m_scale);
    return;
  }

  button.setMinHeight((Tokens::componentSegmentedHeight - Tokens::componentSegmentedInset - Tokens::componentSegmentedInset) * m_scale);
  button.setPadding(0.0F, m_segmentPadding.value_or(Style::spaceMd) * m_scale);
}

void Segmented::setSegmentPadding(float padding) {
  m_segmentPadding = padding;
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      applyButtonMetrics(*btn);
    }
  }
  markLayoutDirty();
}

void Segmented::setEqualSegmentWidths(bool equalWidths) {
  if (m_equalSegmentWidths == equalWidths) {
    return;
  }
  m_equalSegmentWidths = equalWidths;
  for (Button* b : m_buttons) {
    if (b != nullptr) {
      b->setFlexGrow(m_equalSegmentWidths ? 1.0F : 0.0F);
    }
  }
  markLayoutDirty();
}

void Segmented::refreshVariants() {
  for (std::size_t i = 0; i < m_buttons.size(); ++i) {
    if (m_buttons[i] != nullptr) {
      Accessible& tab = m_buttons[i]->accessibleState();
      tab.role = AccessibleRole::Tab;
      tab.selected = i == m_selected;
    }
  }
  const std::size_t n = m_buttons.size();
  const float r = (Tokens::componentSegmentedHeight * 0.5F - Tokens::componentSegmentedInset) * m_scale;
  for (std::size_t i = 0; i < n; ++i) {
    if (i > 0 && i - 1 < m_separators.size() && m_separators[i - 1] != nullptr) {
      m_separators[i - 1]->setVisible(false);
    }
    if (m_buttons[i] == nullptr) {
      continue;
    }
    paintSegment(i);
    m_buttons[i]->setRadii(Radii{r, r, r, r});
  }
}

// The wash follows the pointer alone: a clicked segment keeps the focus, which must not read as hover.
void Segmented::paintSegment(std::size_t index) {
  if (index >= m_buttons.size() || m_buttons[index] == nullptr) {
    return;
  }
  Button& button = *m_buttons[index];
  const bool on = index == m_selected;
  const Button::ButtonStateColors rest{
      .bg = clearColorSpec(), .border = clearColorSpec(),
      .label = colorSpecFromRole(on ? m_thumbLabel : ColorRole::Label2)
  };
  auto hover = rest;
  auto pressed = rest;
  if (!on) {
    hover.bg = colorSpecFromRole(ColorRole::Fill1);
    pressed.bg = colorSpecFromRole(ColorRole::Fill2);
  }
  const auto& state = button.hovered() ? hover : rest;
  button.setCustomPalette(Button::ButtonPalette{
      .borderWidth = 0.0F, .normal = state, .hover = state, .pressed = pressed, .disabled = rest
  });
}

void Segmented::applyWeights() {
  for (std::size_t i = 0; i < m_buttons.size(); ++i) {
    if (m_buttons[i] != nullptr && m_buttons[i]->label() != nullptr) {
      m_buttons[i]->label()->setFontWeight(i == m_selected ? kSelectedWeight : FontWeight::Normal);
    }
  }
}

// Rulebook P1: the text weight crosses at half of the colour fade.
void Segmented::crossWeights() {
  if (animationManager() == nullptr || width() <= 0.0F) {
    applyWeights();
    return;
  }
  animationManager()->cancel(m_weightAnimId);
  m_weightAnimId = animationManager()->animateGated(
      0.0F, 1.0F, Style::spring(Tokens::springFade), [](float) {}, 0.5F, [this] { applyWeights(); },
      [this] { m_weightAnimId = 0; }, this
  );
}

float Segmented::heldWidth(Renderer& renderer, Button& button) const {
  const Label* label = button.label();
  if (label == nullptr || !label->visible()) {
    return 0.0F;
  }
  float held = button.paddingLeft() + button.paddingRight()
      + std::ceil(renderer.measureText(label->text(), label->fontSize(), TextFont{.weight = kSelectedWeight}).width);
  if (Glyph* glyph = button.glyph(); glyph != nullptr && glyph->visible()) {
    glyph->measure(renderer);
    held += glyph->width() + button.gap();
  }
  return held;
}

void Segmented::holdWidths(Renderer& renderer) {
  if (m_segmentWidth > 0.0F) {
    return;
  }
  for (Button* btn : m_buttons) {
    if (btn != nullptr) {
      btn->setMinWidth(m_equalSegmentWidths ? 0.0F : heldWidth(renderer, *btn));
    }
  }
}

void Segmented::shareWidth(Renderer& renderer, float width) {
  const float room = width - paddingLeft() - paddingRight();
  if (!m_equalSegmentWidths || m_buttons.empty() || room <= 0.0F) {
    return;
  }
  std::vector<float> held;
  held.reserve(m_buttons.size());
  for (Button* btn : m_buttons) {
    held.push_back(btn != nullptr ? heldWidth(renderer, *btn) : 0.0F);
  }
  const float count = static_cast<float>(held.size());
  const float total = std::accumulate(held.begin(), held.end(), 0.0F);
  const bool equal = std::ranges::max(held) <= room / count;
  const float spare = std::max(0.0F, room - total) / count;
  for (std::size_t i = 0; i < m_buttons.size(); ++i) {
    if (m_buttons[i] != nullptr) {
      m_buttons[i]->setFlexGrow(equal ? 1.0F : held[i] + spare);
    }
  }
}

void Segmented::placeLens(bool animate) {
  if (m_selected >= m_buttons.size() || m_buttons[m_selected] == nullptr) {
    m_lens->hide();
    return;
  }
  const Button& segment = *m_buttons[m_selected];
  if (segment.width() <= 0.0F || segment.height() <= 0.0F) {
    return;
  }
  m_lens->moveTo(
      segment.x(), segment.x() + segment.width(), segment.y(), segment.height(), segment.height() * 0.5F, animate
  );
}

void Segmented::restyleLens() {
  m_lens->setFlat(m_thumbFill == ColorRole::Lens ? std::nullopt : std::optional(colorSpecFromRole(m_thumbFill)));
  m_lens->restyle(m_scale);
}

void Segmented::syncFocusRing() {
  m_focusRing.sync(
      *this, m_enabled && FocusRing::wanted(m_focusArea),
      {.width = width(), .height = height(), .radius = std::min(radius(), height() * 0.5F)}
  );
}

void Segmented::applyOuterStyle() {
  Flex::setPadding(m_outerPadding);
  setFill(colorSpecFromRole(m_surfaceRole, m_surfaceOpacity));
  if (m_surfaceStroke.has_value()) {
    setBorder(colorSpecFromRole(*m_surfaceStroke), std::max(1.0F, Style::borderWidth * m_scale));
  } else {
    clearBorder();
  }
  setRadius(Tokens::componentSegmentedHeight * 0.5F * m_scale);
}

void Segmented::doLayout(Renderer& renderer) {
  holdWidths(renderer);
  shareWidth(renderer, width());
  Flex::doLayout(renderer);
  settleLayout();
}

LayoutSize Segmented::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
  holdWidths(renderer);
  LayoutSize size = Flex::doMeasure(renderer, constraints);
  if (m_equalSegmentWidths && !constraints.hasExactWidth()) {
    float held = paddingLeft() + paddingRight();
    for (Button* btn : m_buttons) {
      if (btn != nullptr) {
        held += heldWidth(renderer, *btn);
      }
    }
    size.width = constraints.constrainWidth(std::max(size.width, held));
  }
  return size;
}

void Segmented::doArrange(Renderer& renderer, const LayoutRect& rect) {
  holdWidths(renderer);
  shareWidth(renderer, rect.width);
  Flex::doArrange(renderer, rect);
  settleLayout();
}

void Segmented::settleLayout() {
  m_rovingNav.layoutOverlay(width(), height());
  const bool travels = m_continued.has_value() && width() > 0.0F;
  if (travels) {
    m_lens->continueFrom(m_continued->lens);
    m_continued.reset();
  }
  placeLens(travels);
  syncFocusRing();
}

Segmented::Motion Segmented::motion() const {
  return m_continued.value_or(Motion{.selected = m_selected, .lens = m_lens->motion()});
}

void Segmented::continueFrom(const Motion& motion) {
  if (motion.lens.shown && (motion.lens.moving || motion.selected != m_selected)) {
    m_continued = motion;
  }
}

float Segmented::effectiveFontSize() const noexcept {
  switch (m_text) {
  case Text::Caption:
    return Tokens::typeCaption.size * m_scale;
  case Text::Footnote:
    return Tokens::typeFootnote.size * m_scale;
  case Text::Symbol:
    return Tokens::sizeSymbol * m_scale;
  case Text::Body:
    break;
  }
  return Tokens::typeBody.size * m_scale;
}
