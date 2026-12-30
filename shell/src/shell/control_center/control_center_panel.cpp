#include "shell/control_center/control_center_panel.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "dbus/mpris/mpris_service.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/calendar/calendar_page.h"
#include "shell/control_center/sheet/power_menu_page.h"
#include "shell/control_center/sheet/quick_page.h"
#include "shell/control_center/sheet/weather_page.h"
#include "shell/panel/panel_button_style.h"
#include "render/animation/motion_service.h"
#include "shell/panel/panel_manager.h"
#include "shell/panel/panel_settings.h"
#include "system/dependency_service.h"
#include "system/easyeffects_service.h"
#include "system/screen_time_service.h"
#include "system/weather_settings.h"
#include "ui/builders.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/controls/scroll_view.h"
#include "ui/scroll_into_view.h"
#include "ui/split_pane_focus.h"
#include "ui/style.h"
#include "tokens/sheet.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <wayland-client-protocol.h>

using namespace control_center;


namespace {

  constexpr auto kMprisRefreshMinInterval = std::chrono::milliseconds(750);
  // Leaves the first frame of a page alone before the likely next pages are built.
  constexpr auto kPageBuildSettle = std::chrono::milliseconds(250);
  // Full-height cards need room for rounded-rect AA before the tab viewport clips them.
  constexpr float kTabViewportClipInset = 1.0F;
  // The quick sheet: 360 px of cards plus the panel padding on both sides.
  TOKENS_LIVE(kQuickSheetWidth, Tokens::componentSheetWidth);

  float tabContentHeight(float viewportHeight) {
    return std::max(1.0F, std::floor(viewportHeight - kTabViewportClipInset));
  }

} // namespace

ControlCenterPanel::ControlCenterPanel(const ControlCenterServices& services) : m_services(services) {
  m_config = services.config;
  m_mpris = services.mpris;
  m_notificationManager = services.notifications;
  m_dependencies = services.dependencies;
  m_tabContainers.fill(nullptr);
  m_tabHeaderActions.fill(nullptr);
}

SheetPage& ControlCenterPanel::pageFor(TabId tab) {
  auto& page = m_tabs[tabIndex(tab)];
  if (page == nullptr) {
    page = makePage(tab);
    page->setContentScale(contentScale());
    page->setPanelCardOpacity(panelCardOpacity());
  }
  return *page;
}

std::unique_ptr<SheetPage> ControlCenterPanel::makePage(TabId tab) {
  const ControlCenterServices& services = m_services;
  // A page opened straight from a bar icon closes on back (Esc), as a macOS / Windows flyout; one reached from the
  // quick sheet goes back to it.
  const auto back = [this] {
    if (m_openedOnDetail) {
      PanelManager::instance().close();
      return;
    }
    selectTab(TabId::Quick, /*animated=*/true);
    PanelManager::instance().refresh();
  };
  const auto detail = [&back](auto page) -> std::unique_ptr<SheetPage> {
    page->setOnBack(back);
    return page;
  };
  const auto openFromWifi = [this](TabId target) {
    return [this, target] {
      selectTab(target, /*animated=*/true);
      PanelManager::instance().refresh();
    };
  };
  const auto backToWifi = [this] {
    selectTab(TabId::DetailWifi, /*animated=*/true);
    PanelManager::instance().refresh();
  };
  switch (tab) {
  case TabId::Quick:
    return std::make_unique<QuickPage>(services, [this](std::string_view tabKey) {
      selectTab(tabFromContext(tabKey), /*animated=*/true);
      PanelManager::instance().refresh();
    });
  case TabId::Weather:
    return std::make_unique<WeatherPage>(services.weather, services.config);
  case TabId::Session:
    return std::make_unique<PowerMenuPage>(services);
  case TabId::Calendar:
    return std::make_unique<CalendarPage>(services.config, services.calendar, services.weather, services.platform);
  case TabId::DetailWifi:
    return detail(std::make_unique<control_center::WifiDetailPage>(
        services.network, services.hotspot, openFromWifi(TabId::DetailWifiNetwork),
        openFromWifi(TabId::DetailWifiShare), openFromWifi(TabId::DetailHotspot),
        openFromWifi(TabId::DetailWifiOther), [this](const AccessPointInfo& ap) {
          static_cast<control_center::WifiSignInDetailPage&>(pageFor(TabId::DetailWifiSignIn)).open(ap);
          selectTab(TabId::DetailWifiSignIn, /*animated=*/true);
          PanelManager::instance().refresh();
        },
        openFromWifi(TabId::DetailWifiScan)));
  case TabId::DetailWifiNetwork: {
    auto page = std::make_unique<control_center::WifiNetworkDetailPage>(
        services.network, services.clipboard, services.showToast, backToWifi, [this] {
          selectTab(TabId::DetailWifiShare, /*animated=*/true);
          PanelManager::instance().refresh();
        });
    page->setOnBack(backToWifi);
    return page;
  }
  case TabId::DetailWifiOther: {
    auto page = std::make_unique<control_center::WifiOtherDetailPage>(services.network, backToWifi);
    page->setOnBack(backToWifi);
    return page;
  }
  case TabId::DetailWifiSignIn: {
    auto page = std::make_unique<control_center::WifiSignInDetailPage>(services.network, backToWifi);
    page->setOnBack(backToWifi);
    return page;
  }
  case TabId::DetailWifiScan: {
    auto page = std::make_unique<control_center::WifiScanDetailPage>(
        services.network, backToWifi,
        [this](const AccessPointInfo& ap, const network_sign_in::EnterpriseSignIn::Prefill& prefill) {
          static_cast<control_center::WifiSignInDetailPage&>(pageFor(TabId::DetailWifiSignIn)).open(ap, prefill);
          selectTab(TabId::DetailWifiSignIn, /*animated=*/true);
          PanelManager::instance().refresh();
        });
    page->setOnBack(backToWifi);
    return page;
  }
  case TabId::DetailWifiShare: {
    auto page =
        std::make_unique<control_center::WifiSharePage>(services.network, services.clipboard, services.showToast);
    page->setOnBack([this] {
      selectTab(m_shareBack, /*animated=*/true);
      PanelManager::instance().refresh();
    });
    return page;
  }
  case TabId::DetailHotspot: {
    auto page = std::make_unique<control_center::HotspotDetailPage>(
        services.hotspot, services.network, services.clipboard, services.showToast);
    page->setOnBack([this] {
      selectTab(m_hotspotBack, /*animated=*/true);
      PanelManager::instance().refresh();
    });
    return page;
  }
  case TabId::DetailBluetooth:
    return detail(std::make_unique<control_center::BluetoothDetailPage>(services.bluetooth, services.bluetoothAgent));
  case TabId::DetailSound:
    return detail(std::make_unique<control_center::SoundDetailPage>(services.audio, services.easyEffects));
  case TabId::DetailPower:
    return detail(std::make_unique<control_center::PowerDetailPage>(services.powerProfiles, services.upower));
  case TabId::DetailSearch:
    return detail(
        std::make_unique<control_center::SearchDetailPage>(services.network, [this](std::string_view key) {
          selectTab(tabFromContext(key), /*animated=*/true);
          PanelManager::instance().refresh();
        })
    );
  case TabId::DetailFocus:
    return detail(std::make_unique<control_center::FocusDetailPage>(services.notifications));
  case TabId::DetailPhone:
    return detail(std::make_unique<control_center::PhoneDetailPage>(services.link, services.notifications));
  case TabId::DetailDisplay:
    return detail(
        std::make_unique<control_center::DisplayDetailPage>(services.brightness, services.shortcutServices())
    );
  case TabId::DetailSystem:
    return detail(std::make_unique<control_center::SystemDetailPage>(services.sysmon, services.ipc));
  case TabId::DetailScreenTime:
    return detail(std::make_unique<control_center::ScreenTimeDetailPage>(services.screenTime));
  case TabId::DetailMedia:
    return detail(std::make_unique<control_center::MediaDetailPage>(
        services.mpris, services.httpClient, services.platform
    ));
  case TabId::DetailNightLight:
    return detail(
        std::make_unique<control_center::NightLightDetailPage>(services.config, services.shortcutServices())
    );
  case TabId::DetailVpn:
    return detail(std::make_unique<control_center::VpnDetailPage>(services.network, services.config));
  case TabId::DetailCaffeine:
    return detail(std::make_unique<control_center::CaffeineDetailPage>(services.idleInhibitor));
  case TabId::Count:
    break;
  }
  std::unreachable();
}

