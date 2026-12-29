#include "shell/bar/widgets/window_menu_widget.h"

#include "shell/bar/widgets/app_menu_rows.h"
#include "shell/bar/widgets/app_menu_source.h"
#include "dbus/appmenu/dbus_menu_client.h"

#include "compositors/andromeda/andromeda_runtime.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/panel/panel_manager.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/surface.h"
#include "xdg-shell-client-protocol.h"
#include "tokens/bar.h"
#include "tokens/button.h"
#include "tokens/menu.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <linux/input-event-codes.h>
#include <utility>
#include <vector>

namespace {
  // Board A1: items 24 high with 8 side padding and the bar's cell radius; the app name ellipsizes at 200. Board A2:
  // menus 220 wide.
  constexpr int kItemHeight = 24;
  constexpr int kItemPad = 8;
  constexpr int kNameMax = 200;
  constexpr int kMenuWidth = 220;
  // Half the 160 center-island rest pill plus a gap.
  constexpr int kCenterReserve = 96;
  constexpr std::int32_t kOverflow = -2;

  enum Action : std::int32_t {
    Minimize = 1,
    Zoom,
    Fullscreen,
    Close,
    Quit,
    // Workspace rows use kWorkspaceBase + index.
    kWorkspaceBase = 100,
  };
} // namespace

WindowMenuWidget::WindowMenuWidget(
    wl_output* output, ConfigService& config, CompositorPlatform& platform, RenderContext& renderContext,
    std::string barPosition, SessionBus* bus, AppMenuRegistrar* registrar, std::optional<Options> island
)
    : ActiveWindowWidget(config, platform, island.value_or(Options{})), m_output(output), m_config(config),
      m_platform(platform), m_renderContext(renderContext), m_barPosition(std::move(barPosition)), m_bus(bus),
      m_registrar(registrar), m_island(island.has_value()) {}

WindowMenuWidget::~WindowMenuWidget() {
  cancelPendingOpen();
  // The popup closes in its destructor; its dismiss callback must not reach a bar that is being torn down.
  if (m_menu != nullptr) {
    m_menu->setOnDismissed({});
  }
}

void WindowMenuWidget::cancelPendingOpen() {
  m_pending.cancel();
  if (!m_pendingOpen.has_value()) {
    return;
  }
  const auto pending = std::exchange(m_pendingOpen, std::nullopt);
  if (const auto source = pending->source.lock()) {
    source->closed(pending->topId);
  }
}

void WindowMenuWidget::attachToBar(Surface& surface, bool task) {
  setBarSurface(surface);
  m_attached = true;
  m_task = task;
}

Surface* WindowMenuWidget::menuParent() const {
  return m_barSurface != nullptr ? m_barSurface : m_platform.wayland().pointerSurface();
}

bool WindowMenuWidget::holdsAnchor() const {
  return attached() && m_menu && m_menu->isOpen() && !m_platform.focusedCompositorWindowId();
}

bool WindowMenuWidget::bindingIsCurrent(bool allowGrab) const {
  const auto focus = m_platform.focusedCompositorWindowId();
  if (m_menuKey.empty() || (focus ? *focus != m_windowId : !allowGrab)) {
    return false;
  }
  const auto window = m_platform.menuWindow(m_windowId);
  if (!window || (window->minimizeState && window->minimizeState->minimized)) {
    return false;
  }
  const auto address = windowAppMenuAddress(window, m_registrar, AppMenuMatch::ExactWindow);
  return appMenuKey(address, m_bus != nullptr) == m_menuKey;
}

