#include "shell/bar/widgets/sticky_keys_widget.h"

#include "compositors/shell_wayland_connection.h"
#include "desktop-unstable-v1-client-protocol.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <string>

namespace {

  struct Modifier {
    std::uint32_t bit;
    const char* name; // a key cap's word, the same in every language
  };

  constexpr std::array kOrder{
      Modifier{DSK_SHELL_V1_ACCESSIBILITY_MODIFIER_CONTROL, "Ctrl"},
      Modifier{DSK_SHELL_V1_ACCESSIBILITY_MODIFIER_ALT, "Alt"},
      Modifier{DSK_SHELL_V1_ACCESSIBILITY_MODIFIER_SHIFT, "Shift"},
      Modifier{DSK_SHELL_V1_ACCESSIBILITY_MODIFIER_SUPER, "Super"},
      Modifier{DSK_SHELL_V1_ACCESSIBILITY_MODIFIER_ALT_GR, "AltGr"},
  };

} // namespace

void StickyKeysWidget::create() {
  static_assert(kOrder.size() == kModifiers);
  auto row = ui::row({.out = &m_row, .align = FlexAlign::Center});
  for (std::size_t i = 0; i < kModifiers; ++i) {
    Item& item = m_items[i];
    row->addChild(ui::row(
        {.out = &item.box, .align = FlexAlign::Center, .visible = false},
        ui::label({.out = &item.name, .text = kOrder[i].name, .maxLines = 1}),
        ui::glyph({.out = &item.lock, .glyph = "lock"})
    ));
  }
  auto root = ui::inputArea({.acceptedButtons = 0}, std::move(row));
  root->setAccessible({.role = AccessibleRole::Label});
  setRoot(std::move(root));
}

void StickyKeysWidget::doUpdate(Renderer& /*renderer*/) {
  const auto& state = m_wayland.stickyModifiers();
  std::string names;
  for (std::size_t i = 0; i < kModifiers; ++i) {
    const bool locked = (state.locked & kOrder[i].bit) != 0;
    const bool shown = locked || (state.latched & kOrder[i].bit) != 0;
    m_items[i].box->setVisible(shown);
    m_items[i].lock->setVisible(locked);
    if (shown) {
      names += names.empty() ? "" : ", ";
      names += i18n::tr(locked ? "bar.sticky-keys.locked" : "bar.sticky-keys.latched", "key", kOrder[i].name);
    }
  }
  root()->accessibleState().name = i18n::tr("bar.sticky-keys.name", "keys", names);
}

void StickyKeysWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  if (root() == nullptr || m_row == nullptr) {
    return;
  }
  const bool vertical = containerHeight > containerWidth;
  const auto color = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1));
  m_row->setDirection(vertical ? FlexDirection::Vertical : FlexDirection::Horizontal);
  m_row->setGap(Style::spaceSm * m_contentScale);
  for (const Item& item : m_items) {
    item.box->setGap(Style::spaceXs * 0.5F * m_contentScale);
    item.name->setFontSize(Style::fontSizeBody * fontScale());
    item.name->setFontWeight(labelFontWeight());
    item.name->setFontFamily(labelFontFamily());
    item.name->setColor(color);
    item.lock->setGlyphSize(Style::fontSizeCaption * m_contentScale);
    item.lock->setColor(color);
  }
  m_row->layout(renderer);
  root()->setSize(m_row->width(), m_row->height());
}
