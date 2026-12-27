#include "shell/tray/tray_menu.h"

#include "bar/bar_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "shell/panel/panel_manager.h"
#include "shell/tray/tray_identifier.h"
#include "shell/tray/tray_settings.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"
#include "wayland/surface.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>
#include <utility>

namespace {

  constexpr Logger kLog("tray");

  constexpr std::size_t kTrayMenuVisibleItems = 20;
  constexpr std::int32_t kPinToggleEntryId = -2147000000;
  constexpr std::int32_t kEmptyEntryId = -1;

  void closeTrayDrawerPanelIfOpen() {
    auto& panelManager = PanelManager::instance();
    if (panelManager.isOpenPanel("tray-drawer")) {
      panelManager.close();
    }
  }

  bool trayDrawerEnabled(ConfigService* config) {
    return config != nullptr && tray::resolvedTrayOptions(*config).options.drawerMode;
  }

  // Convert an icon name like "audio-input-microphone-symbolic" to a readable label like "Audio Input Microphone".
  std::string iconNameToLabel(std::string_view iconName) {
    constexpr std::string_view kSymbolicSuffix = "-symbolic";
    if (iconName.ends_with(kSymbolicSuffix)) {
      iconName.remove_suffix(kSymbolicSuffix.size());
    }
    std::string out;
    out.reserve(iconName.size());
    bool capitaliseNext = true;
    for (char c : iconName) {
      if (c == '-') {
        out.push_back(' ');
        capitaliseNext = true;
      } else if (capitaliseNext) {
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        capitaliseNext = false;
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  std::vector<ContextMenuControlEntry> menuRows(const std::vector<TrayMenuEntry>& entries) {
    std::vector<ContextMenuControlEntry> rows;
    rows.reserve(entries.size());
    for (const auto& entry : entries) {
      rows.push_back({
          .id = entry.id,
          .label = entry.label.empty() ? iconNameToLabel(entry.iconName) : entry.label,
          .enabled = entry.enabled,
          .separator = entry.separator,
          .hasSubmenu = entry.hasSubmenu,
          .checkmark = entry.checkmark,
          .radio = entry.radio,
          .toggleState = entry.toggleState,
      });
    }
    return rows;
  }

  std::optional<BarConfig> resolveTrayBarConfig(const ConfigService* config, const WaylandConnection& wayland) {
    if (config == nullptr) {
      return std::nullopt;
    }
    wl_output* const output = wayland.lastPointerOutput();
    const WaylandOutput* wlOutput = output != nullptr ? wayland.findOutputByWl(output) : nullptr;

    std::optional<BarConfig> fallback;
    for (const auto& base : bars(config->config())) {
      BarConfig resolved = wlOutput != nullptr
          ? barForOutput(base, *wlOutput, config->config().accessibility.uiScale)
          : base;
      if (!resolved.enabled) {
        continue;
      }
      if (!fallback.has_value()) {
        fallback = resolved;
      }
      for (const auto* lane : {&resolved.startWidgets, &resolved.centerWidgets, &resolved.endWidgets}) {
        if (std::ranges::contains(*lane, tray::kCanonicalTrayWidgetName)) {
          return resolved;
        }
      }
    }
    return fallback;
  }

} // namespace

TrayMenu::~TrayMenu() {
  // The popup closes in its destructor; its callbacks must not reach a bar or service that is being torn down.
  m_tray = nullptr;
  m_closedCallback = {};
  m_menu.reset();
}

void TrayMenu::initialize(
    WaylandConnection& wayland, ConfigService* config, TrayService* tray, RenderContext* renderContext
) {
  m_wayland = &wayland;
  m_config = config;
  m_tray = tray;
  m_renderContext = renderContext;
}

void TrayMenu::setClosedCallback(std::function<void()> callback) { m_closedCallback = std::move(callback); }

void TrayMenu::toggleForItem(const std::string& itemId, float contentScale, const TrayMenuAnchor& anchor) {
  const bool sameItem = m_open && itemId == m_activeItemId;
  close();
  if (itemId.empty() || sameItem || m_wayland == nullptr || m_renderContext == nullptr || m_tray == nullptr) {
    return;
  }

  // The press that dismissed this item's menu is the first half of the click that asks for it: the menu stays closed.
  if (itemId == m_lastClosedItemId
      && std::chrono::steady_clock::now() - m_lastCloseTime < std::chrono::milliseconds(300)) {
    m_lastClosedItemId.clear();
    return;
  }

  m_activeItemId = itemId;
  // Some dbusmenu servers only materialize menu rows after receiving "opened".
  m_tray->notifyMenuOpened(m_activeItemId);
  openPopup(contentScale, anchor);
}

void TrayMenu::openPopup(float contentScale, const TrayMenuAnchor& anchor) {
  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(*m_wayland, *m_renderContext);
    m_menu->setOnActivate([this](const ContextMenuControlEntry& entry) { activate(entry.id); });
    m_menu->setSubmenuLoader(
        [this](std::int32_t id, ContextMenuPopup::SubmenuReady ready) { loadSubmenu(id, std::move(ready)); },
        [this](std::int32_t id) { submenuClosed(id); }
    );
  }
  // The menu of an item in the drawer is the drawer's popup: the two leave together.
  const bool inDrawer = !anchor.onBar;
  m_menu->setOnDismissed([this, inDrawer] {
    if (inDrawer) {
      PanelManager::instance().clearActivePopup();
    }
    dismissed();
  });
  if (m_config != nullptr) {
    m_menu->setShadowConfig(m_config->config().shell.shadow);
  }

  m_open = true;
  m_rows.clear();
  refreshRows();

  Surface* const parent = m_wayland->pointerSurface();
  if (m_wayland->layerSurfaceFor(WaylandSurface::wlOf(parent)) != nullptr) {
    const float scale = std::max(0.1F, contentScale);
    PopupAnchorRect rect{.x = anchor.x, .y = anchor.y, .width = anchor.width, .height = anchor.height};
    std::string position = "top";
    if (const auto bar = resolveTrayBarConfig(m_config, *m_wayland); bar.has_value()) {
      position = bar->position;
      if (anchor.onBar) {
        rect = ContextMenuPopup::acrossBar(rect, position, bar->thickness);
      }
    }
    m_menu->open({
        .entries = menuRows(m_rows),
        .minMenuWidth = Tokens::componentMenuFixedWidth * scale,
        .contentScale = scale,
        .maxVisible = kTrayMenuVisibleItems,
        .anchor = rect,
        .parent = {.surface = parent, .output = m_wayland->lastPointerOutputId()},
        .placement = ContextMenuPopup::edgePlacement(
            position, static_cast<std::int32_t>(std::lround(Tokens::spaceChromeGap * scale))
        ),
    });
    if (inDrawer && m_menu->isOpen()) {
      PanelManager::instance().setActivePopup(m_menu.get());
    }
  }
  if (m_open && !m_menu->isOpen()) {
    kLog.debug("tray menu: no popup for id={}", m_activeItemId);
    dismissed();
  }
}

void TrayMenu::close() {
  if (m_open && m_menu != nullptr) {
    m_menu->close();
  }
}

void TrayMenu::dismissed() {
  if (!m_open) {
    return;
  }
  m_open = false;
  m_lastClosedItemId = m_activeItemId;
  m_lastCloseTime = std::chrono::steady_clock::now();
  // Stop any in-flight retry: continuing to hit GetLayout while the user is
  // spam-clicking the tray is what wedges Electron's dbusmenu handler.
  m_retryTimer.stop();
  m_submenus.clear();
  notifyClosed(0);
  if (m_closedCallback) {
    m_closedCallback();
  }
}

// On the next loop turn: a pick closes the menu first, and some apps drop their rows when they hear "closed".
void TrayMenu::notifyClosed(std::int32_t entryId) {
  if (m_tray == nullptr) {
    return;
  }
  DeferredCall::callLaterIfAlive(m_alive, [this, itemId = m_activeItemId, entryId] {
    if (m_tray != nullptr) {
      m_tray->notifyMenuClosed(itemId, entryId);
    }
  });
}

void TrayMenu::activate(std::int32_t entryId) {
  if (entryId == kPinToggleEntryId) {
    (void)toggleActiveItemPinned();
  } else if (m_tray != nullptr) {
    (void)m_tray->activateMenuEntry(m_activeItemId, entryId);
  }
  closeTrayDrawerPanelIfOpen();
}

std::vector<TrayMenuEntry> TrayMenu::loadRows() {
  auto rows = m_tray->menuEntries(m_activeItemId);
  if (!rows.empty() && trayDrawerEnabled(m_config)) {
    rows.insert(
        rows.begin(),
        TrayMenuEntry{.id = kPinToggleEntryId, .label = i18n::tr(activeItemPinned() ? "tray.menu.unpin" : "tray.menu.pin")}
    );
  }
  return rows;
}

void TrayMenu::refreshRows() {
  m_retryTimer.stop();
  auto rows = loadRows();
  if (rows.empty()) {
    rows.push_back(TrayMenuEntry{.id = kEmptyEntryId, .label = i18n::tr("tray.menu.empty"), .enabled = false});
    // Short retry window for apps that need a moment to populate after registration.
    // LayoutUpdated from TrayService will also trigger a refresh via onTrayChanged,
    // so this is just a fallback for servers that don't emit it reliably.
    retryRows(0);
  }
  if (rows != m_rows) {
    m_rows = std::move(rows);
    m_menu->updateEntries(menuRows(m_rows));
  }
}

void TrayMenu::retryRows(int attempt) {
  // Delays: 300ms, 900ms, 2000ms — total window ~3s. Kept small on purpose:
  // longer retry loops hammer the server while the user is clicking and that is
  // what wedges Electron's dbusmenu handler.
  constexpr int kDelays[] = {300, 900, 2000};
  if (attempt >= static_cast<int>(std::size(kDelays))) {
    return;
  }
  m_retryTimer.start(std::chrono::milliseconds(kDelays[attempt]), [this, attempt] {
    if (!m_open || m_tray == nullptr) {
      return;
    }
    auto rows = loadRows();
    if (rows.empty()) {
      retryRows(attempt + 1);
      return;
    }
    kLog.debug("tray menu recovered (attempt {}) for id={}", attempt + 1, m_activeItemId);
    m_rows = std::move(rows);
    m_menu->updateEntries(menuRows(m_rows));
  });
}

void TrayMenu::onTrayChanged() {
  if (!m_open || m_tray == nullptr) {
    return;
  }
  if (!activeTrayItem().has_value()) {
    close();
    return;
  }
  refreshRows();

  // Some dbusmenu providers rebuild submenu children only after the submenu is
  // opened. Fresh rows carry the ids that a pick must use.
  std::vector<std::int32_t> open;
  open.reserve(m_submenus.size());
  for (const auto& submenu : m_submenus) {
    open.push_back(submenu.parentId);
  }
  for (const std::int32_t parentId : open) {
    auto rows = m_tray->menuEntriesForParent(m_activeItemId, parentId);
    const auto it = std::ranges::find(m_submenus, parentId, &Submenu::parentId);
    if (it == m_submenus.end() || rows.empty() || rows == it->rows) {
      continue;
    }
    it->rows = std::move(rows);
    auto entries = menuRows(it->rows);
    if (const auto ready = std::exchange(it->waiting, {})) {
      ready(std::move(entries));
    } else {
      m_menu->updateSubmenu(parentId, std::move(entries));
    }
  }
}

void TrayMenu::loadSubmenu(std::int32_t parentId, ContextMenuPopup::SubmenuReady ready) {
  if (m_tray == nullptr) {
    return;
  }
  m_tray->notifyMenuOpened(m_activeItemId, parentId);
  auto rows = m_tray->menuEntriesForParent(m_activeItemId, parentId);
  if (rows.empty()) {
    m_submenus.push_back({.parentId = parentId, .waiting = std::move(ready)});
    return;
  }
  auto entries = menuRows(rows);
  m_submenus.push_back({.parentId = parentId, .rows = std::move(rows)});
  ready(std::move(entries));
}

void TrayMenu::submenuClosed(std::int32_t parentId) {
  std::erase_if(m_submenus, [parentId](const Submenu& submenu) { return submenu.parentId == parentId; });
  notifyClosed(parentId);
}

bool TrayMenu::onPointerEvent(const PointerEvent& event) {
  if (!m_open || m_menu == nullptr) {
    return false;
  }
  const bool consumed = m_menu->onPointerEvent(event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    close();
  }
  return consumed;
}

std::optional<TrayItemInfo> TrayMenu::activeTrayItem() const {
  if (m_tray == nullptr || m_activeItemId.empty()) {
    return std::nullopt;
  }
  const auto allItems = m_tray->items();
  const auto it = std::ranges::find(allItems, m_activeItemId, &TrayItemInfo::id);
  if (it == allItems.end()) {
    return std::nullopt;
  }
  return *it;
}

bool TrayMenu::activeItemPinned() const {
  if (m_config == nullptr) {
    return false;
  }
  const auto item = activeTrayItem();
  if (!item.has_value()) {
    return false;
  }
  const auto resolved = tray::resolvedTrayOptions(*m_config);
  return std::ranges::any_of(resolved.options.pinnedItems, [&](const auto& token) {
    return tray::tokenMatchesItem(token, *item);
  });
}

bool TrayMenu::toggleActiveItemPinned() {
  if (m_config == nullptr) {
    return false;
  }
  const auto item = activeTrayItem();
  if (!item.has_value()) {
    return false;
  }

  std::vector<std::string> pinned = tray::resolvedTrayOptions(*m_config).options.pinnedItems;
  std::erase_if(pinned, [](const std::string& token) {
    return tray::looksGenericStatusItemName(token) || tray::isTransientUniqueIdentifier(token);
  });
  const bool currentlyPinned =
      std::ranges::any_of(pinned, [&](const std::string& token) { return tray::tokenMatchesItem(token, *item); });

  if (currentlyPinned) {
    std::erase_if(pinned, [&](const std::string& token) { return tray::tokenMatchesItem(token, *item); });
    kLog.info(
        "tray pin removed token for id={} itemName='{}' title='{}' sniTitle='{}' icon='{}' process='{}' "
        "bus='{}'",
        item->id, item->itemName, Private{item->title}, Private{item->statusNotifierTitle}, item->iconName, item->processName,
        item->busName
    );
  } else {
    std::string token = tray::preferredPinToken(*item);
    if (token.empty()) {
      kLog.info(
          "tray pin skipped: no stable token for id={} itemName='{}' title='{}' sniTitle='{}' icon='{}' "
          "process='{}' bus='{}' objectPath='{}'",
          item->id, item->itemName, Private{item->title}, Private{item->statusNotifierTitle}, item->iconName, item->processName,
          item->busName, item->objectPath
      );
      return false;
    }
    kLog.info(
        "tray pin added token='{}' for id={} itemName='{}' title='{}' sniTitle='{}' icon='{}' process='{}' "
        "bus='{}'",
        token, item->id, item->itemName, Private{item->title}, Private{item->statusNotifierTitle}, item->iconName, item->processName,
        item->busName
    );
    pinned.push_back(token);
  }

  return m_config->setOverride({"widget", std::string(tray::kCanonicalTrayWidgetName), "pinned"}, pinned);
}
