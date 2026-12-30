#include "shell/bar/widgets/notification_widget.h"

#include "notification/notification_manager.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/panel/panel_manager.h"
#include "tokens/bar.h"
#include "ui/builders.h"
#include "ui/controls/count_badge.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace {
  constexpr float kDotBaseSize = 6.0F;
  // The count on the upper right corner of the bell, in the bell's box of 16: beside its left half and above it. The
  // symbol "andromeda-bell-badge" has the same corner cut away, so a thin gap keeps the two apart.
  constexpr const char* kNotchedBell = "andromeda-bell-badge";
  constexpr float kBadgeLeft = 10.6F;
  constexpr float kBadgeTop = -3.8F;
  constexpr float kBadgeHeight = 13.0F;
  constexpr float kBadgeText = 9.5F;
  constexpr float kBadgePadding = 0.5F; // of the badge's own padding
  // Room for a count of two digits, so the bar stands still until there are a hundred.
  constexpr float kCountReach = 28.0F;
  constexpr float kCountLead = 2.0F;
} // namespace

NotificationWidget::NotificationWidget(NotificationManager* manager, wl_output* /*output*/, Options options)
    : m_manager(manager), m_hideWhenNoUnread(options.hideWhenNoUnread), m_showCount(options.showCount),
      m_cellSize(options.cellSize) {}

void NotificationWidget::create() {
  auto area = ui::inputArea({});

  area->addChild(
      ui::glyph({
          .out = &m_glyph,
          .glyph = "bell",
          .glyphSize = Tokens::componentBarIcon * m_contentScale,
          .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
      })
  );

  if (m_showCount) {
    auto badge = ui::box({
        .out = &m_countBadge,
        .fill = colorSpecFromRole(ColorRole::Accent),
        .visible = false,
    });
    badge->addChild(
        ui::label({
            .out = &m_countLabel,
            .fontSize = kBadgeText * m_contentScale,
            .fontWeight = FontWeight::Bold,
            .color = colorSpecFromRole(ColorRole::OnAccent),
        })
    );
    area->addChild(std::move(badge));
  } else {
    const float dotSize = kDotBaseSize * m_contentScale;
    m_dot = area->addChild(
        ui::box({
            .fill = colorSpecFromRole(ColorRole::Accent),
            .radius = dotSize * 0.5F,
            .width = dotSize,
            .height = dotSize,
            .visible = false,
        })
    );
  }

  setRoot(std::move(area));
  refreshIndicatorState();
}

// hide_when_no_unread would pull the widget out from under the pointer the moment the panel it
// just opened marks everything read. The latch clears itself once that panel closes.
void NotificationWidget::onGestureDispatch(noctalia::bar::Gesture gesture, const noctalia::bar::WidgetAction& action) {
  (void)gesture;
  (void)action;
  m_openedPanelByClick = true;
}

void NotificationWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  auto* rootNode = root();
  if (m_glyph == nullptr || rootNode == nullptr) {
    return;
  }

  refreshIndicatorState();
  if (!rootNode->visible()) {
    rootNode->setSize(0.0F, 0.0F);
    return;
  }

  const float s = m_contentScale;
  m_glyph->setGlyphSize(Tokens::componentBarIcon * s);
  m_glyph->setGlyph(shownGlyph());
  m_glyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
  m_glyph->measure(renderer);
  const bool vertical = containerHeight > containerWidth;
  const float cross = vertical ? containerWidth : containerHeight;
  // A cell taller than the bar was made for another bar (a taskbar of 48 turned into small islands).
  const float asked = static_cast<float>(m_cellSize) * s;
  const float cell = asked <= cross ? asked : 0.0F;
  const float reach = layoutCountBadge(renderer);
  // What the capsule leaves of the bar's cross size: it clips the rest.
  const float across = m_capsuleCross > 0.0F ? std::min(cross, m_capsuleCross) : cross;
  float width = std::max(cell, m_glyph->width());
  float height = std::max(cell, m_glyph->height());
  float x = std::round((width - m_glyph->width()) * 0.5F);
  if (m_countBadge != nullptr && vertical) {
    width = std::max(m_glyph->width(), across);
    height = std::max(height, m_glyph->height() - 2.0F * std::round(kBadgeTop * s));
    x = std::max(0.0F, std::min(std::round((width - m_glyph->width()) * 0.5F), width - reach));
  } else if (m_countBadge != nullptr) {
    x = cell > 0.0F ? x : std::round(kCountLead * s);
    width = std::max(width, x + std::max(reach, cell > 0.0F ? 0.0F : std::round(kCountReach * s)));
  }
  m_glyph->setPosition(x, std::round((height - m_glyph->height()) * 0.5F));
  rootNode->setSize(width, height);

  if (m_dot != nullptr) {
    const float dotSize = kDotBaseSize * s;
    // Inside the symbol box, not the §9.4 overhang: bar slots clip to the widget bounds (deviations.md).
    m_dot->setPosition(m_glyph->x() + m_glyph->width() - dotSize, m_glyph->y());
  }
  if (m_countBadge != nullptr) {
    // Three digits on a narrow bar cover more of the bell instead of losing their end.
    const float left = std::min(m_glyph->x() + kBadgeLeft * s, std::max(0.0F, width - m_countBadge->width()));
    const float top = vertical ? 0.0F : std::min(0.0F, (height - across) * 0.5F);
    m_countBadge->setPosition(left, std::max(top, m_glyph->y() + kBadgeTop * s));
  }
}