float ControlCenterPanel::preferredWidth() const {
  return (kQuickSheetWidth + (padsContent() ? Style::panelPadding * 2.0F : 0.0F)) * m_contentScale;
}

bool ControlCenterPanel::fitsContentHeight() const noexcept { return true; }

float ControlCenterPanel::preferredHeight() const {
  // The sheet is the slot a detail page may grow into: the manager clamps it to the room it grants.
  return scaled(4096.0F);
}

float ControlCenterPanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (isDetailTab(m_activeTab) && m_contentHeader != nullptr && m_content != nullptr) {
    auto* page = dynamic_cast<control_center::DetailPage*>(m_tabs[tabIndex(m_activeTab)].get());
    if (page != nullptr) {
      return std::max(m_contentHeader->height(), Tokens::componentSheetDetailHeader * contentScale()) + m_content->gap() + m_content->paddingTop() + m_content->paddingBottom()
          + kTabViewportClipInset + page->measureHeight(renderer, contentWidth);
    }
  }
  if (m_activeTab == TabId::Calendar) {
    if (auto* calendar = dynamic_cast<CalendarPage*>(m_tabs[tabIndex(TabId::Calendar)].get()); calendar != nullptr) {
      return calendar->measureHeight(renderer, contentWidth);
    }
  }
  if (m_activeTab == TabId::Session) {
    if (auto* session = dynamic_cast<PowerMenuPage*>(m_tabs[tabIndex(TabId::Session)].get()); session != nullptr) {
      return session->measureHeight(renderer, contentWidth);
    }
  }
  if (m_activeTab == TabId::Weather) {
    if (auto* weather = dynamic_cast<WeatherPage*>(m_tabs[tabIndex(TabId::Weather)].get()); weather != nullptr) {
      return weather->measureHeight(renderer, contentWidth);
    }
  }
  auto* quick = dynamic_cast<QuickPage*>(m_tabs[tabIndex(TabId::Quick)].get());
  if (m_activeTab != TabId::Quick || quick == nullptr || m_contentHeader == nullptr || m_content == nullptr) {
    return preferredHeight();
  }
  return quick->measureHeight(renderer, contentWidth);
}

PanelPlacement ControlCenterPanel::panelPlacement() const noexcept {
  return m_config != nullptr ? panelSettings(m_config->config()).controlCenterPlacement : PanelPlacement::Floating;
}

bool ControlCenterPanel::dismissTransientUi() {
  const std::size_t activeIdx = tabIndex(m_activeTab);
  return m_tabs[activeIdx] != nullptr && m_tabs[activeIdx]->dismissTransientUi();
}