bool WindowMenuWidget::toggleAppMenu(bool keyboard) {
  if (root() == nullptr || !root()->visible()) {
    return false;
  }
  if (m_menu != nullptr && m_menu->isOpen()) {
    m_menu->close();
    return true;
  }
  if (!bindingIsCurrent(false)) {
    requestUpdate();
    return false;
  }
  // The arrow and the island hold one menu with everything in it; the macOS bar has the app's name before its menus.
  const auto menus = std::ranges::find_if(m_items, [this](const Item& item) {
    return attached() || (!item.hidden && (item.menuId >= 0 || item.menuId == kOverflow));
  });
  if (menus == m_items.end()) {
    return false;
  }
  m_keyboardOpen = keyboard;
  openMenu(static_cast<std::size_t>(menus - m_items.begin()));
  m_keyboardOpen = false;
  return m_menu != nullptr && m_menu->isOpen();
}

void WindowMenuWidget::create() {
  if (attached()) {
    m_items.clear();
    m_itemsDirty = true;
    auto area = ui::inputArea({
        .acceptedButtons = InputArea::buttonMask({BTN_LEFT}),
        .onEnter = [this](const InputArea::PointerData&) {
          m_items.front().hovered = true;
          syncFills();
        },
        .onLeave = [this] {
          m_items.front().hovered = false;
          syncFills();
        },
        .onPress = [this](const InputArea::PointerData& data) {
          if (data.pressed && data.button == BTN_LEFT) {
            (void)toggleAppMenu(false);
          }
        },
    });
    m_items.push_back({.area = area.get(), .menuId = kOverflow});
    area->addChild(ui::box({.out = &m_items.front().fill, .fill = colorSpecFromRole(ColorRole::Fill1), .visible = false}));
    if (m_task) {
      area->addChild(ui::box({.out = &m_divider, .fill = colorSpecFromRole(ColorRole::Stroke)}));
      m_divider->setHitTestVisible(false);
    }
    area->addChild(ui::glyph({
        .out = &m_arrow,
        .glyph = m_barPosition == "bottom" ? "chevron-up" : "chevron-down",
        .glyphSize = Tokens::componentBarIcon * m_contentScale,
    }));
    area->setVisible(false);
    area->setParticipatesInLayout(false);
    setRoot(std::move(area));
    return;
  }
  if (!m_island) {
    setRoot(ui::inputArea({}));
    return;
  }
  ActiveWindowWidget::create();
  addMenuChevron();
  auto* area = static_cast<InputArea*>(root());
  area->setOnPress([this](const InputArea::PointerData& data) {
    if (data.pressed && data.button == BTN_LEFT) {
      openMenu(0);
    }
  });
  m_items.push_back({.area = area});
}

bool WindowMenuWidget::readMenus(
    std::string_view windowId, std::string& key, std::shared_ptr<AppMenuRows>& rows, bool waiting,
    std::function<void()> onLoaded
) const {
  const auto address = windowAppMenuAddress(m_platform.menuWindow(windowId), m_registrar, AppMenuMatch::ExactWindow);
  // The compositor holds these menus and answers at once: they are read when the user asks for them.
  if (!waiting && address.has_value() && address->kind == WindowAppMenu::Kind::Dsk) {
    return false;
  }
  std::string next = appMenuKey(address, m_bus != nullptr);
  const bool unanswered = rows != nullptr && !rows->loaded();
  if (next != key || (unanswered && address->kind == WindowAppMenu::Kind::Dsk)) {
    key = std::move(next);
    rows = key.empty() ? nullptr
                       : std::make_shared<AppMenuRows>(
                             ::openAppMenu(*address, m_platform, m_bus, std::move(onLoaded), DbusMenuClient::Depth::Children)
                         );
  } else if (unanswered) {
    rows->source().retryLoad();
  }
  return rows != nullptr && rows->loaded();
}

const DbusMenuNode* WindowMenuWidget::appMenuRoot() const {
  return m_appMenu != nullptr && m_appMenu->loaded() ? &m_appMenu->root() : nullptr;
}