// Sizes the count and says how far it reaches from the left of the bell's box.
float NotificationWidget::layoutCountBadge(Renderer& renderer) {
  if (m_countBadge == nullptr || m_countLabel == nullptr || !m_countBadge->visible()) {
    return 0.0F;
  }
  const float height = kBadgeHeight * m_contentScale;
  return kBadgeLeft * m_contentScale
      + count_badge::layout(
             renderer, *m_countBadge, *m_countLabel, m_unreadCount, height, kBadgePadding * m_contentScale
      );
}

const std::string& NotificationWidget::shownGlyph() const {
  static const std::string kNotched = kNotchedBell;
  return m_countBadge != nullptr && m_countBadge->visible() && m_glyphName == "bell" ? kNotched : m_glyphName;
}

void NotificationWidget::doUpdate(Renderer& renderer) {
  const std::size_t unread = m_unreadCount;
  refreshIndicatorState();
  if (m_unreadCount != unread && m_countBadge != nullptr) {
    layoutCountBadge(renderer);
    if (Node* rootNode = root(); rootNode != nullptr) {
      rootNode->markLayoutDirty(); // a third digit needs more room, and gives it back
    }
  }
}

void NotificationWidget::refreshIndicatorState() {
  const bool hasNotifications = (m_manager != nullptr) && m_manager->hasUnreadNotificationHistory();
  const std::size_t unread = m_manager != nullptr ? m_manager->unreadNotificationCount() : 0;
  const bool dndEnabled = (m_manager != nullptr) && m_manager->doNotDisturb();

  if (Node* rootNode = root(); rootNode != nullptr) {
    if (m_openedPanelByClick) {
      m_openedPanelByClick = PanelManager::instance().isOpenPanel("control-center");
    }
    const bool showWidget = m_openedPanelByClick || !m_hideWhenNoUnread || hasNotifications;
    rootNode->setVisible(showWidget);
    rootNode->setParticipatesInLayout(showWidget);
    if (!showWidget) {
      rootNode->setSize(0.0F, 0.0F);
    }
  }

  // The bell shows the glyph of the Focus that is on (docs/focus.md §6 F2).
  std::string glyph = "bell";
  if (const auto& active = m_manager->focus().active(); dndEnabled && active.has_value()) {
    if (const focus::Focus* on = m_manager->focus().find(active->focusId); on != nullptr) {
      glyph = on->glyph;
    }
  }
  if (hasNotifications == m_hasNotifications && dndEnabled == m_dndEnabled && glyph == m_glyphName
      && unread == m_unreadCount) {
    return;
  }
  m_unreadCount = unread;
  m_hasNotifications = hasNotifications;
  m_dndEnabled = dndEnabled;
  m_glyphName = glyph;
  if (m_glyph != nullptr) {
    m_glyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
  }
  if (m_dot != nullptr) {
    m_dot->setVisible(m_hasNotifications && !m_dndEnabled);
  }
  if (m_countBadge != nullptr) {
    m_countBadge->setVisible(m_unreadCount > 0 && !m_dndEnabled);
  }
  if (m_glyph != nullptr) {
    m_glyph->setGlyph(shownGlyph());
  }
}