void ControlCenterPanel::create() {
  const float scale = contentScale();

  for (auto& tab : m_tabs) {
    if (tab != nullptr) {
      tab->setContentScale(scale);
      tab->setPanelCardOpacity(panelCardOpacity());
    }
  }

  auto rootLayout = ui::row({
      .out = &m_rootLayout,
      .align = FlexAlign::Stretch,
      .gap = Style::panelPadding * scale,
      .padding = 0.0F,
  });

  auto content = ui::column({
      .out = &m_content,
      .align = FlexAlign::Stretch,
      .gap = Style::spaceMd * scale,
      .clipChildren = true,
      .flexGrow = 4.0F,
  });

  auto dismissArea = ui::inputArea({});
  dismissArea->setParticipatesInLayout(false);
  dismissArea->setZIndex(-1);
  dismissArea->setFocusable(false);
  dismissArea->setTabStop(false);
  dismissArea->setOnPress([this](const InputArea::PointerData&) {
    const std::size_t activeIdx = tabIndex(m_activeTab);
    if (m_tabs[activeIdx] != nullptr && m_tabs[activeIdx]->dismissTransientUi()) {
      PanelManager::instance().refresh();
    }
  });
  m_contentDismissArea = static_cast<InputArea*>(content->addChild(std::move(dismissArea)));

  auto header = ui::row({
      .out = &m_contentHeader,
      .align = FlexAlign::Center,
      .justify = FlexJustify::SpaceBetween,
      .gap = Tokens::spaceP12 * scale,
  });

  header->setMinHeight(Tokens::componentSheetDetailHeader * scale);
  header->setPadding(0.0F, Tokens::spaceP4 * scale, Tokens::spaceP4 * scale, Tokens::spaceP4 * scale);
  header->addChild(ui::button({
      .out = &m_backButton,
      .glyph = "chevron-left",
      .onClick = [this] { selectTab(backTarget(m_activeTab), /*animated=*/true); },
      .configure =
          [scale](Button& button) {
            panel_button_style::configureGlassIconButton(button, scale);
            button.accessibleState().name = i18n::tr("settings.window.back");
          },
  }));
  // The row gives the title column the width the back button and actions leave (flexGrow); both lines ellipsize there.
  auto titleColumn = ui::column({.align = FlexAlign::Stretch, .justify = FlexJustify::Center, .flexGrow = 1.0F});
  titleColumn->addChild(
      ui::label({
          .out = &m_contentTitle,
          .fontSize = Tokens::typeTitle3.size * scale,
          .fontWeight = static_cast<FontWeight>(Style::glassWeight(Tokens::typeTitle3.weight)),
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      })
  );
  m_contentTitle->setLineHeight(Tokens::typeTitle3.line * scale);
  titleColumn->addChild(
      ui::label({
          .out = &m_contentSubtitle,
          .fontSize = Tokens::typeFootnote.size * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
          .visible = false,
      })
  );
  m_contentSubtitle->setLineHeight(Tokens::typeFootnote.line * scale);
  header->addChild(std::move(titleColumn));

  auto headerActions = ui::row({
      .out = &m_contentHeaderActions,
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
  });

  header->addChild(std::move(headerActions));

  content->addChild(std::move(header));

  auto bodies = ui::column({
      .out = &m_tabBodies,
      .align = FlexAlign::Stretch,
      .gap = 0.0F,
      .clipChildren = true,
      .flexGrow = 1.0F,
  });

  content->addChild(std::move(bodies));
  // A page of tiles leaves through the space beside the content (QuickPage::sizePages).
  const float beside = 2.0F * Tokens::componentSheetPadding * scale;
  for (Flex* clip : {m_content, m_tabBodies}) {
    clip->setClipOutset(beside, beside, 0.0F);
  }
  rootLayout->addChild(std::move(content));
  setRoot(std::move(rootLayout));

  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }

  m_firstOpenAfterCreate = true;
}

void ControlCenterPanel::buildPage(TabId tab) {
  const std::size_t idx = tabIndex(tab);
  if (m_tabContainers[idx] != nullptr || m_tabBodies == nullptr) {
    return;
  }
  SheetPage& page = pageFor(tab);
  if (auto actions = page.createHeaderActions(); actions != nullptr) {
    actions->setVisible(false);
    // The switch beside a page's title turns on what the title says.
    for (const auto& action : actions->children()) {
      if (action->accessible() != nullptr && action->accessible()->role == AccessibleRole::ToggleButton) {
        action->accessibleState().nameSource = [this] { return std::string(m_contentTitle->text()); };
      }
    }
    m_tabHeaderActions[idx] = static_cast<Flex*>(m_contentHeaderActions->addChild(std::move(actions)));
  }
  auto container = page.create();
  container->setFlexGrow(1.0F);
  container->setParticipatesInLayout(false);
  container->setVisible(false);
  m_tabContainers[idx] = static_cast<Flex*>(m_tabBodies->addChild(std::move(container)));
}

std::optional<ControlCenterPanel::TabId> ControlCenterPanel::likelyPage() const {
  const auto missing = [this](TabId tab) { return m_tabContainers[tabIndex(tab)] == nullptr; };
  if (isDetailTab(m_activeTab)) {
    const TabId back = backTarget(m_activeTab);
    return missing(back) ? std::optional(back) : std::nullopt;
  }
  if (m_activeTab != TabId::Quick || missing(TabId::Quick)) {
    return std::nullopt;
  }
  SheetPage& quick = *m_tabs[tabIndex(TabId::Quick)];
  for (const auto& meta : kTabs) {
    if (meta.id != TabId::Quick && missing(meta.id) && quick.pieceFor(meta.key) != nullptr) {
      return meta.id;
    }
  }
  return std::nullopt;
}

void ControlCenterPanel::buildLikelyPages() {
  const std::optional<TabId> page = m_tabBodies != nullptr ? likelyPage() : std::nullopt;
  if (!page.has_value()) {
    return;
  }
  if (m_animations != nullptr && m_animations->hasActive()) {
    m_buildTimer.start(kPageBuildSettle, [this] { buildLikelyPages(); });
    return;
  }
  buildPage(*page);
  m_buildTimer.start(std::chrono::milliseconds(0), [this] { buildLikelyPages(); });
}