// Items: the bold app name, then the app's own menus, or the Window menu when it exports none (board A1, A3).
void WindowMenuWidget::rebuildItems() {
  Node* rootNode = root();
  if (rootNode == nullptr) {
    return;
  }
  if (m_menu != nullptr && m_menu->isOpen()) {
    m_menu->close();
  }
  if (m_island || attached()) {
    const auto* menuRoot = appMenuRoot();
    const bool hasMenus = menuRoot != nullptr && std::ranges::any_of(menuRoot->children, [](const auto& top) {
      return top.visible && !top.separator && !top.label.empty();
    });
    if (attached()) {
      const bool show = hasMenus && !m_windowId.empty();
      rootNode->setVisible(show);
      rootNode->setParticipatesInLayout(show);
      const auto name = (m_appName.empty() ? std::string{} : m_appName + " · ") + i18n::tr("launcher.providers.menu.title");
      m_items.front().area->setTooltipProvider([this, name]() -> TooltipContent {
        return m_openItem == 0 ? TooltipContent{} : TooltipContent{name};
      });
      rootNode->setAccessible({.role = AccessibleRole::Button, .name = name, .expandable = true, .actionName = "press"});
    } else {
      m_items.front().menuId = hasMenus ? kOverflow : -1;
    }
    m_itemsDirty = false;
    return;
  }
  while (!rootNode->children().empty()) {
    (void)rootNode->removeChild(rootNode->children().back().get());
  }
  std::vector<std::pair<std::string, std::int32_t>> labels{{m_appName, -1}};
  if (const DbusMenuNode* menuRoot = appMenuRoot(); menuRoot != nullptr) {
    for (std::size_t i = 0; i < menuRoot->children.size(); ++i) {
      const DbusMenuNode& top = menuRoot->children[i];
      if (top.visible && !top.separator && !top.label.empty()) {
        labels.emplace_back(top.label, static_cast<std::int32_t>(i));
      }
    }
  }
  if (labels.size() == 1) {
    labels.emplace_back(i18n::tr("bar.window-menu.window"), -1);
  } else {
    // Shown by doLayout only when the menus do not fit (board A4).
    labels.emplace_back("»", kOverflow);
  }
  m_items.assign(labels.size(), Item{});
  for (std::size_t i = 0; i < labels.size(); ++i) {
    Item& item = m_items[i];
    item.menuId = labels[i].second;
    auto area = ui::inputArea({
        .out = &item.area,
        .acceptedButtons = InputArea::buttonMask({BTN_LEFT}),
        .participatesInLayout = false,
        .onEnter =
            [this, i](const InputArea::PointerData&) {
              m_items[i].hovered = true;
              // An open menu follows the pointer to the next item, as on macOS.
              if (m_openItem < m_items.size() && m_openItem != i) {
                openMenu(i);
              }
              syncFills();
            },
        .onLeave =
            [this, i] {
              m_items[i].hovered = false;
              syncFills();
            },
        .onPress =
            [this, i](const InputArea::PointerData& data) {
              if (data.pressed && data.button == BTN_LEFT) {
                openMenu(i);
              }
            },
    });
    area->addChild(ui::box({.out = &item.fill, .visible = false}));
    area->addChild(ui::label({
        .out = &item.label,
        .text = labels[i].first,
        .fontSize = Style::fontSizeBody * m_contentScale,
        .fontWeight = i == 0 ? FontWeight::Bold : FontWeight::Normal,
        .color = colorSpecFromRole(ColorRole::Label1),
        .maxWidth = kNameMax * m_contentScale,
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
    rootNode->addChild(std::move(area));
  }
  m_itemsDirty = false;
}

void WindowMenuWidget::doUpdate(Renderer& renderer) {
  const auto current = m_platform.activeToplevel();
  std::string appId = current.has_value() ? current->appId : std::string{};
  const auto windowId = m_platform.focusedCompositorWindowId().value_or("");
  const bool open = m_menu != nullptr && m_menu->isOpen();
  // A popup keyboard grab clears activation, but not the original window's exact menu binding.
  if (holdsAnchor() && bindingIsCurrent(true)) {
    return;
  }
  if (!attached() && open && (windowId.empty() || appId.empty())
      && m_platform.extHandleForCompositorWindowId(m_windowId) != nullptr) {
    return;
  }
  if (m_island) {
    ActiveWindowWidget::doUpdate(renderer);
  }
  const auto address = attached()
      ? windowAppMenuAddress(m_platform.menuWindow(windowId), m_registrar, AppMenuMatch::ExactWindow)
      : focusedAppMenuAddress(m_platform, m_registrar);
  std::string menuKey = appMenuKey(address, m_bus != nullptr);
  const bool appChanged = appId != m_appId || (m_appName.empty() && !attached());
  const bool windowChanged = windowId != m_windowId;
  const bool menuChanged = menuKey != m_menuKey;
  if (appChanged || windowChanged || menuChanged) {
    // An open or pending menu belongs to the window it was opened for: it never acts on the next one. Both end
    // before the client is replaced so the app is told the menu closed.
    if (m_menu != nullptr && m_menu->isOpen()) {
      m_menu->close();
    }
    cancelPendingOpen();
    m_openItem = static_cast<std::size_t>(-1);
    m_windowId = windowId;
  }
  if (appChanged) {
    m_appId = std::move(appId);
    const auto entry = app_identity::findDesktopEntry(m_appId, windowDesktopEntries());
    m_appName = entry.has_value() && !entry->name.empty() ? entry->name : m_appId;
    m_itemsDirty = true;
  }
  if (menuChanged || (attached() && windowChanged)) {
    m_menuKey = std::move(menuKey);
    // The menus load async: the name and Window show at once, the menus replace Window when they arrive.
    const auto onChanged = [this] {
      m_itemsDirty = true;
      requestUpdate();
    };
    m_appMenu = m_menuKey.empty()
        ? nullptr
        : ::openAppMenu(*address, m_platform, m_bus, onChanged, DbusMenuClient::Depth::Children);
    m_itemsDirty = true;
  }
  // A reload while a menu is open or being prepared (AboutToShow, org.gtk.Menus Changed) waits for it: a rebuild
  // closes the popup and renumbers the items the open names.
  if (!m_itemsDirty || m_openItem < m_items.size() || m_pendingOpen.has_value()) {
    return;
  }
  rebuildItems();
  if (m_island || attached()) {
    return;
  }
  if (auto* node = root(); node != nullptr) {
    node->setVisible(!m_appId.empty());
  }
  // The name changes the width: measure now so the bar lays out with it.
  doLayout(renderer, 0.0F, 0.0F);
}

void WindowMenuWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  if (attached()) {
    m_islandHeight = containerHeight;
    const float h = (m_task ? Tokens::sizeControlL : Tokens::sizeControlS) * m_contentScale;
    const float w = (m_task ? Tokens::componentMenuItem : Tokens::sizeControlS) * m_contentScale;
    const float r = (m_task ? Tokens::componentButtonRadius : Tokens::radiusR12) * m_contentScale;
    if (m_divider) {
      const float line = Tokens::sizeSymbol * m_contentScale;
      m_divider->setSize(Style::borderWidth * m_contentScale, line);
      m_divider->setPosition(0.0F, (h - line) * 0.5F);
    }
    root()->setFrameSize(w, h);
    m_items.front().fill->setSize(w, h);
    m_items.front().fill->setRadius(r);
    m_arrow->measure(renderer);
    m_arrow->setPosition(std::round((w - m_arrow->width()) * 0.5F), std::round((h - m_arrow->height()) * 0.5F));
    m_arrow->setColor(m_openItem == 0 ? colorSpecFromRole(ColorRole::Accent)
                                     : widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
    return;
  }
  if (m_island) {
    if (m_menu != nullptr && m_menu->isOpen() && !m_platform.activeToplevel()) {
      return;
    }
    m_islandHeight = containerHeight;
    setWidthLimit(m_menuSpace);
    ActiveWindowWidget::doLayout(renderer, containerWidth, containerHeight);
    return;
  }
  const float s = m_contentScale;
  if (containerWidth > 0.0F) {
    m_barWidth = containerWidth;
  }
  std::vector<float> widths(m_items.size(), 0.0F);
  float total = 0.0F;
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    Item& item = m_items[i];
    if (item.area == nullptr || item.label == nullptr) {
      continue;
    }
    item.label->measure(renderer);
    widths[i] = std::round(item.label->width() + 2 * kItemPad * s);
    if (item.menuId != kOverflow) {
      total += widths[i];
    }
  }
  // The menus end before the next bar section, or before the bar's centre when the bar does not say; the rest go
  // into ».
  const bool hasOverflow = !m_items.empty() && m_items.back().menuId == kOverflow;
  const float budget = m_menuSpace > 0.0F ? m_menuSpace : m_barWidth * 0.5F - kCenterReserve * s;
  const bool overflow = hasOverflow && (m_barWidth > 0.0F || m_menuSpace > 0.0F) && total > budget;
  const float limit = overflow ? budget - widths.back() : std::numeric_limits<float>::max();
  float used = 0.0F;
  bool hiding = false;
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    Item& item = m_items[i];
    if (item.menuId == kOverflow) {
      item.hidden = !overflow;
    } else {
      hiding = hiding || (i > 0 && used + widths[i] > limit);
      item.hidden = hiding;
      used += item.hidden ? 0.0F : widths[i];
    }
    if (item.area != nullptr) {
      item.area->setVisible(!item.hidden);
    }
  }
  float x = 0.0F;
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    Item& item = m_items[i];
    if (item.area == nullptr || item.label == nullptr || item.hidden) {
      continue;
    }
    const float w = widths[i];
    const float h = kItemHeight * s;
    item.area->setPosition(x, 0.0F);
    item.area->setFrameSize(w, h);
    item.fill->setSize(w, h);
    item.fill->setRadius(resolvedBarCapsuleRadius(w, h));
    item.label->setPosition(kItemPad * s, std::round((h - item.label->height()) * 0.5F));
    x += w;
  }
  if (auto* node = root(); node != nullptr) {
    node->setSize(x, kItemHeight * s);
  }
}

