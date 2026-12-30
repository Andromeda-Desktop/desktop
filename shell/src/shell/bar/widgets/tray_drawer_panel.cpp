#include "shell/bar/widgets/tray_drawer_panel.h"

#include "bar/bar_settings.h"
#include "config/config_service.h"
#include "dbus/tray/tray_service.h"
#include "shell/bar/widgets/tray_widget.h"
#include "shell/bar/widgets/tray_settings.h"
#include "shell/panel/panel_manager.h"
#include "system/tray_identifier.h"
#include "util/string_utils.h"
#include "tokens/tray.h"

#include <algorithm>
#include <vector>

TrayDrawerPanel::TrayDrawerPanel(TrayService* tray, ConfigService* config) : m_tray(tray), m_config(config) {}

TrayDrawerPanel::~TrayDrawerPanel() = default;

PanelPlacement TrayDrawerPanel::panelPlacement() const noexcept {
  if (m_config == nullptr) {
    return PanelPlacement::Attached;
  }
  return tray::resolvedTrayOptions(*m_config).options.detachedPanel ? PanelPlacement::Floating
                                                                    : PanelPlacement::Attached;
}

float TrayDrawerPanel::resolvedItemGap() const { return Tokens::componentTrayGap; }

// Concept C: the drawer has no sheet: one row of round glass items (wrapping after componentTrayColumns), no padding.
float TrayDrawerPanel::preferredWidth() const {
  const float itemSize = scaled(Tokens::componentTrayItem);
  const float gap = resolvedItemGap();
  const std::size_t cols = std::min<std::size_t>(currentDrawerColumns(), std::max<std::size_t>(1, visibleItemCount()));
  return static_cast<float>(cols) * itemSize + static_cast<float>(cols > 1 ? cols - 1 : 0) * gap;
}

float TrayDrawerPanel::preferredHeight() const {
  const float itemSize = scaled(Tokens::componentTrayItem);
  const float gap = resolvedItemGap();
  const std::size_t count = std::max<std::size_t>(1, visibleItemCount());
  const std::size_t drawerColumns = currentDrawerColumns();
  const std::size_t rows = (count + drawerColumns - 1U) / drawerColumns;
  return static_cast<float>(rows) * itemSize + static_cast<float>(rows > 1 ? rows - 1 : 0) * gap;
}

void TrayDrawerPanel::create() {
  if (m_config == nullptr) {
    return;
  }

  const float widgetSpacing = resolvedItemGap();
  std::string barPosition = "top";
  if (!bars(m_config->config()).empty()) {
    barPosition = bars(m_config->config()).front().position;
  }

  auto resolved = tray::resolvedTrayOptions(
      *m_config,
      TrayWidgetDefinitionContext{
          .barPosition = barPosition,
          .inlineEntryGap = widgetSpacing,
      }
  );
  auto options = std::move(resolved.options);
  options.drawerMode = false;
  options.itemActivated = [] { PanelManager::instance().closePanelById("tray-drawer"); };
  options.panelGridMode = true;
  options.customItemSize = resolved.drawerItemSize;
  m_drawerWidget = std::make_unique<TrayWidget>(*m_config, m_tray, std::move(options));
  m_drawerWidget->setContentScale(contentScale());
  if (!bars(m_config->config()).empty()) {
    const auto& barConfig = bars(m_config->config()).front();
    m_drawerWidget->setBarCapsuleSpec(tray::resolvedTrayCapsuleSpec(*m_config, barConfig));
  }
  m_drawerWidget->setAnimationManager(m_animations);
  m_drawerWidget->setUpdateCallback([] { PanelManager::instance().requestUpdateOnly(); });
  m_drawerWidget->setRedrawCallback([] { PanelManager::instance().requestRedraw(); });
  m_drawerWidget->setFrameTickRequestCallback([] { PanelManager::instance().requestFrameTick(); });
  m_drawerWidget->setPanelToggleCallback([](std::string_view id, std::string_view context, std::optional<float> ax,
                                            std::optional<float> ay, Widget::PanelActivation activation,
                                            bool userInput) {
    PanelOpenRequest request{
        .anchorX = ax.has_value() ? std::round(*ax) : 0.0F,
        .anchorY = ay.has_value() ? std::round(*ay) : 0.0F,
        .hasAnchorPosition = ax.has_value() && ay.has_value(),
        .context = context,
        .userInput = userInput,
    };
    if (activation == Widget::PanelActivation::Open) {
      PanelManager::instance().openPanel(std::string(id), request);
    } else {
      PanelManager::instance().togglePanel(std::string(id), request);
    }
  });
  m_drawerWidget->create();
  setRoot(m_drawerWidget->releaseRoot());
}