void ControlCenterPanel::onPanelCardOpacityChanged(float opacity) {
  for (auto& tab : m_tabs) {
    if (tab != nullptr) {
      tab->setPanelCardOpacity(opacity);
    }
  }
}

void ControlCenterPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_rootLayout == nullptr || m_content == nullptr || m_tabBodies == nullptr) {
    return;
  }

  m_rootLayout->setSize(width, height);
  m_rootLayout->layout(renderer);

  const float contentInnerWidth =
      std::max(0.0F, m_content->width() - (m_content->paddingLeft() + m_content->paddingRight()));
  const float bodyWidth = m_tabBodies->width();
  const float bodyHeight = m_tabBodies->height();

  if (m_contentDismissArea != nullptr) {
    m_contentDismissArea->setPosition(0.0F, 0.0F);
    m_contentDismissArea->setFrameSize(m_content->width(), m_content->height());
  }

  if (m_contentHeader != nullptr && m_contentHeader->participatesInLayout()) {
    m_contentHeader->setSize(contentInnerWidth, 0.0F);
  }

  layoutTabContainers(bodyWidth, bodyHeight);

  const auto layoutTab = [this, bodyWidth, &renderer](TabId tabId) {
    const std::size_t idx = tabIndex(tabId);
    if (m_tabs[idx] == nullptr || m_tabContainers[idx] == nullptr || !m_tabContainers[idx]->visible()) {
      return;
    }
    m_tabs[idx]->layout(renderer, bodyWidth, m_tabContainers[idx]->height());
  };

  for (const auto& entry : m_strip.entries()) {
    if (entry.page != m_activeTab) {
      layoutTab(entry.page);
    }
  }
  layoutTab(m_activeTab);
  if (m_hop.has_value()) {
    layoutHopTitle(renderer);
  }
}

void ControlCenterPanel::doUpdate(Renderer& renderer) {
  if (!isTabFeatureAvailable(m_activeTab, m_config)) {
    selectTab(TabId::Quick);
  }
  const std::size_t activeIdx = tabIndex(m_activeTab);
  if (m_tabContainers[activeIdx] == nullptr) {
    // Prewarmed without onOpen().
    selectTab(m_activeTab);
  }
  if (m_tabs[activeIdx] != nullptr) {
    m_tabs[activeIdx]->update(renderer);
    if (isDetailTab(m_activeTab)) {
      updateHeaderSubtitle(m_activeTab);
    }
  }
}

void ControlCenterPanel::onFrameTick(float deltaMs) {
  const std::size_t activeIdx = tabIndex(m_activeTab);
  if (m_tabs[activeIdx] != nullptr) {
    m_tabs[activeIdx]->onFrameTick(deltaMs);
  }
}

namespace {
  // Where layout puts the node in the scene, whatever offset or scale a motion gives it.
  std::array<float, 2> restPlace(const Node& node) {
    std::array<float, 2> at{};
    Node::absolutePosition(node.parent(), at[0], at[1]);
    return {at[0] + node.x(), at[1] + node.y()};
  }
} // namespace

bool ControlCenterPanel::hopDetail(TabId page, bool open) {
  SheetPage* quick = m_tabs[tabIndex(TabId::Quick)].get();
  const std::string_view key = open || !m_hop.has_value() ? kTabs[tabIndex(page)].key : m_hop->tileKey;
  SheetHop face{
      .piece = [quick, key]() -> const Node* { return quick->pieceFor(key); },
      .frame = [this](const SheetHop::Frame& frame) { placeHop(frame); },
      .ended = [this](bool /*open*/) { endHop(); },
  };
  if (!PanelManager::instance().hopSheet(open, std::move(face))) {
    endHop();
    return false;
  }
  if (!m_hop.has_value()) {
    m_hop = DetailHop{
        .page = page,
        .pageFace = MotionPresence(open ? 0.0F : 1.0F),
        .tiles = MotionPresence(open ? 1.0F : 0.0F),
        .tileFace = MotionPresence(open ? 1.0F : 0.0F),
        .quickAt = restPlace(*m_tabContainers[tabIndex(TabId::Quick)]),
        .headerAt = restPlace(*m_contentHeader),
        // A page that still slides fades out where it is.
        .pageAt = restPlace(*m_tabContainers[tabIndex(page)]),
    };
    m_strip.stop(m_animations);
  } else if (m_hop->page != page) {
    m_hop->page = page;
    m_hop->pageFace = MotionPresence(0.0F);
  }
  if (!m_hop->tileKey.empty() && m_hop->tileKey != key) {
    restHopTile(m_hop->tileKey);
    // The new tile starts as visible as the sheet around it.
    m_hop->tileFace = MotionPresence(m_hop->tiles.value());
  }
  m_hop->tileKey = key;
  m_hop->pageFace.begin();
  m_hop->tiles.begin();
  m_hop->tileFace.begin();
  return true;
}

void ControlCenterPanel::dressHop() {
  const bool open = m_activeTab != TabId::Quick;
  // The faces reach past the page that is laid out now; the shape is their only edge.
  m_content->setClipChildren(false);
  m_tabBodies->setClipChildren(false);
  for (const auto& meta : kTabs) {
    Flex* container = m_tabContainers[tabIndex(meta.id)];
    if (container == nullptr) {
      continue;
    }
    const bool shown = meta.id == TabId::Quick || meta.id == m_hop->page;
    if (container->visible() && !shown) {
      restContainer(*container);
    }
    container->setVisible(shown);
    container->setHitTestVisible(meta.id == m_activeTab);
    container->setZIndex(meta.id == m_hop->page ? 1 : 0);
  }
  m_contentHeader->setVisible(true);
  m_contentHeader->setParticipatesInLayout(open);
  m_contentHeader->setHitTestVisible(open);
  m_contentHeader->setZIndex(1);
}