void WindowMenuWidget::syncFills() {
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    Item& item = m_items[i];
    if (item.fill == nullptr) {
      continue;
    }
    const bool open = m_openItem == i && m_menu != nullptr && m_menu->isOpen();
    if (attached() && root()->accessible() && root()->accessible()->expanded != open) {
      root()->accessibleState().expanded = open;
    }
    item.fill->setVisible(open || item.hovered);
    item.fill->setFill(colorSpecFromRole(open ? ColorRole::Fill2 : ColorRole::Fill1));
  }
  requestRedraw();
}

bool WindowMenuWidget::onPointerEvent(const PointerEvent& event) {
  // Bar widgets see a press before the item under it does: a press on an item starts its own open after this.
  if (m_pendingOpen.has_value() && event.type == PointerEvent::Type::Button && event.pressed) {
    cancelPendingOpen();
    requestUpdate();
  }
  if (m_menu == nullptr || !m_menu->isOpen()) {
    return false;
  }
  const bool consumed = m_menu->onPointerEvent(event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    m_menu->close();
    return true;
  }
  return consumed;
}

void WindowMenuWidget::openMenu(std::size_t item) {
  cancelPendingOpen();
  if (m_appMenu != nullptr && !m_appMenu->loaded()) {
    m_appMenu->retryLoad();
  }
  if (item >= m_items.size()) {
    return;
  }
  // Reopening fires the dismissed callback: it must belong to the menu that closes, not to the next one. A menu that
  // replaces an open one swaps at once (macOS menu tracking); only the first one grows.
  m_switchingMenu = m_menu != nullptr && m_menu->isOpen();
  if (m_switchingMenu) {
    m_menu->close();
  }
  // Bar surfaces sit in the panel focus-grab whitelist, so a press here never clears the grab: the menu closes an
  // open panel (the logo's power menu, the control center) itself, as the dock does.
  if (PanelManager::instance().isOpen()) {
    PanelManager::instance().closePanel();
  }
  if (m_items[item].menuId >= 0 || m_items[item].menuId == kOverflow) {
    openAppMenu(item);
    return;
  }
  const std::size_t index = item;
  const Item& menuItem = m_items[index];
  auto* layerSurface = m_platform.layerSurfaceFor(WaylandSurface::wlOf(menuParent()));
  const auto windowId = m_platform.focusedCompositorWindowId();
  if (layerSurface == nullptr || menuItem.area == nullptr || !windowId.has_value()) {
    return;
  }
  m_windowId = *windowId;

  // Shortcuts are the default compositor bindings (examples/config.toml); Quit is the app's own Ctrl+Q.
  ContextMenuControlEntry moveTo{.label = i18n::tr("bar.window-menu.move-to"), .hasSubmenu = true};
  const auto workspaces = m_platform.workspaces(m_output);
  for (std::size_t i = 0; i < workspaces.size(); ++i) {
    const auto& ws = workspaces[i];
    moveTo.children.push_back({
        .id = kWorkspaceBase + static_cast<std::int32_t>(i),
        .label = ws.name.empty() || ws.name == std::to_string(i + 1)
                     ? i18n::tr("bar.window-menu.workspace", "index", std::to_string(i + 1))
                     : ws.name,
        .checkmark = true,
        .toggleState = ws.active ? 1 : 0,
    });
  }
  std::vector<ContextMenuControlEntry> entries{
      {.id = Minimize, .label = i18n::tr("bar.window-menu.minimize")},
      {.id = Zoom, .label = i18n::tr("bar.window-menu.zoom"), .shortcut = "Super+Ctrl+F"},
      {.id = Fullscreen, .label = i18n::tr("bar.window-menu.fullscreen"), .shortcut = "Super+F"},
      {.separator = true},
      std::move(moveTo),
      {.separator = true},
      {.id = Close, .label = i18n::tr("bar.window-menu.close"), .shortcut = "Super+Q"},
      {.id = Quit, .label = i18n::tr("bar.window-menu.quit", "app", m_appName), .shortcut = "Ctrl+Q"},
  };

  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(m_platform.wayland(), m_renderContext);
  }
  m_menu->setShadowConfig(shadowSettings(m_config.config()));
  m_menu->setSubmenuLoader({}, {});
  m_menu->setOnDismissed([this] {
    m_openItem = static_cast<std::size_t>(-1);
    syncFills();
    requestUpdate();
  });
  m_menu->setOnActivate([this, workspaces, windowId = m_windowId, appId = m_appId](const ContextMenuControlEntry& entry) {
    auto& runtime = m_platform.andromedaRuntime();
    // The bar takes keyboard focus while the menu is open, so each action names its window.
    const auto onWindow = [&](std::string_view action) {
      (void)runtime.requestAction("window-focus:" + windowId);
      (void)runtime.requestAction(action);
    };
    switch (entry.id) {
    case Minimize:
      (void)runtime.requestAction("window-minimize:" + windowId);
      return;
    case Zoom:
      onWindow("window-toggle-maximize");
      return;
    case Fullscreen:
      onWindow("window-toggle-fullscreen");
      return;
    case Close:
      (void)runtime.requestAction("window-close:" + windowId);
      return;
    case Quit:
      for (const auto& window : m_platform.enrichedWindowsForApp(StringUtils::toLower(appId), {}, nullptr)) {
        m_platform.closeToplevelInfo(window);
      }
      return;
    default:
      break;
    }
    const auto ws = static_cast<std::size_t>(entry.id - kWorkspaceBase);
    if (entry.id >= kWorkspaceBase && ws < workspaces.size()) {
      // The window moves; the user stays on this workspace (macOS Move to).
      onWindow("window-move-to-workspace-silent:" + std::to_string(ws + 1));
    }
  });

  (void)openPopup(index, std::move(entries));
}

