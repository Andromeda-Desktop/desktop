#include "shell/bar/widgets/show_desktop_widget.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace {
  // The logo's eye beside symbols of 16. Its line and its smile are heavier than in the logo, to read at this size.
  constexpr float kEyeWidth = 28.0F;
  constexpr float kEyeHeight = 14.0F;
  constexpr float kEyeLine = 1.6F;
  constexpr float kSmileSize = 18.0F;
  constexpr float kPupilWidth = 2.8F;
  constexpr float kPupilHeight = 6.0F;
  constexpr float kPupilClosed = 1.8F;
  constexpr float kPupilOffset = 5.6F; // from the middle of the eye to the middle of a pupil
  // The logo's own colours, the same in light and dark.
  constexpr Color kVisor = rgba(0.055F, 0.055F, 0.075F, 1.0F);
  constexpr Color kRim = rgba(1.0F, 1.0F, 1.0F, 1.0F);
  constexpr Color kLight = rgba(0.486F, 0.961F, 0.902F, 1.0F);
} // namespace

ShowDesktopWidget::ShowDesktopWidget(bool verticalBar, Options /*options*/) : m_verticalBar(verticalBar) {}

void ShowDesktopWidget::create() {
  auto area = ui::inputArea({});
  const std::string name = i18n::tr("settings.gestures.actions.show-desktop");
  area->setTooltip(name);
  area->setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
  area->setOnEnter([this](const InputArea::PointerData&) { setHovered(true); });
  area->setOnLeave([this] { setHovered(false); });
  area->addChild(ui::box({.out = &m_visor, .fill = fixedColorSpec(kVisor)}));
  area->addChild(ui::glyph({.out = &m_smile, .glyph = "andromeda-eyes-smile", .color = fixedColorSpec(kLight)}));
  for (Box*& pupil : m_pupils) {
    area->addChild(ui::box({.out = &pupil, .fill = fixedColorSpec(kLight)}));
  }
  setRoot(std::move(area));
}

void ShowDesktopWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  auto* node = root();
  if (node == nullptr) {
    return;
  }
  // A bar that stands on its side may be narrower than the eye.
  const float air = 2.0F * Tokens::spaceP2 * m_contentScale;
  m_unit = m_verticalBar ? std::min(m_contentScale, std::max(0.0F, containerWidth - air) / kEyeWidth) : m_contentScale;
  const float pixel = 1.0F / std::max(0.1F, renderer.renderScale());
  const auto whole = [pixel](float value) { return std::round(value / pixel) * pixel; };

  const float width = whole(kEyeWidth * m_unit);
  const float height = whole(kEyeHeight * m_unit);
  const float after = m_roomAfter.has_value() ? std::max(0.0F, Tokens::spaceP12 * m_contentScale - *m_roomAfter) : 0.0F;
  node->setSize(m_verticalBar ? containerWidth : width + after, m_verticalBar ? height + after : containerHeight);

  const float x = m_verticalBar ? whole((containerWidth - width) * 0.5F) : 0.0F;
  const float y = m_verticalBar ? 0.0F : whole((containerHeight - height) * 0.5F);
  m_visor->setPosition(x, y);
  m_visor->setSize(width, height);
  m_visor->setRadius(height * 0.5F);
  m_visor->setBorder(fixedColorSpec(kRim), std::max(pixel, kEyeLine * m_unit));
  m_smile->setGlyphSize(kSmileSize * m_unit);
  m_smile->measure(renderer);
  m_smile->setPosition(x + (width - m_smile->width()) * 0.5F, y + (height - m_smile->height()) * 0.5F);
  applyOpen(m_open);
}

void ShowDesktopWidget::applyOpen(float open) {
  m_open = std::clamp(open, 0.0F, 1.0F);
  // The smile leaves in the first half; the pupils come before it is gone and grow from its line.
  m_smile->setOpacity(std::clamp(1.0F - 2.0F * m_open, 0.0F, 1.0F));
  const float shown = std::clamp((m_open - 0.2F) / 0.4F, 0.0F, 1.0F);
  const float width = kPupilWidth * m_unit;
  const float height = std::lerp(kPupilClosed, kPupilHeight, m_open) * m_unit;
  const float middleX = m_visor->x() + m_visor->width() * 0.5F;
  const float middleY = m_visor->y() + m_visor->height() * 0.5F;
  for (std::size_t i = 0; i < m_pupils.size(); ++i) {
    Box* pupil = m_pupils[i];
    const float offset = (i == 0 ? -kPupilOffset : kPupilOffset) * m_unit;
    pupil->setVisible(shown > 0.0F);
    pupil->setOpacity(shown);
    pupil->setSize(width, height);
    pupil->setRadius(std::min(width, height) * 0.5F);
    pupil->setPosition(middleX + offset - width * 0.5F, middleY - height * 0.5F);
  }
}

void ShowDesktopWidget::moveTo(float open) {
  if (m_animations == nullptr) {
    applyOpen(open);
  } else {
    m_anim = m_animations->drive(
        m_anim, m_open, open, Style::spring(Tokens::springFade),
        [this](float value) {
          applyOpen(value);
          requestRedraw();
        },
        [this] { m_anim = 0; }, this, 0.0F, Unit::Opacity, true
    );
  }
  requestRedraw();
}

void ShowDesktopWidget::setHovered(bool hovered) {
  m_hovered = hovered;
  moveTo(hovered ? 1.0F : 0.0F);
}

// A blink: the eye shuts at once and opens again. Without motion it opens in the same frame, so nothing flickers.
void ShowDesktopWidget::onGestureDispatch(
    noctalia::bar::Gesture /*gesture*/, const noctalia::bar::WidgetAction& /*action*/
) {
  if (!m_hovered) {
    return;
  }
  if (m_animations != nullptr && m_anim != 0) {
    m_animations->cancel(m_anim);
    m_anim = 0;
  }
  applyOpen(0.0F);
  moveTo(1.0F);
}