void ControlCenterPanel::placeHop(const SheetHop::Frame& frame) {
  if (!m_hop.has_value() || m_tabBodies == nullptr) {
    return;
  }
  DetailHop& hop = *m_hop;
  SheetPage& quickPage = *m_tabs[tabIndex(TabId::Quick)];
  Flex& quick = *m_tabContainers[tabIndex(TabId::Quick)];
  Flex& page = *m_tabContainers[tabIndex(hop.page)];
  if (m_activeTab != TabId::Quick) {
    hop.headerAt = restPlace(*m_contentHeader);
    hop.pageAt = restPlace(page);
    hop.pageFace.enter(frame.travel, Tokens::motionFaceGate);
    hop.tiles.leave(frame.travel);
    hop.tileFace.leave(frame.travel);
  } else {
    hop.quickAt = restPlace(quick);
    hop.pageFace.leave(frame.travel);
    hop.tiles.enter(frame.travel, Tokens::motionPanelContentGate);
    hop.tileFace.enter(frame.travel, Tokens::motionReturnFaceGate);
  }

  const std::array<float, 2> quickRest = restPlace(quick);
  quick.setTranslation(hop.quickAt[0] - quickRest[0], hop.quickAt[1] - quickRest[1]);
  quick.setOpacity(hop.tiles.value());
  if (Node* tile = quickPage.pieceFor(hop.tileKey); tile != nullptr && !PanelManager::instance().pieceInMotion(*tile)) {
    // The tile is part of the sheet around it, which fades at its own gate.
    tile->setOpacity(hop.tiles.value() > 0.0F ? std::min(1.0F, hop.tileFace.value() / hop.tiles.value()) : 0.0F);
  }

  // The page keeps the layout it has at full size and is drawn as large as fits the shape.
  const float scale = std::min(frame.shape[2] / frame.page[2], frame.shape[3] / frame.page[3]);
  const float left = frame.shape[0] + (frame.shape[2] - frame.page[2] * scale) * 0.5F;
  const float top = frame.shape[1];
  const auto fit = [&](Node& node, const std::array<float, 2>& at) {
    const std::array<float, 2> rest = restPlace(node);
    node.setTransformOrigin(0.0F, 0.0F);
    node.setScale(scale);
    node.setTranslation(
        left + (at[0] - frame.page[0]) * scale - rest[0], top + (at[1] - frame.page[1]) * scale - rest[1]
    );
    node.setOpacity(hop.pageFace.value());
  };
  fit(*m_contentHeader, hop.headerAt);
  fit(page, hop.pageAt);
  placeHopTitle(frame.grown);
}

// The title is laid out once, at the header's size, and drawn smaller near the tile.
void ControlCenterPanel::layoutHopTitle(Renderer& renderer) {
  DetailHop& hop = *m_hop;
  if (hop.title == nullptr) {
    auto title = std::make_unique<Label>();
    title->setParticipatesInLayout(false);
    title->setHitTestVisible(false);
    title->setVisible(false);
    title->setMaxLines(1);
    title->setFontSize(Tokens::typeTitle3.size * m_contentScale);
    title->setLineHeight(Tokens::typeTitle3.line * m_contentScale);
    title->setFontWeight(static_cast<FontWeight>(Style::glassWeight(Tokens::typeTitle3.weight)));
    title->setColor(colorSpecFromRole(ColorRole::Label1));
    title->setTransformOrigin(0.0F, 0.0F);
    title->setZIndex(100);
    hop.title = static_cast<Label*>(m_rootLayout->addChild(std::move(title)));
  }
  hop.title->setText(m_contentTitle->text());
  hop.title->measure(renderer);
}

void ControlCenterPanel::placeHopTitle(float grown) {
  DetailHop& hop = *m_hop;
  Label* source = m_tabs[tabIndex(TabId::Quick)]->sharedTitleFor(hop.tileKey);
  const bool flies = hop.title != nullptr && source != nullptr && source->parent() != nullptr
      && source->parent()->visible() && source->width() > 0.0F && m_contentTitle->width() > 0.0F
      && source->text() == m_contentTitle->text();
  if (source != nullptr) {
    source->setOpacity(flies ? 0.0F : 1.0F);
  }
  m_contentTitle->setOpacity(flies ? 0.0F : 1.0F);
  if (hop.title != nullptr) {
    hop.title->setVisible(flies);
  }
  if (!flies) {
    return;
  }
  std::array<float, 2> from{};
  std::array<float, 2> root{};
  Node::absolutePosition(source, from[0], from[1]);
  Node::absolutePosition(m_rootLayout, root[0], root[1]);
  std::array<float, 2> to = hop.headerAt;
  for (const Node* node = m_contentTitle; node != m_contentHeader; node = node->parent()) {
    to[0] += node->x();
    to[1] += node->y();
  }
  const float small = Tokens::typeHeadline.size / Tokens::typeTitle3.size;
  // Both lines share their middle.
  from[1] += (Tokens::typeHeadline.line - Tokens::typeTitle3.line * small) * 0.5F * m_contentScale;
  hop.title->setScale(std::lerp(small, 1.0F, grown));
  hop.title->setTranslation(std::lerp(from[0], to[0], grown) - root[0], std::lerp(from[1], to[1], grown) - root[1]);
}