void WindowMenuWidget::openAppMenu(std::size_t item) {
  const auto* menuRoot = appMenuRoot();
  if (menuRoot == nullptr || m_platform.layerSurfaceFor(WaylandSurface::wlOf(menuParent())) == nullptr) {
    return;
  }
  const auto id = m_items[item].menuId;
  if (id == kOverflow) {
    std::vector<ContextMenuControlEntry> entries;
    if (attached() && !m_appName.empty()) {
      entries.push_back({.label = m_appName, .enabled = false, .header = true});
    }
    for (std::size_t i = 0; i < menuRoot->children.size(); ++i) {
      const auto& top = menuRoot->children[i];
      if (top.visible && !top.separator && !top.label.empty()
          && (m_island || attached() || std::ranges::any_of(m_items, [i](const Item& row) {
                return row.hidden && row.menuId == static_cast<std::int32_t>(i);
              }))) {
        entries.push_back(appMenuRow(top));
      }
    }
    showAppMenu(item, std::move(entries), std::nullopt);
    return;
  }
  if (id < 0 || static_cast<std::size_t>(id) >= menuRoot->children.size()) {
    return;
  }
  const auto& top = menuRoot->children[static_cast<std::size_t>(id)];
  const std::weak_ptr<AppMenuSource> source = m_appMenu;
  const auto ticket = m_pending.begin();
  m_pendingOpen = PendingOpen{.source = source, .topId = top.id};
  m_appMenu->prepare(top, [this, source, ticket, item, topId = top.id](const DbusMenuNode& node) {
    if (source.expired() || !m_pending.current(ticket)) {
      return;
    }
    m_pendingOpen.reset();
    showAppMenu(item, appMenuRow(node).children, topId);
  });
}

