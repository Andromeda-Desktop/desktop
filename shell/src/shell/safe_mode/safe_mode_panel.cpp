#include "shell/safe_mode/safe_mode_panel.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "shell/panel/panel_manager.h"
#include "tokens/island_center.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/controls/toggle.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <utility>

namespace {

  const float& kPadding = Tokens::spaceP16;

  std::unique_ptr<Label> text(std::string words, float size, ColorRole color, float scale, int lines = 1) {
    return ui::label({
        .text = std::move(words),
        .fontSize = size * scale,
        .color = colorSpecFromRole(color),
        .maxLines = lines,
        .ellipsize = TextEllipsize::End,
    });
  }

} // namespace

float SafeModePanel::preferredWidth() const {
  return scaled(2.0F * Tokens::componentIslandCenterRestWidth + kPadding); // as wide as the other cards under the pills
}

float SafeModePanel::preferredHeight() const { return 12.0F * preferredWidth(); } // the screen ends it

float SafeModePanel::contentPadding() const noexcept { return kPadding; }

void SafeModePanel::create() {
  m_plugins = m_hooks.plugins();
  const float s = contentScale();
  auto column = ui::column({.out = &m_column, .align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * s});

  auto head = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  auto title = text(i18n::tr("safe-mode.title"), Tokens::typeTitle3.size, ColorRole::Label1, s);
  title->setFontWeight(FontWeight::SemiBold);
  title->setFlexGrow(1.0F);
  head->addChild(
      ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s},
          ui::glyph({
              .glyph = "shield-check",
              .glyphSize = Tokens::sizeSymbol * s,
              .color = colorSpecFromRole(ColorRole::Label1),
          }),
          std::move(title)
      )
  );
  head->addChild(text(i18n::tr("safe-mode.body"), Tokens::typeParagraph.size, ColorRole::Label2, s, 6));
  column->addChild(std::move(head));

  const float height = Tokens::sizeControlM * s;
  auto actions = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  actions->addChild(
      ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true},
          ui::button({
              .text = i18n::tr("safe-mode.report"),
              .fontSize = Style::fontSizeBody * s,
              .variant = ButtonVariant::Tonal,
              .minHeight = height,
              .paddingV = 0.0F,
              .radius = height * 0.5F,
              .flexGrow = 1.0F,
              .onClick = [this] { m_hooks.saveReport(); },
          }),
          ui::button({
              .out = &m_leave,
              .text = i18n::tr("safe-mode.leave"),
              .fontSize = Style::fontSizeBody * s,
              .variant = ButtonVariant::Primary,
              .minHeight = height,
              .paddingV = 0.0F,
              .radius = height * 0.5F,
              .flexGrow = 1.0F,
              .onClick = [this] { m_hooks.leave(); },
          })
      )
  );

  auto row = std::make_unique<Button>();
  row->setVariant(ButtonVariant::Ghost);
  row->setDirection(FlexDirection::Horizontal);
  row->setAlign(FlexAlign::Center);
  row->setMinHeight(height);
  row->setPadding(0.0F);
  row->setGap(Tokens::spaceP8 * s);
  row->setStateFillless(true);
  auto name = text(i18n::tr("safe-mode.off.title"), Style::fontSizeBody, ColorRole::Label1, s);
  name->setFlexGrow(1.0F);
  row->addChild(std::move(name));
  auto count = text(
      m_plugins.empty() ? std::string() : i18n::trp("safe-mode.off.count", static_cast<int>(m_plugins.size())),
      Style::fontSizeBody, ColorRole::Label2, s
  );
  m_count = static_cast<Label*>(row->addChild(std::move(count)));
  row->addChild(
      ui::glyph({
          .out = &m_chevron,
          .glyph = "chevron-right",
          .glyphSize = Tokens::sizeSymbolInline * s,
          .color = colorSpecFromRole(ColorRole::Label2),
      })
  );
  row->setOnClick([this] { showList(!m_listShown); });
  row->accessibleState().name = i18n::tr("safe-mode.off.title");
  actions->addChild(std::move(row));
  column->addChild(std::move(actions));

  auto list = ui::column({.out = &m_list, .align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
  if (!m_plugins.empty()) {
    auto card = ui::column({
        .align = FlexAlign::Stretch,
        .paddingV = Tokens::spaceP8 * s,
        .paddingH = Tokens::spaceP12 * s,
        .fill = colorSpecFromRole(ColorRole::Fill1),
        .radius = Style::scaledRadius(Tokens::radiusR16, s),
    });
    auto caption = text(i18n::tr("safe-mode.off.plugins"), Tokens::typeFootnote.size, ColorRole::Label2, s, 2);
    card->addChild(ui::row({.align = FlexAlign::Center, .minHeight = Tokens::sizeControlS * s}, std::move(caption)));
    for (const Plugin& plugin : m_plugins) {
      card->addChild(pluginRow(plugin));
    }
    list->addChild(std::move(card));
  }
  list->addChild(text(i18n::tr("safe-mode.off.others"), Tokens::typeFootnote.size, ColorRole::Label2, s, 6));
  column->addChild(std::move(list));

  setRoot(std::move(column));
  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }
  showList(m_listShown);
}

std::unique_ptr<Flex> SafeModePanel::pluginRow(const Plugin& plugin) {
  const float s = contentScale();
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::sizeRow * s});
  row->addChild(
      ui::glyph({
          .glyph = "puzzle",
          .glyphSize = Tokens::sizeSymbol * s,
          .color = colorSpecFromRole(ColorRole::Label2),
      })
  );
  auto name = text(plugin.name, Style::fontSizeBody, ColorRole::Label1, s);
  name->setFlexGrow(1.0F);
  row->addChild(std::move(name));
  Toggle* toggle = nullptr;
  row->addChild(
      ui::toggle({
          .out = &toggle,
          .checkedImmediate = plugin.on,
          .scale = s,
          .onChange = [this, id = plugin.id](bool on) { m_hooks.setPlugin(id, on); },
      })
  );
  toggle->accessibleState().name = plugin.name;
  return row;
}

void SafeModePanel::showList(bool on) {
  m_listShown = on;
  if (m_list == nullptr) {
    return;
  }
  m_list->setVisible(on);
  m_list->setParticipatesInLayout(on);
  m_count->setVisible(!on);
  m_chevron->setGlyph(on ? "chevron-down" : "chevron-right");
  PanelManager::instance().requestLayout();
}

void SafeModePanel::onOpen(std::string_view context) {
  m_listShown = context == "off";
  showList(m_listShown);
}

void SafeModePanel::onClose() {
  m_column = nullptr;
  m_list = nullptr;
  m_chevron = nullptr;
  m_count = nullptr;
  m_leave = nullptr;
  m_listShown = false;
  clearReleasedRoot();
}

InputArea* SafeModePanel::initialFocusArea() const {
  return m_leave != nullptr && pendingOpenContext() != kByItself ? m_leave->inputArea() : nullptr;
}

float SafeModePanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_column == nullptr) {
    return 0.0F;
  }
  m_column->setSize(contentWidth, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(contentWidth);
  return m_column->measure(renderer, constraints).height;
}

void SafeModePanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_column == nullptr) {
    return;
  }
  m_column->setSize(width, height);
  m_column->layout(renderer);
}