void TrayDrawerPanel::onClose() {
  m_drawerWidget.reset();
  clearReleasedRoot();
}

void TrayDrawerPanel::setAnimationManager(AnimationManager* mgr) noexcept {
  Panel::setAnimationManager(mgr);
  if (m_drawerWidget != nullptr) {
    m_drawerWidget->setAnimationManager(mgr);
  }
}

void TrayDrawerPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_drawerWidget == nullptr || m_drawerWidget->root() == nullptr) {
    return;
  }
  m_drawerWidget->layout(renderer, width, height);
}

void TrayDrawerPanel::doUpdate(Renderer& renderer) {
  if (m_drawerWidget == nullptr || m_drawerWidget->root() == nullptr) {
    return;
  }
  m_drawerWidget->update(renderer);
}

std::size_t TrayDrawerPanel::currentDrawerColumns() const {
  return m_config != nullptr ? tray::resolvedTrayOptions(*m_config).options.panelGridColumns
                             : TrayWidget::Options{}.panelGridColumns;
}

std::size_t TrayDrawerPanel::visibleItemCount() const {
  if (m_tray == nullptr) {
    return 0;
  }
  const auto options = m_config != nullptr ? tray::resolvedTrayOptions(*m_config).options : TrayWidget::Options{};
  const auto& hiddenItems = options.hiddenItems;
  const auto& pinnedItems = options.pinnedItems;
  std::vector<std::string> hiddenLower;
  hiddenLower.reserve(hiddenItems.size());
  for (const auto& v : hiddenItems) {
    hiddenLower.push_back(StringUtils::toLower(v));
  }
  std::vector<std::string> pinnedLower;
  pinnedLower.reserve(pinnedItems.size());
  for (const auto& v : pinnedItems) {
    pinnedLower.push_back(StringUtils::toLower(v));
  }
  auto hasVariant = [&](std::string_view token, std::string_view value) {
    std::string raw(value);
    if (raw.empty()) {
      return false;
    }
    std::vector<std::string> variants;
    variants.push_back(raw);
    variants.push_back(StringUtils::toLower(raw));
    if (const auto slash = raw.find_last_of('/'); slash != std::string::npos && slash + 1 < raw.size()) {
      variants.push_back(raw.substr(slash + 1));
      variants.push_back(StringUtils::toLower(raw.substr(slash + 1)));
    }
    return std::ranges::contains(variants, token);
  };
  auto tokenMatches = [&](std::string_view token, const TrayItemInfo& item) {
    if (token.empty()) {
      return false;
    }
    const auto lowered = StringUtils::toLower(token);
    return hasVariant(lowered, item.id)
        || hasVariant(lowered, item.busName)
        || hasVariant(lowered, item.itemName)
        || hasVariant(lowered, item.processName)
        || hasVariant(lowered, item.objectPath)
        || hasVariant(lowered, item.iconName)
        || hasVariant(lowered, item.overlayIconName)
        || hasVariant(lowered, item.attentionIconName);
  };
  std::size_t visible = 0;
  for (const auto& item : m_tray->items()) {
    if (options.hidePassive && tray::isPassiveStatus(item)) {
      continue;
    }
    const bool hidden =
        std::ranges::any_of(hiddenLower, [&](const std::string& token) { return tokenMatches(token, item); });
    const bool pinned =
        std::ranges::any_of(pinnedLower, [&](const std::string& token) { return tray::tokenMatchesItem(token, item); });
    if (!hidden && !pinned) {
      ++visible;
    }
  }
  return visible > options.barSlots ? visible - options.barSlots : 0;
}