void WindowMenuWidget::showAppMenu(
    std::size_t item, std::vector<ContextMenuControlEntry> entries, std::optional<std::int32_t> topId
) {
  if (entries.empty()) {
    if (topId) {
      m_appMenu->closed(*topId);
    }
    requestUpdate();
    return;
  }
  if (m_menu == nullptr) {
    m_menu = std::make_unique<ContextMenuPopup>(m_platform.wayland(), m_renderContext);
  }
  m_menu->setShadowConfig(shadowSettings(m_config.config()));
  const std::weak_ptr<AppMenuSource> source = m_appMenu;
  if (m_appMenu->fillsOnOpen()) {
    m_menu->setSubmenuLoader(
        [source](std::int32_t id, ContextMenuPopup::SubmenuReady ready) {
          if (const auto client = source.lock()) {
            client->prepare(DbusMenuNode{.id = id}, [ready](const DbusMenuNode& node) {
              ready(appMenuRow(node).children);
            });
          }
        },
        [source](std::int32_t id) {
          if (const auto client = source.lock()) {
            client->closed(id);
          }
        }
    );
  } else {
    m_menu->setSubmenuLoader({}, {});
  }
  const auto closedSent = std::make_shared<bool>(false);
  m_menu->setOnDismissed([this, topId, source, closedSent] {
    if (const auto client = source.lock(); client != nullptr && topId) {
      client->closed(*topId);
      *closedSent = true;
    }
    m_openItem = static_cast<std::size_t>(-1);
    syncFills();
    requestUpdate();
  });
  m_menu->setOnActivate([this, source](const ContextMenuControlEntry& entry) {
    if (const auto client = source.lock(); client && (!attached() || (client == m_appMenu && bindingIsCurrent(true)))) {
      client->activate(entry.id);
    }
  });
  // A popup that never opens has nothing to dismiss: the app still hears that its menu closed, once.
  if (!openPopup(item, std::move(entries)) && topId && !*closedSent) {
    m_appMenu->closed(*topId);
  }
}