void ControlCenterPanel::restContainer(Flex& container) {
  container.setPosition(0.0F, 0.0F);
  container.setTranslation(0.0F, 0.0F);
  container.setScale(1.0F);
  container.setOpacity(1.0F);
  container.setZIndex(0);
  container.setHitTestVisible(true);
}

void ControlCenterPanel::restHopTile(std::string_view key) {
  SheetPage& quick = *m_tabs[tabIndex(TabId::Quick)];
  if (Label* source = quick.sharedTitleFor(key); source != nullptr) {
    source->setOpacity(1.0F);
  }
  if (Node* tile = quick.pieceFor(key); tile != nullptr && !PanelManager::instance().pieceInMotion(*tile)) {
    tile->setOpacity(1.0F);
  }
}

void ControlCenterPanel::endHop() {
  if (!m_hop.has_value()) {
    return;
  }
  const DetailHop hop = *std::exchange(m_hop, std::nullopt);
  if (hop.title != nullptr) {
    (void)m_rootLayout->removeChild(hop.title);
  }
  restHopTile(hop.tileKey);
  m_contentTitle->setOpacity(1.0F);
  m_contentHeader->setParticipatesInLayout(true);
  restContainer(*m_contentHeader);
  m_content->setClipChildren(true);
  m_tabBodies->setClipChildren(true);
  resetTabContainerTransforms();
  applyTabContainerVisibility(m_activeTab);
  updateHeader(m_activeTab);
  PanelManager::instance().requestLayout();
}

Panel::OutputPolicy ControlCenterPanel::outputPolicy() const {
  const auto& page = m_tabs[tabIndex(m_activeTab)];
  return page != nullptr && page->holdsOutput() ? OutputPolicy::Hold : OutputPolicy::FollowTrigger;
}

void ControlCenterPanel::onOpen(std::string_view context) {
  if (m_dependencies != nullptr) {
    m_dependencies->rescan();
  }
  const bool animateTabSwitch = !m_firstOpenAfterCreate;
  m_firstOpenAfterCreate = false;
  const TabId tab = tabFromContext(context);
  const bool continuing = !animateTabSwitch && m_continuingPage;
  if (!continuing) {
    m_openedOnDetail = isDetailTab(tab);
  }
  selectTab(tab, animateTabSwitch, /*preserveDetailBack=*/continuing);
  const auto navigation = std::exchange(m_calendarNavigationAtRetarget, std::nullopt);
  if (continuing && navigation.has_value() && m_activeTab == TabId::Calendar) {
    if (auto* calendar = dynamic_cast<CalendarPage*>(m_tabs[tabIndex(TabId::Calendar)].get()); calendar != nullptr) {
      calendar->restoreNavigation(*navigation);
    }
  }
}

void ControlCenterPanel::beforeOutputRetarget() {
  m_calendarNavigationAtRetarget.reset();
  if (m_activeTab != TabId::Calendar) {
    return;
  }
  if (auto* calendar = dynamic_cast<CalendarPage*>(m_tabs[tabIndex(TabId::Calendar)].get()); calendar != nullptr) {
    m_calendarNavigationAtRetarget = calendar->navigation();
  }
}

bool ControlCenterPanel::isContextActive(std::string_view context) const {
  return m_activeTab == tabFromContext(context);
}

bool ControlCenterPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  if (auto& tab = m_tabs[tabIndex(m_activeTab)]; tab != nullptr && tab->handleKey(sym, modifiers, pressed, preedit)) {
    return true;
  }
  return false;
}


void ControlCenterPanel::onClose() {
  m_hop.reset();
  m_buildTimer.stop();
  m_strip.stop(m_animations);
  m_activeTab = TabId::Quick;
  for (std::size_t i = 0; i < kTabCount; ++i) {
    if (m_tabContainers[i] != nullptr) {
      m_tabs[i]->setActive(false);
      m_tabs[i]->onClose();
    }
  }
  m_rootLayout = nullptr;
  m_content = nullptr;
  m_contentDismissArea = nullptr;
  m_contentHeader = nullptr;
  m_contentHeaderActions = nullptr;
  m_contentTitle = nullptr;
  m_contentSubtitle = nullptr;
  m_backButton = nullptr;
  m_tabBodies = nullptr;
  m_tabContainers.fill(nullptr);
  m_tabHeaderActions.fill(nullptr);
  clearReleasedRoot();
}

bool ControlCenterPanel::isTabFeatureAvailable(TabId tab, const ConfigService* config) {
  return tab != TabId::Weather || config == nullptr || weatherSettings(config->config()).enabled;
}

std::vector<ControlCenterPanel::LauncherTabEntry>
ControlCenterPanel::visibleTabsForLauncher(const ConfigService* config) {
  std::vector<LauncherTabEntry> out;
  out.reserve(kTabCount - 1);
  for (const auto& meta : kTabs) {
    if (meta.id == TabId::Quick || meta.id == TabId::DetailSearch || meta.id == TabId::DetailWifiNetwork
        || meta.id == TabId::DetailWifiOther || meta.id == TabId::DetailWifiSignIn || meta.id == TabId::DetailWifiScan
        || meta.id == TabId::DetailWifiShare || !isTabFeatureAvailable(meta.id, config)) {
      continue;
    }
    out.push_back({.key = meta.key, .titleKey = meta.titleKey, .glyph = meta.glyph});
  }
  return out;
}

void ControlCenterPanel::updateTabChrome(TabId tab) {
  for (const auto& meta : kTabs) {
    const std::size_t idx = tabIndex(meta.id);
    const bool tabEnabled = isTabFeatureAvailable(meta.id, m_config);
    if (m_tabContainers[idx] != nullptr) {
      m_tabs[idx]->setActive(tabEnabled && meta.id == tab);
    }
  }
  // On the way back into its tile a detail page keeps its header.
  if (!m_hop.has_value() || tab != TabId::Quick) {
    updateHeader(tab);
  }
}

