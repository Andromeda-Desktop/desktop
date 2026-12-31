#include "shell/switcher/window_switcher_caption.h"

#include "i18n/i18n.h"
#include "shell/switcher/window_switcher_style.h"
#include "shell/switcher/window_switcher_tile.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>

std::unique_ptr<Box> WindowSwitcherCaption::build(float contentScale) {
  m_contentScale = contentScale;
  auto plate = ui::box({
      .out = &m_plate,
      .fill = colorSpecFromRole(ColorRole::SolidRegular),
      .border = scaleAlpha(colorSpecFromRole(ColorRole::Stroke), Style::disabledOutlineAlpha),
      .borderWidth = Style::borderWidth,
      .radius = Style::scaledRadiusXl(contentScale),
      .visible = false,
      .participatesInLayout = false,
  });
  plate->addChild(
      ui::column(
          {
              .out = &m_lines,
              .align = FlexAlign::Stretch,
              .justify = FlexJustify::Center,
              .gap = Style::windowSwitcherCaptionLineGap * contentScale,
              .participatesInLayout = false,
          },
          ui::label({
              .out = &m_title,
              .fontSize = Style::fontSizeCaption * contentScale,
              .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .textAlign = TextAlign::Center,
              .ellipsize = TextEllipsize::End,
          }),
          ui::label({
              .out = &m_subtitle,
              .fontSize = Style::fontSizeMini * contentScale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
              .textAlign = TextAlign::Center,
              .ellipsize = TextEllipsize::End,
          })
      )
  );
  return plate;
}

void WindowSwitcherCaption::setEntry(const WindowSwitcherEntry& entry) {
  m_title->setText(entry.title.empty() ? entry.appLabel : entry.title);
  const std::string& app = entry.appLabel.empty() ? entry.appId : entry.appLabel;
  if (!entry.minimizeState.has_value() || !entry.minimizeState->minimized) {
    m_subtitle->setText(app);
  } else {
    m_subtitle->setText(app.empty() ? i18n::tr("common.minimized") : app + " · " + i18n::tr("common.minimized"));
  }
}

void WindowSwitcherCaption::setFill(const ColorSpec& fill) { m_plate->setFill(fill); }

void WindowSwitcherCaption::setVisible(bool visible) { m_plate->setVisible(visible); }

void WindowSwitcherCaption::place(Renderer& renderer, float x, float y, float width, float height) {
  const float padding = Style::spaceLg * m_contentScale;
  const float textWidth = std::max(0.0F, width - padding * 2.0F);
  m_title->setMaxWidth(textWidth);
  m_subtitle->setMaxWidth(textWidth);
  m_title->measure(renderer);
  m_subtitle->measure(renderer);
  m_plate->setPosition(x, y);
  m_plate->setFrameSize(width, height);
  m_lines->setPosition(padding, 0.0F);
  m_lines->setFrameSize(textWidth, height);
}
