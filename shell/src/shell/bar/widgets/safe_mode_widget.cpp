#include "shell/bar/widgets/safe_mode_widget.h"

#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "tokens/bar.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace {
  constexpr std::string_view kPanelId = "safe-mode";
  const float& kEnd = Tokens::spaceP12;
  const float& kGap = Tokens::spaceP8;
} // namespace

void SafeModeWidget::create() {
  const float radius =
      Style::scaledRadius(m_form == Form::Pill ? Tokens::radiusR16 : Tokens::radiusR12, m_contentScale);
  auto root = ui::inputArea({.out = &m_area});
  m_area->setOnEnter([this](const InputArea::PointerData&) { setHovered(true); });
  m_area->setOnLeave([this] { setHovered(false); });
  m_area->setOnClick([this](const InputArea::PointerData&) { requestPanelToggle(kPanelId); });
  const auto fill = [&](Box*& out, ColorRole color, float opacity) {
    m_area->addChild(
        ui::box({
            .out = &out,
            .fill = colorSpecFromRole(color),
            .radius = radius,
            .opacity = opacity,
            .configure = [](Box& box) { box.setHitTestVisible(false); },
        })
    );
  };
  if (m_form != Form::Pill) {
    fill(m_plate, ColorRole::Fill2, 1.0F);
  }
  fill(m_wash, ColorRole::Fill2, 0.0F);
  m_area->addChild(
      ui::glyph({
          .out = &m_glyph,
          .glyph = "shield-check",
          .glyphSize = Tokens::componentBarIcon * m_contentScale,
          .color = colorSpecFromRole(ColorRole::Label1),
      })
  );
  m_area->addChild(
      ui::label({
          .out = &m_label,
          .text = i18n::tr("safe-mode.title"),
          .fontSize = Style::fontSizeBody * m_contentScale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .autoScroll = false,
      })
  );
  m_area->setAccessible({.role = AccessibleRole::Button, .name = i18n::tr("safe-mode.title"), .actionName = "press"});
  if (m_compact) {
    m_area->setTooltip(i18n::tr("safe-mode.title"));
  }
  setRoot(std::move(root));
}

void SafeModeWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  if (m_area == nullptr) {
    return;
  }
  const float s = m_contentScale;
  const bool alone = m_compact || containerHeight > containerWidth;
  const float tall = m_form == Form::Pill ? Tokens::sizeControlM
      : m_form == Form::Capsule           ? Tokens::sizeControlS
                                          : Tokens::sizeControlM;
  const float height = std::round(tall * s);
  m_glyph->measure(renderer);
  m_label->setVisible(!alone);
  const float end = std::round((m_form == Form::Pill ? kEnd : kGap) * s);
  float width = m_glyph->width();
  if (alone) {
    width = std::max(width, height - 2.0F * end);
  } else {
    m_label->measure(renderer);
    width += std::round(kGap * s) + std::ceil(m_label->width());
  }
  width += 2.0F * end;
  // The taskbar packs its cells edge to edge; the soft fill needs air before the next symbol.
  m_area->setSize(width + (m_form == Form::Place ? std::round(kGap * s) : 0.0F), height);
  for (Box* box : {m_plate, m_wash}) {
    if (box != nullptr) {
      box->setSize(width, height);
    }
  }
  m_glyph->setPosition(
      alone ? std::round((width - m_glyph->width()) * 0.5F) : end, std::round((height - m_glyph->height()) * 0.5F)
  );
  m_label->setPosition(end + m_glyph->width() + std::round(kGap * s), std::round((height - m_label->height()) * 0.5F));
}

void SafeModeWidget::setHovered(bool hovered) {
  const float to = hovered ? 1.0F : 0.0F;
  const auto apply = [this](float shown) {
    m_washShown = shown;
    m_wash->setOpacity(std::clamp(shown, 0.0F, 1.0F));
    requestRedraw();
  };
  if (m_animations == nullptr) {
    apply(to);
    return;
  }
  m_animations->cancelForOwner(m_wash);
  m_animations->animateSpring(
      m_washShown, to, Style::spring(hovered ? Tokens::springFade : Tokens::springFadeOut), apply, {}, m_wash
  );
  requestRedraw();
}

const Node* SafeModeWidget::panelSource(std::string_view panelId) const {
  return panelId == kPanelId ? root() : nullptr;
}