void ControlCenterPanel::updateHeader(TabId tab) {
  for (const auto& meta : kTabs) {
    const std::size_t idx = tabIndex(meta.id);
    const bool tabEnabled = isTabFeatureAvailable(meta.id, m_config);
    if (meta.id == tab && m_contentTitle != nullptr) {
      const std::string dynamicTitle = m_tabs[idx] != nullptr ? m_tabs[idx]->headerTitle() : std::string{};
      m_contentTitle->setText(!dynamicTitle.empty() ? dynamicTitle : i18n::tr(meta.titleKey));
      updateHeaderSubtitle(tab);
    }
    if (m_tabHeaderActions[idx] != nullptr) {
      m_tabHeaderActions[idx]->setVisible(tabEnabled && meta.id == tab);
    }
  }

  // The quick, calendar, weather and power menu sheets draw their own headers.
  const bool ownHeader = tab == TabId::Quick || tab == TabId::Calendar || tab == TabId::Weather || tab == TabId::Session;
  if (m_backButton != nullptr) {
    m_backButton->setVisible(!ownHeader);
  }
  if (m_contentHeader != nullptr) {
    m_contentHeader->setVisible(!ownHeader);
  }
}

void ControlCenterPanel::updateHeaderSubtitle(TabId tab) {
  if (m_contentSubtitle == nullptr || m_tabs[tabIndex(tab)] == nullptr) {
    return;
  }
  const std::string subtitle = m_tabs[tabIndex(tab)]->headerSubtitle();
  const bool shown = !subtitle.empty();
  if (shown && m_contentSubtitle->text() != subtitle) {
    m_contentSubtitle->setText(subtitle);
  }
  if (m_contentSubtitle->visible() != shown) {
    m_contentSubtitle->setVisible(shown);
    PanelManager::instance().requestLayout();
  }
}

ControlCenterPanel::TabId ControlCenterPanel::backTarget(TabId tab) const noexcept {
  switch (tab) {
  case TabId::DetailWifiShare:
    return m_shareBack;
  case TabId::DetailHotspot:
    return m_hotspotBack;
  case TabId::DetailWifiNetwork:
  case TabId::DetailWifiOther:
  case TabId::DetailWifiSignIn:
  case TabId::DetailWifiScan:
    return TabId::DetailWifi;
  default:
    return TabId::Quick;
  }
}

void ControlCenterPanel::applyTabContainerVisibility(TabId activeTab) {
  for (const auto& meta : kTabs) {
    const std::size_t idx = tabIndex(meta.id);
    const bool tabEnabled = isTabFeatureAvailable(meta.id, m_config);
    if (m_tabContainers[idx] != nullptr) {
      m_tabContainers[idx]->setVisible(tabEnabled && meta.id == activeTab);
    }
  }
}

void ControlCenterPanel::layoutTabContainers(float bodyWidth, float bodyHeight) {
  // P12: pages slide side by side with a 32 gap; a deeper level moves the lower page 30 % and dims it.
  constexpr const float& kPageGap = Tokens::spaceP32;
  constexpr float kParallax = 0.3F;
  const float travel = bodyWidth > 0.0F ? bodyWidth + kPageGap * m_contentScale : 0.0F;
  const float contentHeight = tabContentHeight(bodyHeight);
  for (std::size_t i = 0; i < kTabCount; ++i) {
    auto* container = m_tabContainers[i];
    if (container == nullptr || !container->visible()) {
      continue;
    }

    const auto tabId = static_cast<TabId>(i);
    if (m_hop.has_value()) {
      // Layout follows the active face; placeHop puts both where they show.
      if (tabId == m_activeTab) {
        container->setSize(bodyWidth, contentHeight);
        container->setPosition(0.0F, 0.0F);
      }
      continue;
    }
    // A page that slides away keeps its height: the next page's may not hold its content.
    const bool leaves = tabId != m_activeTab && m_strip.running() && container->height() > 0.0F;
    container->setSize(bodyWidth, leaves ? container->height() : contentHeight);

    float offsetX = 0.0F;
    float opacity = 1.0F;
    int z = 0;
    const auto entry = std::ranges::find(m_strip.entries(), tabId, &PageStrip<TabId>::Entry::page);
    if (entry != m_strip.entries().end() && travel > 0.0F) {
      const float offset = m_strip.offset(*entry);
      if (!m_stripDeeper) {
        offsetX = offset * travel;
      } else if (offset >= 0.0F) {
        // The detail page is the upper layer; the sheet is glass, so the lower page fades out under it.
        offsetX = offset * bodyWidth;
      } else {
        offsetX = offset * kParallax * bodyWidth;
        opacity = std::max(0.0F, 1.0F + offset);
      }
      z = tabId == m_activeTab ? 1 : 0;
    }

    container->setPosition(offsetX, 0.0F);
    container->setOpacity(opacity);
    container->setZIndex(z);
  }
}

void ControlCenterPanel::resetTabContainerTransforms() {
  for (auto* container : m_tabContainers) {
    if (container != nullptr) {
      restContainer(*container);
    }
  }
}

int ControlCenterPanel::visibleTabOrdinal(TabId tab) const {
  int ordinal = 0;
  for (const auto& meta : kTabs) {
    if (!isTabFeatureAvailable(meta.id, m_config)) {
      continue;
    }
    if (meta.id == tab) {
      return ordinal;
    }
    ++ordinal;
  }
  return 0;
}

void ControlCenterPanel::applyTabTransitionLayout() {
  if (m_tabBodies == nullptr) {
    return;
  }
  m_strip.prune([this](TabId tab) { m_tabContainers[tabIndex(tab)]->setVisible(false); });
  layoutTabContainers(m_tabBodies->width(), m_tabBodies->height());
}

