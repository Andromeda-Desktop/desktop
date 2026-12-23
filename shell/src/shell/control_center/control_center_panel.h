#pragma once

#include "render/animation/animation_manager.h"
#include "shell/control_center/control_center_services.h"
#include "shell/control_center/detail/detail_pages.h"
#include "shell/control_center/detail/wifi_scan_page.h"
#include "shell/control_center/sheet/calendar_page.h"
#include "shell/control_center/sheet/sheet_page.h"
#include "shell/panel/panel.h"
#include "ui/controls/scroll_view.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

class BluetoothAgent;
class BluetoothService;
class BrightnessService;
class Button;
class CompositorPlatform;
class ConfigService;
class DependencyService;
class EasyEffectsService;
class Flex;
class HttpClient;
class IdleInhibitor;
class IpcService;
class InputArea;
class Label;
class MprisService;
class Node;
class RovingListNavHost;
class NetworkSecretAgent;
class INetworkService;
class GammaService;
class NotificationManager;
class PipeWireService;
class PipeWireSpectrum;
class PowerProfilesService;
class ScreenTimeService;
class SystemMonitorService;
class CalendarService;
class UPowerService;
class Wallpaper;
class WeatherService;
class ClipboardService;

namespace noctalia::theme {
  class ThemeService;
}
namespace scripting {
  class ScriptApiContext;
}

class AccountsService;
class ThumbnailService;

class ControlCenterPanel : public Panel {
public:
  explicit ControlCenterPanel(const ControlCenterServices& services);

  // Pages a launcher row can open right now (feature-available), excluding the quick sheet.
  struct LauncherTabEntry {
    std::string_view key;
    std::string_view titleKey;
    std::string_view glyph;
  };
  [[nodiscard]] std::vector<LauncherTabEntry> visibleTabsForLauncher() const;

  void create() override;
  void onFrameTick(float deltaMs) override;
  [[nodiscard]] OutputPolicy outputPolicy() const override;
  void beforeOutputRetarget() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  // The quick page draws each card as its own glass; other pages sit on the sheet.
  [[nodiscard]] bool usesGlassPieces() const override { return m_activeTab == TabId::Quick; }
  // Glass pieces sit at the panel edge (mockup: 8 px from the bar and the screen edge); the sheet pads its pages.
  [[nodiscard]] bool padsContent() const noexcept override { return m_activeTab != TabId::Quick; }
  // Detail pages sit 8 from the sheet edge (mockup flow.css .detail .dc); the sheet keeps the 12-padded width.
  [[nodiscard]] float contentPadding() const noexcept override { return Tokens::spaceP8; }
  [[nodiscard]] bool dismissTransientUi() override;
  [[nodiscard]] bool isContextActive(std::string_view context) const override;
  [[nodiscard]] std::string activeContext() const override { return kTabs[static_cast<std::size_t>(m_activeTab)].key; }
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;
  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override;
  // The quick sheet shows at its content's height; detail tabs opened from it use the full height.
  [[nodiscard]] bool fitsContentHeight() const noexcept override;
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] PanelPlacement panelPlacement() const noexcept override;