bool WindowMenuWidget::openPopup(std::size_t index, std::vector<ContextMenuControlEntry> entries) {
  const Item& menuItem = m_items[index];
  Surface* parent = menuParent();
  if (m_platform.layerSurfaceFor(WaylandSurface::wlOf(parent)) == nullptr || menuItem.area == nullptr) {
    return false;
  }
  float absX = 0.0F;
  float absY = 0.0F;
  Node::absolutePosition(menuItem.area, absX, absY);
  const bool bottom = m_barPosition == "bottom";
  const float height = std::max(menuItem.area->height(), m_islandHeight);
  absY -= (height - menuItem.area->height()) * 0.5F;
  const float spacing = m_task ? Tokens::spaceP12 : (m_island || attached()) ? Tokens::spaceChromeGap : Style::spaceXs;
  const auto gap = static_cast<std::int32_t>(std::lround(spacing * m_contentScale));
  // Set before open(): its first roundtrip can deliver the press's release, whose hover refresh must see this item
  // as the open one, or onEnter reopens the menu and destroys the popup being created.
  m_openItem = index;
  if (attached()) {
    menuItem.area->requestTooltipRefresh();
  }
  auto initial = static_cast<std::size_t>(-1);
  if (m_keyboardOpen) {
    const auto first = std::ranges::find_if(entries, [](const auto& row) {
      return row.enabled && !row.separator && !row.header;
    });
    if (first != entries.end()) {
      initial = static_cast<std::size_t>(first - entries.begin());
    }
  }
  m_menu->open(ContextMenuPopupRequest{
      .entries = std::move(entries),
      .minMenuWidth = ((m_island || attached()) ? Tokens::componentMenuMinWidth : kMenuWidth) * m_contentScale,
      .maxMenuWidth = Tokens::componentMenuMaxWidth * m_contentScale,
      .contentScale = m_contentScale,
      .maxVisible = 32,
      .initialHighlight = initial,
      .anchor =
          PopupAnchorRect{
              .x = static_cast<std::int32_t>(std::lround(absX)),
              .y = static_cast<std::int32_t>(std::lround(absY)),
              .width = static_cast<std::int32_t>(std::lround(menuItem.area->width())),
              .height = static_cast<std::int32_t>(std::lround(height)),
          },
      .parent = PopupParent{.surface = parent, .output = m_platform.wayland().outputId(m_output)},
      // macOS menus drop from the item's leading edge.
      .placement =
          ContextMenuPopupPlacement{
              .anchor = attached() ? (bottom ? PopupAnchor::Top : PopupAnchor::Bottom)
                                   : (bottom ? PopupAnchor::TopLeft : PopupAnchor::BottomLeft),
              .gravity = attached() ? (bottom ? PopupGravity::Top : PopupGravity::Bottom)
                                    : (bottom ? PopupGravity::TopRight : PopupGravity::BottomRight),
              .offsetY = bottom ? -gap : gap,
              .chromeAttachment =
                  popup_chrome::Attachment{
                      .horizontal = attached() ? popup_chrome::HorizontalAttachment::Center
                                               : popup_chrome::HorizontalAttachment::Left,
                      .vertical = bottom ? popup_chrome::VerticalAttachment::Bottom : popup_chrome::VerticalAttachment::Top,
                  },
          },
      .grow = !m_switchingMenu,
  });
  if (!m_menu->isOpen()) {
    m_openItem = static_cast<std::size_t>(-1);
    return false;
  }
  if (attached()) {
    syncFills();
    requestUpdate();
    return true;
  }
  if (m_island) {
    return true;
  }
  m_menu->setOnNavigate([this](int delta) {
    if (m_openItem >= m_items.size()) {
      return;
    }
    const std::size_t count = m_items.size();
    std::size_t next = m_openItem;
    for (std::size_t step = 0; step < count; ++step) {
      next = delta > 0 ? (next + 1) % count : (next + count - 1) % count;
      if (!m_items[next].hidden) {
        openMenu(next);
        return;
      }
    }
  });
  syncFills();
  return true;
}