void ControlCenterPanel::startTabTransition(TabId from, TabId to) {
  const bool deeper = (from == TabId::Quick && isDetailTab(to)) || (isDetailTab(from) && to == TabId::Quick);
  const bool forward = deeper ? isDetailTab(to) : visibleTabOrdinal(to) >= visibleTabOrdinal(from);
  if (!m_strip.running()) {
    m_stripDeeper = deeper;
  }
  m_strip.go(from, to, forward ? 1 : -1);
  for (const auto& entry : m_strip.entries()) {
    m_tabContainers[tabIndex(entry.page)]->setVisible(true);
  }

  applyTabTransitionLayout();
  PanelManager::instance().requestLayout();
  PanelManager::instance().requestRedraw();
  PanelManager::instance().requestFrameTick();
  m_strip.run(
      *m_animations, m_tabBodies->width(),
      [this] {
        applyTabTransitionLayout();
        PanelManager::instance().requestRedraw();
      },
      [this] {
        finishTabTransition();
        PanelManager::instance().requestLayout();
        PanelManager::instance().requestRedraw();
      },
      m_tabBodies
  );
}

void ControlCenterPanel::finishTabTransition() {
  m_strip.stop(m_animations);
  resetTabContainerTransforms();
  applyTabContainerVisibility(m_activeTab);
}

void ControlCenterPanel::selectTab(TabId tab, bool animated, bool preserveDetailBack) {
  if (!isTabFeatureAvailable(tab, m_config)) {
    tab = TabId::Quick;
  }
  buildPage(tab);

  const TabId previousTab = m_activeTab;
  const bool tabChanged = tab != previousTab;
  const bool animates = animated && tabChanged && m_animations != nullptr && m_tabBodies != nullptr;
  const bool entersDetail = previousTab == TabId::Quick && isDetailTab(tab);
  const bool leavesDetail = isDetailTab(previousTab) && tab == TabId::Quick;
  bool hops = false;
  if (animates && (entersDetail || leavesDetail)) {
    hops = hopDetail(entersDetail ? tab : previousTab, entersDetail);
  } else if (m_hop.has_value() && tabChanged) {
    if (animates && isDetailTab(tab) && isDetailTab(previousTab)) {
      // The shape still grows: it carries the next page on.
      m_hop->page = tab;
      hops = true;
    } else {
      PanelManager::instance().dropSheetHop();
      endHop();
    }
  }
  // A recreated scene starts on Quick; that is not where the user entered this detail.
  if (!preserveDetailBack && tabChanged && backTarget(previousTab) != tab) {
    if (tab == TabId::DetailWifiShare) {
      m_shareBack = previousTab;
    } else if (tab == TabId::DetailHotspot) {
      m_hotspotBack = previousTab;
    }
  }
  m_activeTab = tab;

  updateTabChrome(tab);

  if (hops) {
    dressHop();
    PanelManager::instance().refresh();
  } else if (animates && !MotionService::instance().reduced() && (!leavesDetail || m_strip.running())) {
    startTabTransition(previousTab, tab);
  } else if (tabChanged || (!m_strip.running() && !m_hop.has_value())) {
    finishTabTransition();
    if (leavesDetail && animated) {
      PanelManager::instance().returnToPieces();
    }
  }

  scheduleMprisRefreshFor(tab);
  m_buildTimer.start(kPageBuildSettle, [this] { buildLikelyPages(); });
}

void ControlCenterPanel::scheduleMprisRefreshFor(TabId tab) {
  if (m_mpris == nullptr || m_mprisRefreshScheduled || (tab != TabId::Quick && tab != TabId::DetailMedia)) {
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (m_lastMprisRefreshAt.time_since_epoch().count() != 0 && now - m_lastMprisRefreshAt < kMprisRefreshMinInterval) {
    return;
  }

  m_lastMprisRefreshAt = now;
  m_mprisRefreshScheduled = true;
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_mprisRefreshScheduled = false;
    if (m_mpris == nullptr || !PanelManager::instance().isOpenPanel("control-center")) {
      return;
    }
    m_mpris->refreshPlayers();
    PanelManager::instance().requestUpdateOnly();
    PanelManager::instance().requestRedraw();
  });
}

ControlCenterPanel::TabId ControlCenterPanel::tabFromContext(std::string_view context) const {
  // Pre-v2 context names that user gesture config and scripts may still send; each opens its v2 page.
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 9> kOldContexts{{
      {"audio", "detail-sound"},
      {"bluetooth", "detail-bluetooth"},
      {"home", "quick"},
      {"media", "detail-media"},
      {"screen-time", "detail-screen-time"},
      {"monitor", "detail-display"},
      {"network", "detail-wifi"},
      {"power", "detail-power"},
      {"system", "detail-system"},
  }};
  for (const auto& [old, current] : kOldContexts) {
    if (context == old) {
      context = current;
    }
  }
  for (const auto& tab : kTabs) {
    if (context == tab.key) {
      return tab.id;
    }
  }
  return TabId::Quick;
}

std::size_t ControlCenterPanel::tabIndex(TabId id) { return static_cast<std::size_t>(id); }

void ControlCenterPanel::scrollFocusedInputIntoView(InputArea* area) {
  if (area == nullptr) {
    return;
  }

  // A horizontal view is the quick sheet's pager: it rests on whole pages, so a margin scroll would leave it 12 px off.
  if (ScrollView* scrollView = findEnclosingScrollView(area); scrollView != nullptr && scrollView->orientation() == ScrollOrientation::Vertical) {
    scrollNodeIntoScrollView(*scrollView, nullptr, *area, Style::spaceMd * contentScale());
    PanelManager::instance().requestLayout();
  }
}
