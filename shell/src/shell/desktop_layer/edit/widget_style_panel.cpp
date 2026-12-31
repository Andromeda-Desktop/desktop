#include "shell/desktop_layer/edit/widget_style_panel.h"

#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "shell/desktop/widget_setting_rows.h"
#include "tokens/desktop_edit.h"
#include "ui/builders.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <format>
#include <utility>

namespace {

  // One line per row that shows: a change of these lines is a change of the rows.
  std::vector<std::string>
  shownRows(const std::vector<settings::WidgetSettingSpec>& specs, const desktop_edit::WidgetSettings& settings) {
    std::vector<std::string> rows;
    for (const settings::WidgetSettingSpec& spec : specs) {
      if (desktop_settings::settingRowShows(spec, settings, specs)) {
        rows.push_back(std::format(
            "{} {} {} {} {}", spec.schema.key, std::to_underlying(spec.control), spec.schema.minValue.value_or(0.0),
            spec.schema.maxValue.value_or(0.0), spec.note
        ));
      }
    }
    return rows;
  }

  bool holdsRows(const WidgetSettingValue& value) {
    return std::holds_alternative<std::vector<std::string>>(value)
        || std::holds_alternative<WidgetSettingStringMap>(value);
  }

} // namespace

WidgetStylePanel::WidgetStylePanel(Node& parent, InputDispatcher& dispatcher, Actions actions)
    : m_parent(parent), m_dispatcher(dispatcher), m_actions(std::move(actions)) {}

WidgetStylePanel::~WidgetStylePanel() { clear(); }

Node* WidgetStylePanel::root() const noexcept { return m_panel; }

bool WidgetStylePanel::layoutDirty() const noexcept { return m_panel != nullptr && m_panel->layoutDirty(); }

void WidgetStylePanel::clear() {
  if (m_panel == nullptr) {
    return;
  }
  m_clearing = true;
  const std::unique_ptr<Node> gone = m_parent.removeChild(m_panel);
  // Before the areas are freed.
  m_dispatcher.forgetDetached();
  m_clearing = false;
  m_panel = nullptr;
  m_scroll = nullptr;
  m_noRoom = nullptr;
}

void WidgetStylePanel::sync(Renderer& renderer, Content content) {
  std::vector<std::string> rows = shownRows(content.specs, content.settings);
  const bool same = !m_stale
      && content.id == m_content.id
      && content.scale == m_content.scale
      && content.width == m_content.width
      && content.settings == m_values
      && rows == m_rows;
  if (same || (m_panel != nullptr && m_dispatcher.pointerCaptured())) {
    return;
  }
  m_content = std::move(content);
  m_values = m_content.settings;
  m_rows = std::move(rows);
  m_stale = false;
  build(renderer);
}

void WidgetStylePanel::build(Renderer& renderer) {
  const auto focus = m_dispatcher.captureTabFocus();
  const bool hadFocus = focused();
  const bool noRoom = m_noRoom != nullptr && m_noRoom->visible();
  const float offset = m_scroll != nullptr ? m_scroll->scrollOffset() : 0.0F;
  const float scale = m_content.scale;
  clear();

  auto title = ui::label({
      .text = m_content.title,
      .fontSize = Tokens::typeHeadline.size * scale,
      .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = 1,
      .flexGrow = 1.0F,
  });
  auto full = ui::label({
      .out = &m_noRoom,
      .text = i18n::tr("desktop-widgets.style.no-room"),
      .fontSize = Tokens::typeFootnote.size * scale,
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 1,
      .visible = noRoom,
  });
  auto scroll = ui::scrollView({
      .out = &m_scroll,
      .contentScale = scale,
      .viewportPaddingH = 0.0F,
      .viewportPaddingV = 0.0F,
      .flexGrow = 1.0F,
  });
  Flex* rows = scroll->content();
  rows->setDirection(FlexDirection::Vertical);
  rows->setAlign(FlexAlign::Stretch);
  rows->setGap(Tokens::spaceP4 * scale);

  desktop_settings::addSettingRows(
      *rows, m_content.specs, m_content.settings,
      {
          .scale = scale,
          .rowHeight = Tokens::componentDesktopEditStyleRow,
          .labelGrow = 1.0F,
          .controlGrow = 2.0F,
          .change = [this, alive = std::weak_ptr<int>(m_alive)](
                        const std::string& key, WidgetSettingValue value
                    ) -> std::optional<double> {
            if (alive.expired() || m_clearing) {
              return std::nullopt;
            }
            WidgetSettingValue shown = value;
            const std::optional<double> kept = m_actions.change(key, std::move(value));
            if (kept.has_value()) {
              if (std::holds_alternative<std::int64_t>(shown)) {
                shown = static_cast<std::int64_t>(*kept);
              } else {
                shown = *kept;
              }
            }
            // A list draws a row for each of its entries.
            m_stale = m_stale || holdsRows(shown);
            m_values.insert_or_assign(key, std::move(shown));
            return kept;
          },
          .settle =
              [this, alive = std::weak_ptr<int>(m_alive)](const std::string& key) {
                if (!alive.expired() && !m_clearing) {
                  m_actions.settle(key);
                }
              },
      }
  );

  auto panel = ui::column(
      {
          .out = &m_panel,
          .align = FlexAlign::Stretch,
          .gap = Tokens::spaceP8 * scale,
          .padding = Tokens::spaceP12 * scale,
          .clipChildren = true,
      },
      ui::row(
          {.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true}, std::move(title),
          std::move(full)
      ),
      std::move(scroll)
  );
  panel->setAccessible({.role = AccessibleRole::Dialog, .name = m_content.title});
  m_parent.addChild(std::move(panel));

  const float padding = 2.0F * Tokens::spaceP12 * scale;
  LayoutConstraints column;
  column.setExactWidth(std::max(0.0F, m_content.width - padding));
  m_fullHeight = std::ceil(
      padding
      + m_panel->children().front()->measure(renderer, column).height
      + Tokens::spaceP8 * scale
      + rows->measure(renderer, column).height
  );

  m_scroll->requestScrollToOffset(offset);
  if (hadFocus) {
    m_dispatcher.restoreTabFocus(focus);
  }
}

void WidgetStylePanel::setNoRoom(bool noRoom) {
  if (m_noRoom != nullptr && m_noRoom->visible() != noRoom) {
    m_noRoom->setVisible(noRoom);
  }
}

void WidgetStylePanel::place(Renderer& renderer, const desktop_widgets::WidgetBox& box) {
  if (m_panel == nullptr) {
    return;
  }
  m_box = box;
  m_panel->setPosition(box.x, box.y);
  m_panel->setSize(box.width, box.height);
  m_panel->layout(renderer);
}

void WidgetStylePanel::focusFirst() {
  if (InputArea* first = m_dispatcher.firstTabFocusUnder(m_panel); first != nullptr) {
    m_dispatcher.setKeyboardFocus(first);
  }
}

void WidgetStylePanel::cycleFocus(bool backwards) {
  if (m_panel == nullptr) {
    return;
  }
  (void)m_dispatcher.cycleTabFocusInSubtree(m_panel, backwards);
  if (const InputArea* area = m_dispatcher.focusedArea(); area != nullptr) {
    m_scroll->requestScrollIntoView(area);
  }
}

bool WidgetStylePanel::focused() const {
  if (m_panel == nullptr) {
    return false;
  }
  for (const Node* node = m_dispatcher.focusedArea(); node != nullptr; node = node->parent()) {
    if (node == m_panel) {
      return true;
    }
  }
  return false;
}