private:
  void onPanelCardOpacityChanged(float opacity) override;
  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;

  enum class TabId : std::uint8_t {
    Quick,
    Weather,
    Session,
    Calendar,
    DetailWifi,
    DetailWifiNetwork,
    DetailWifiOther,
    DetailWifiSignIn,
    DetailWifiScan,
    DetailWifiShare,
    DetailHotspot,
    DetailBluetooth,
    DetailSound,
    DetailPower,
    DetailFocus,
    DetailSearch,
    DetailPhone,
    DetailDisplay,
    DetailSystem,
    DetailScreenTime,
    DetailMedia,
    DetailNightLight,
    DetailCaffeine,
    Count,
  };

  struct TabMeta {
    TabId id;
    const char* key;
    const char* titleKey;
    const char* glyph;
  };

  static constexpr std::size_t kTabCount = static_cast<std::size_t>(TabId::Count);
  static constexpr std::array<TabMeta, kTabCount> kTabs{{
      {TabId::Quick, "quick", "control-center.tabs.quick", "adjustments-horizontal"},
      {TabId::Weather, "weather", "control-center.tabs.weather", "weather-cloud-sun"},
      {TabId::Session, "session", "control-center.power-menu.title", "power"},
      {TabId::Calendar, "calendar", "control-center.tabs.calendar", "calendar-event"},
      {TabId::DetailWifi, "detail-wifi", "control-center.network.wifi", "wifi"},
      {TabId::DetailWifiNetwork, "detail-wifi-network", "control-center.detail.wifi.details-title", "wifi"},
      {TabId::DetailWifiOther, "detail-wifi-other", "control-center.detail.wifi.other-title", "wifi"},
      {TabId::DetailWifiSignIn, "detail-wifi-sign-in", "control-center.sign-in.title-fallback", "wifi"},
      {TabId::DetailWifiScan, "detail-wifi-scan", "control-center.scan.title", "scan"},
      {TabId::DetailWifiShare, "detail-wifi-share", "control-center.detail.wifi.share", "qrcode"},
      {TabId::DetailHotspot, "detail-hotspot", "control-center.detail.hotspot.title", "access-point"},
      {TabId::DetailBluetooth, "detail-bluetooth", "control-center.tabs.bluetooth", "bluetooth"},
      {TabId::DetailSound, "detail-sound", "control-center.detail.sound.title", "volume"},
      {TabId::DetailPower, "detail-power", "control-center.tabs.power", "battery-charging-2"},
      {TabId::DetailFocus, "detail-focus", "control-center.quick.focus", "moon"},
      {TabId::DetailSearch, "detail-search", "control-center.detail.search.title", "search"},
      {TabId::DetailPhone, "detail-phone", "control-center.detail.phone.title", "device-mobile"},
      {TabId::DetailDisplay, "detail-display", "control-center.detail.display.title", "sun"},
      {TabId::DetailSystem, "detail-system", "control-center.detail.system.title", "activity-heartbeat"},
      {TabId::DetailScreenTime, "detail-screen-time", "control-center.detail.screen-time.title", "hourglass"},
      {TabId::DetailMedia, "detail-media", "control-center.detail.media.title", "disc"},
      {TabId::DetailNightLight, "detail-night-light", "control-center.shortcuts.nightlight", "nightlight-on"},
      {TabId::DetailCaffeine, "detail-caffeine", "control-center.shortcuts.caffeine", "caffeine-on"},
  }};

  // Sheet detail pages (rulebook 9.16): reached from the quick sheet, opened by context.
  [[nodiscard]] static constexpr bool isDetailTab(TabId tab) noexcept { return tab >= TabId::DetailWifi; }
  void selectTab(TabId tab, bool animated = false, bool preserveDetailBack = false);
  // The page the header back button returns to from `tab`.
  [[nodiscard]] TabId backTarget(TabId tab) const noexcept;
  void updateHeaderSubtitle(TabId tab);
  void scrollFocusedInputIntoView(InputArea* area) override;
  void scheduleMprisRefreshFor(TabId tab);
  void updateTabChrome(TabId tab);
  void applyTabContainerVisibility(TabId activeTab);
  void layoutTabContainers(float bodyWidth, float bodyHeight);
  void resetTabContainerTransforms();
  void startTabTransition(TabId from, TabId to);
  void startFaceTransition(TabId from, TabId to);
  void startIncomingFace();
  void settleFaceTransition();
  void finishTabTransition();
  void stopTabTransition();
  void applyTabTransitionLayout();
  [[nodiscard]] int visibleTabOrdinal(TabId tab) const;
  [[nodiscard]] bool isTabFeatureAvailable(TabId tab) const;
  [[nodiscard]] TabId tabFromContext(std::string_view context) const;
  [[nodiscard]] static std::size_t tabIndex(TabId id);

  // Page instances (long-lived, survive panel open/close cycles)
  std::array<std::unique_ptr<SheetPage>, kTabCount> m_tabs;

  // Panel UI structure (rebuilt each create(), nulled in onClose())
  Flex* m_rootLayout = nullptr;
  Flex* m_content = nullptr;
  InputArea* m_contentDismissArea = nullptr;
  Flex* m_contentHeader = nullptr;
  Flex* m_contentHeaderActions = nullptr;
  Label* m_contentTitle = nullptr;
  Label* m_contentSubtitle = nullptr;
  // Where Share network goes back to: the page it was opened from.
  TabId m_shareBack = TabId::DetailWifi;
  TabId m_hotspotBack = TabId::DetailWifi;
  // Returns from a detail page to the quick sheet.
  Button* m_backButton = nullptr;
  Flex* m_tabBodies = nullptr;
  std::array<Flex*, kTabCount> m_tabContainers{};
  std::array<Flex*, kTabCount> m_tabHeaderActions{};
  TabId m_activeTab = TabId::Quick;
  // §7.4: the tile title flies into the detail header; the overlay carries it while the real title waits.
  struct TitleIdle {};
  // The overlay sits on the tile title until the header has its place after the next layout.
  struct TitleWaiting {
    Label* overlay = nullptr;
    float fromX = 0.0F;
    float fromY = 0.0F;
    float fromSize = 0.0F;
    float fromLine = 0.0F;
    int waitedFrames = 0;
  };
  struct TitleFlying {
    Label* overlay = nullptr;
    AnimationManager::Id animation = 0;
  };
  std::variant<TitleIdle, TitleWaiting, TitleFlying> m_titleMove;
  void beginTitleMove(Label& source);
  void runTitleMove();
  void endTitleMove();
  ConfigService* m_config = nullptr;
  MprisService* m_mpris = nullptr;
  NotificationManager* m_notificationManager = nullptr;
  DependencyService* m_dependencies = nullptr;
  bool m_mprisRefreshScheduled = false;
  std::chrono::steady_clock::time_point m_lastMprisRefreshAt;
  struct TabTransition {
    TabId outgoing = TabId::Quick;
    int direction = 1;
    // Quick to a detail page or back: parallax (P12 deeper level) instead of a side-by-side slide.
    bool deeper = false;
    float progress = 0.0F;
    AnimationManager::Id animation = 0;
    // Rulebook 7.4 Morph: the outgoing face fades out and shrinks at once (progress); the incoming face fades in and
    // grows after face_gate of the sheet clip's travel (inProgress).
    bool faces = false;
    float inProgress = 0.0F;
    AnimationManager::Id gate = 0;
    AnimationManager::Id incoming = 0;
  };
  // Set while the outgoing and the active tab body move; stopTabTransition is the only way back to unset.
  std::optional<TabTransition> m_tabTransition;
  bool m_firstOpenAfterCreate = false;
  std::optional<CalendarPage::Navigation> m_calendarNavigationAtRetarget;
  bool m_openedOnDetail = false;
  // Back from a detail page: the sheet collapses into its tile before the quick page shows (proto closeDetail).
  enum class DetailExit : std::uint8_t { None, Collapsing };
  DetailExit m_detailExit = DetailExit::None;
  TabId m_detailExitFrom = TabId::Quick;
  bool beginDetailExit(TabId from);
  void finishDetailExit(const Node* tile);
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
