#include "shell/control_center/detail/detail_pages.h"
#include "shell/control_center/detail/wifi_other_form.h"
#include "shell/control_center/shortcut_registry.h"
#include "shell/control_center/clock_time.h"
#include "shell/control_center/shortcut_services.h"
#include "dbus/mpris/mpris_art.h"
#include "dbus/mpris/mpris_service.h"
#include "compositors/compositor_platform.h"
#include "ipc/ipc_service.h"
#include "net/uri.h"
#include "util/parse_number.h"
#include "util/secure_wipe.h"
#include "util/string_utils.h"
#include "time/time_format.h"
#include "system/app_identity.h"
#include "system/brightness_service.h"
#include "system/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "system/easyeffects_service.h"
#include "system/gamma_service.h"
#include "system/format_units.h"
#include "system/media_player_open.h"
#include "dbus/mpris/native_player_present.h"
#include "system/screen_time_service.h"
#include "system/system_monitor_service.h"
#include "ui/controls/countdown_ring.h"

#include "clipboard/clipboard_service.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/bluetooth/bluetooth_uuid_names.h"
#include "dbus/link/link_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_display.h"
#include "dbus/network/nm_hotspot.h"
#include "dbus/power/power_profiles_service.h"
#include "dbus/upower/upower_service.h"
#include "config/config_service.h"
#include "i18n/i18n.h"
#include "idle/idle_inhibitor.h"
#include "notification/notification_manager.h"
#include "pipewire/audio_route_selection.h"
#include "pipewire/pipewire_service.h"
#include "shell/control_center/bluetooth_glyph.h"
#include "shell/panel/panel_button_style.h"
#include "render/core/color.h"
#include "shell/notification_center/notification_reply_field.h"
#include "shell/notification_center/quiet_menu.h"
#include "shell/control_center/charge_limit.h"
#include "shell/control_center/battery_reading.h"
#include "ui/controls/progress_bar.h"
#include "ui/controls/slider.h"
#include "shell/phone/phone_state.h"
#include "shell/live_activity/live_activity.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/toggle.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/qr_image.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <ctime>
#include <format>
#include <map>
#include <ranges>
#include <string>
#include <vector>

namespace control_center {

  namespace {

    constexpr std::size_t kCollapsedRows = 5; // rulebook 9.16: lists show 5 rows, then "Show all"
    constexpr auto kPendingTimeout = std::chrono::seconds(6);

    std::string tr(const char* key) { return i18n::tr(key); }

    void openSettings(std::string page) { PanelManager::instance().openSettingsWindow(std::move(page), true); }

    std::string percent(float value) { return std::format("{}%", static_cast<int>(std::lround(value * 100.0F))); }

    std::unique_ptr<Flex> headerToggle(Toggle*& out, bool checked, float scale, std::function<void(bool)> onChange) {
      return ui::row(
          {.align = FlexAlign::Center, .gap = Style::spaceSm * scale},
          ui::toggle({
              .out = &out,
              .checkedImmediate = checked,
              .toggleSize = ToggleSize::Medium,
              .scale = scale,
              .onChange = std::move(onChange),
          })
      );
    }

    bool wirelessConnected(const NetworkState& state) {
      return state.kind == NetworkConnectivity::Wireless && state.connected && !state.ssid.empty();
    }

    const AccessPointInfo* activeAccessPoint(const INetworkService& network) {
      const std::string& ssid = network.state().ssid;
      for (const AccessPointInfo& ap : network.accessPoints()) {
        if (ap.active && (ssid.empty() || ap.ssid == ssid)) {
          return &ap;
        }
      }
      return nullptr;
    }

    // A code can carry an open or a personal network; an enterprise one has no key to share.
    bool canShare(const INetworkService* network) {
      if (network == nullptr || !network->available() || !wirelessConnected(network->state())) {
        return false;
      }
      const AccessPointInfo* active = activeAccessPoint(*network);
      return active == nullptr || !active->isEnterprise();
    }

    bool enterpriseSecurity(const std::string& security) {
      return security == "wpa-eap" || security == "wpa-eap-suite-b-192" || security == "ieee8021x";
    }

    // "Connected · 5 GHz · Secured": band from the associated BSS frequency.
    std::string connectionStatus(const NetworkState& state, bool secured) {
      if (state.resolving) {
        return tr("control-center.quick.connecting");
      }
      std::string status = tr("control-center.detail.wifi.status-connected");
      if (state.frequencyMhz >= 5925) {
        status += " · 6 GHz";
      } else if (state.frequencyMhz >= 4900) {
        status += " · 5 GHz";
      } else if (state.frequencyMhz > 0) {
        status += " · 2.4 GHz";
      }
      if (secured) {
        status += " · " + tr("control-center.detail.wifi.secured");
      }
      return status;
    }

    std::string hotspotStatus(const NmHotspot& hotspot, const INetworkService* network) {
      switch (hotspot.state()) {
      case HotspotState::Activating:
        return tr("control-center.detail.hotspot.status-starting");
      case HotspotState::Deactivating:
        return tr("control-center.detail.hotspot.status-stopping");
      case HotspotState::Off:
        return tr("control-center.detail.hotspot.status-off");
      case HotspotState::On:
        break;
      }
      if (hotspot.turnsOffWifi()) {
        return tr("control-center.detail.hotspot.status-on-turns-off-wifi");
      }
      if (network != nullptr && network->available() && wirelessConnected(network->state())) {
        return tr("control-center.detail.hotspot.status-on-beside-wifi");
      }
      return tr("control-center.detail.hotspot.status-on");
    }

    std::shared_ptr<const NotificationImageData> qrPixels(const qr_image::Image& image) {
      auto data = std::make_shared<NotificationImageData>();
      data->width = image.side;
      data->height = image.side;
      data->rowStride = image.side * 4;
      data->bitsPerSample = 8;
      data->channels = 4;
      data->data = image.rgba;
      return data;
    }

    // The white card a join code sits on.
    std::unique_ptr<Flex> paperCard(FlexDirection direction, float padding, float scale) {
      auto card = std::make_unique<Flex>();
      card->setDirection(direction);
      card->setAlign(FlexAlign::Center);
      card->setPadding(padding * scale);
      card->setRadius(Style::scaledRadius(Tokens::componentShareQrRadius, scale));
      card->setFill(fixedColorSpec(rgbHex(qr_image::kPaperRgb)));
      return card;
    }

    // `side` is the code's drawn size before the content scale.
    std::unique_ptr<Image> qrImage(Image*& out, float side, float scale) {
      auto image = std::make_unique<Image>();
      image->setFit(ImageFit::Contain);
      image->setSize(side * scale, side * scale);
      out = image.get();
      return image;
    }

    void copyWithToast(ClipboardService* clipboard, const std::function<void(std::string)>& showToast,
                       const std::string& value) {
      if (clipboard == nullptr || !clipboard->copyText(value)) {
        return;
      }
      if (showToast) {
        showToast(tr("launcher.clipboard.copied-toast"));
      }
    }

  } // namespace

  // ---- Wi-Fi ----

  bool WifiDetailPage::available() const { return m_network != nullptr && m_network->available(); }

  std::unique_ptr<Flex> WifiDetailPage::createHeaderActions() {
    return headerToggle(m_toggle, available() && m_network->state().wirelessEnabled, contentScale(), [this](bool on) {
      if (!available()) {
        return;
      }
      m_pendingEnabled = on;
      m_pendingSince = std::chrono::steady_clock::now();
      const auto ticket = m_toggleRequest.begin();
      m_network->setWirelessEnabled(on, [this, alive = std::weak_ptr<int>(m_lifetime), ticket](bool success) {
        if (!alive.expired() && m_toggleRequest.current(ticket) && !success) {
          m_pendingEnabled.reset();
          sync();
        }
      });
    });
  }

  bool WifiDetailPage::deferRebuild() const {
    return m_password != nullptr
        && (!m_password->value().empty() || PanelManager::instance().inputDispatcher().focusedArea() == m_password->inputArea());
  }

  void WifiDetailPage::releaseControls() {
    m_toggle = nullptr;
    m_password = nullptr;
  }

  void WifiDetailPage::setActive(bool active) {
    if (active && !m_active && available()) {
      m_network->requestScan();
    }
    m_active = active;
    if (!active) {
      m_passwordSsid.clear();
      m_error.clear();
    }
  }

  void WifiDetailPage::sync() {
    if (m_toggle == nullptr) {
      return;
    }
    m_toggle->setEnabled(available());
    const bool enabled = available() && m_network->state().wirelessEnabled;
    if (m_pendingEnabled.has_value()) {
      if (*m_pendingEnabled == enabled || std::chrono::steady_clock::now() - m_pendingSince > kPendingTimeout) {
        m_pendingEnabled.reset();
      } else {
        return;
      }
    }
    m_toggle->setChecked(enabled);
  }

  std::string WifiDetailPage::structureKey() const {
    if (!available()) {
      return "unavailable";
    }
    const NetworkState& state = m_network->state();
    std::string key = std::format("{}|{}|{}|{}|{}|{}|{}|{}", state.wirelessEnabled, state.resolving, state.ssid,
                                  m_showAll, m_passwordSsid, m_error, state.ipv4, state.frequencyMhz);
    key += std::format("|{}:{}:{}:{}:{}", static_cast<int>(state.kind), state.connected,
                       m_network->canActivateWiredConnection(), canShare(m_network),
                       m_hotspot != nullptr ? std::format("{}:{}:{}", static_cast<int>(m_hotspot->state()),
                                                          m_hotspot->lastError(), m_hotspot->turnsOffWifi())
                                            : std::string());
    if (state.joinFailure.has_value()) {
      key += std::format("|{}:{}", state.joinFailure->ssid, static_cast<int>(state.joinFailure->kind));
    }
    if (state.wirelessEnabled) {
      for (const AccessPointInfo& ap : m_network->accessPoints()) {
        key += std::format("|{}:{}:{}:{}:{}", ap.ssid, network_display::wifiSignalBand(ap.strength), ap.secured,
                           ap.active, m_network->hasSavedConnection(ap.ssid));
      }
    }
    return key;
  }

  void WifiDetailPage::build() {
    m_password = nullptr;
    if (!available()) {
      addEmpty("wifi-off", tr("control-center.detail.wifi.unavailable"), tr("control-center.detail.wifi.unavailable-body"));
      return;
    }
    buildWireless();
    addLinks();
  }

  void WifiDetailPage::addLinks() {
    const NetworkState& state = m_network->state();
    const bool wired = state.kind == NetworkConnectivity::Wired && state.connected;
    if (!wired && !m_network->canActivateWiredConnection() && m_hotspot == nullptr) {
      return;
    }
    if (m_hotspot != nullptr && !m_hotspot->lastError().empty()) {
      addError(m_hotspot->lastError(), [this] {
        (void)m_hotspot->setEnabled(m_hotspot->requestedOn());
        requestRebuild();
      });
    }
    Flex* card = addGroup();
    if (m_hotspot != nullptr) {
      DetailRow row;
      row.glyph = "access-point";
      row.title = tr("control-center.detail.wifi.hotspot");
      row.secondary = !m_hotspot->active() && m_hotspot->turnsOffWifi()
                          ? tr("control-center.detail.wifi.hotspot-turns-off-wifi")
                          : hotspotStatus(*m_hotspot, m_network);
      row.trailingGlyphs = {Style::rtl() ? "chevron-left" : "chevron-right"};
      row.onClick = m_openHotspot;
      addRow(*card, row);
    }
    if (wired || m_network->canActivateWiredConnection()) {
      DetailRow row;
      row.glyph = wired ? "ethernet" : "ethernet-off";
      row.title = tr("control-center.network.ethernet");
      row.trailing = tr(wired ? "control-center.network.connected" : "control-center.network.not-connected");
      if (wired && !state.ipv4.empty()) {
        row.secondary = state.ipv4;
      }
      row.selected = wired;
      row.onClick = [this] {
        const NetworkState& now = m_network->state();
        if (now.kind == NetworkConnectivity::Wired && now.connected) {
          if (!m_network->deactivateWiredConnection()) {
            m_error = i18n::tr("control-center.detail.wifi.disconnect-failed", "name",
                               tr("control-center.network.ethernet"));
          }
        } else if (!m_network->activateWiredConnection()) {
          m_error = i18n::tr("control-center.detail.wifi.connect-failed", "ssid", tr("control-center.network.ethernet"));
        }
        requestRebuild();
      };
      addRow(*card, row);
    }
  }

  void WifiDetailPage::buildWireless() {
    const NetworkState& state = m_network->state();
    if (!state.wirelessEnabled) {
      addEmpty("wifi-off", tr("control-center.detail.wifi.off"), tr("control-center.detail.wifi.off-body"));
      return;
    }
    if (!m_error.empty()) {
      addError(m_error, [this] {
        m_error.clear();
        requestRebuild();
      });
    }

    std::vector<AccessPointInfo> aps = m_network->accessPoints();
    // Active first, then by signal band and name: the raw percent would reshuffle rows on every scan.
    std::ranges::sort(aps, [](const AccessPointInfo& a, const AccessPointInfo& b) {
      if (a.active != b.active) {
        return a.active;
      }
      const int bandA = network_display::wifiSignalBand(a.strength);
      const int bandB = network_display::wifiSignalBand(b.strength);
      return bandA != bandB ? bandA > bandB : a.ssid < b.ssid;
    });

    if (!aps.empty() && aps.front().active) {
      const AccessPointInfo& active = aps.front();
      Flex* card = addDeviceGroup(tr("control-center.detail.wifi.connected"));
      DetailRow row;
      row.glyph = network_display::wifiGlyphForSignal(active.strength);
      row.title = active.ssid;
      row.secondary = connectionStatus(state, active.secured);
      row.selected = true;
      if (canShare(m_network)) {
        row.icons.push_back({.glyph = "qrcode", .tooltip = tr("control-center.detail.wifi.share"), .onClick = m_openShare});
      }
      row.action = tr("control-center.detail.wifi.disconnect");
      row.onAction = [this] {
        m_network->disconnect();
        requestRebuild();
      };
      addRow(*card, row);
      if (!state.ipv4.empty()) {
        DetailRow ip;
        ip.title = tr("control-center.detail.wifi.ip-address");
        ip.trailing = state.ipv4;
        addRow(*card, ip);
      }
      DetailRow details;
      details.title = tr("control-center.detail.wifi.network-details");
      details.trailingGlyphs = {Style::rtl() ? "chevron-left" : "chevron-right"};
      details.onClick = m_openNetworkDetails;
      addRow(*card, details);
    }

    std::vector<const AccessPointInfo*> known;
    std::vector<const AccessPointInfo*> others;
    for (const AccessPointInfo& ap : aps) {
      if (!ap.active) {
        (m_network->hasSavedConnection(ap.ssid) ? known : others).push_back(&ap);
      }
    }
    if (known.empty() && others.empty()) {
      if (aps.empty()) {
        addEmpty("wifi", tr("control-center.detail.wifi.none"), "");
      }
      return;
    }
    const auto addAccessPoint = [this](Flex* card, const AccessPointInfo ap) {
      const bool saved = m_network->hasSavedConnection(ap.ssid);
      DetailRow row;
      row.glyph = network_display::wifiGlyphForSignal(ap.strength);
      row.title = ap.ssid;
      const bool signIn = network_sign_in::EnterpriseSignIn::needsSheet(*m_network, ap);
      if (signIn) {
        row.secondary = tr("control-center.detail.wifi.sign-in");
      }
      if (ap.secured) {
        row.trailingGlyphs.push_back("lock");
      }
      row.onClick = [this, ap, saved, signIn] {
        m_error.clear();
        if (signIn) {
          m_openSignIn(ap);
          return;
        }
        if (ap.requiresCredentials() && !saved) {
          m_passwordSsid = m_passwordSsid == ap.ssid ? std::string{} : ap.ssid;
        } else if (!m_network->activateAccessPoint(ap)) {
          m_error = i18n::tr("control-center.detail.wifi.connect-failed", "ssid", ap.ssid);
        }
        requestRebuild();
      };
      addRow(*card, row);
      if (m_passwordSsid != ap.ssid) {
        return;
      }
      const float s = contentScale();
      auto form = std::make_unique<Flex>();
      form->setDirection(FlexDirection::Horizontal);
      form->setAlign(FlexAlign::Center);
      form->setGap(Tokens::spaceP8 * s);
      form->setPadding(Tokens::spaceP4 * s, Tokens::componentListRowInset * s, Tokens::spaceP8 * s,
                       Tokens::componentListRowInset * s);
      const auto join = [this, ap](const std::string& psk) {
        if (psk.empty()) {
          return;
        }
        m_passwordSsid.clear();
        if (!m_network->activateAccessPoint(ap, psk)) {
          m_error = i18n::tr("control-center.detail.wifi.connect-failed", "ssid", ap.ssid);
        }
        requestRebuild();
      };
      form->addChild(ui::input({
          .out = &m_password,
          .placeholder = tr("control-center.network.password"),
          .controlHeight = Tokens::componentFieldHeight * s,
          .passwordMode = true,
          .surfaceOpacity = panelCardOpacity(),
          .surfaceRole = ColorRole::Fill2,
          .flexGrow = 1.0F,
          .onSubmit = join,
      }));
      // Field and button share the row's height and the r 8 of the rows around them.
      m_password->setFrameRadius(Style::scaledRadius(Tokens::componentFieldRadius, s));
      auto joinButton = std::make_unique<Button>();
      joinButton->setVariant(ButtonVariant::Primary);
      joinButton->setText(tr("control-center.network.join"));
      joinButton->setControlHeight(Tokens::componentFieldHeight * s);
      joinButton->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
      joinButton->setPadding(0.0F, Tokens::componentButtonInsetM * s, 0.0F, Tokens::componentButtonInsetM * s);
      joinButton->setOnClick([this, join] {
        if (m_password != nullptr) {
          join(m_password->value());
        }
      });
      form->addChild(std::move(joinButton));
      card->addChild(std::move(form));
    };
    if (!known.empty()) {
      Flex* card = addDeviceGroup(tr("control-center.detail.wifi.known-networks"));
      for (const AccessPointInfo* ap : known) {
        addAccessPoint(card, *ap);
      }
    }
    if (others.empty()) {
      return;
    }
    Flex* card = addDeviceGroup(tr("control-center.detail.wifi.other-networks"));
    const std::size_t shown = m_showAll ? others.size() : std::min(others.size(), kCollapsedRows);
    for (std::size_t i = 0; i < shown; ++i) {
      addAccessPoint(card, *others[i]);
    }
    if (others.size() > kCollapsedRows) {
      addShowAll(*card, m_showAll, [this] {
        m_showAll = !m_showAll;
        requestRebuild();
      });
    }
  }

  std::vector<DetailPage::FooterButton> WifiDetailPage::footerButtons() {
    std::vector<FooterButton> buttons;
    buttons.push_back({tr("control-center.detail.wifi.join-with-qr"), m_openScan, "scan"});
    if (m_network != nullptr && m_network->supportsHiddenJoin()) {
      buttons.push_back({tr("control-center.detail.wifi.other-network"), m_openOtherNetwork});
    }
    buttons.push_back({tr("control-center.detail.wifi.settings"), [] { openSettings("wifi"); }});
    return buttons;
  }

  // ---- Wi-Fi other network ----

  WifiOtherDetailPage::~WifiOtherDetailPage() { util::secureWipe(m_psk); }

  std::string WifiOtherDetailPage::headerSubtitle() const { return tr("control-center.detail.wifi.other-subtitle"); }

  bool WifiOtherDetailPage::available() const { return m_network != nullptr && m_network->available(); }

  bool WifiOtherDetailPage::canJoin() const { return available() && hiddenJoinEnabled(m_ssid, m_security, m_psk); }

  void WifiOtherDetailPage::resetForm() {
    m_ssid.clear();
    util::secureWipe(m_psk);
    m_error.clear();
    m_security = INetworkService::HiddenSecurity::Password;
    if (m_nameInput != nullptr) {
      m_nameInput->setValue("");
    }
    if (m_passwordInput != nullptr) {
      m_passwordInput->setValue("");
    }
  }

  void WifiOtherDetailPage::setActive(bool active) {
    if (active == m_active) {
      return;
    }
    m_active = active;
    resetForm();
    m_focusPending = active;
    if (active) {
      requestRebuild();
    }
  }

  void WifiOtherDetailPage::releaseControls() {
    m_nameInput = nullptr;
    m_passwordInput = nullptr;
    m_joinButton = nullptr;
  }

  std::string WifiOtherDetailPage::structureKey() const {
    return std::format("{}|{}|{}", available(), static_cast<int>(m_security), m_error);
  }

  void WifiOtherDetailPage::sync() {
    if (m_focusPending && m_nameInput != nullptr && m_nameInput->inputArea() != nullptr) {
      m_focusPending = false;
      PanelManager::instance().inputDispatcher().setFocus(m_nameInput->inputArea());
    }
  }

  void WifiOtherDetailPage::join() {
    if (!canJoin()) {
      return;
    }
    if (!m_network->joinHiddenNetwork(m_ssid, m_security, m_psk)) {
      m_error = i18n::tr("control-center.detail.wifi.connect-failed", "ssid", m_ssid);
      requestRebuild();
      return;
    }
    resetForm();
    if (m_back) {
      m_back();
    }
  }

  void WifiOtherDetailPage::build() {
    m_nameInput = nullptr;
    m_passwordInput = nullptr;
    m_joinButton = nullptr;
    if (!available()) {
      addEmpty("wifi-off", tr("control-center.detail.wifi.unavailable"), tr("control-center.detail.wifi.unavailable-body"));
      return;
    }
    const float s = contentScale();
    if (!m_error.empty()) {
      addError(m_error, [this] { join(); });
    }
    const auto updateJoin = [this] {
      if (m_joinButton != nullptr) {
        m_joinButton->setEnabled(canJoin());
      }
    };
    const auto field = [this, s](Input*& out, std::string caption, bool password, const std::string& value,
                                 std::function<void(const std::string&)> onChange,
                                 std::function<void(const std::string&)> onSubmit) {
      auto input = ui::input({
          .out = &out,
          .value = value,
          .caption = std::move(caption),
          .controlHeight = Tokens::componentFieldCaptionedHeight * s,
          .passwordMode = password,
          .surfaceOpacity = panelCardOpacity(),
          .surfaceRole = ColorRole::Fill2,
          .onChange = std::move(onChange),
          .onSubmit = std::move(onSubmit),
      });
      out->setFrameRadius(Style::scaledRadius(Tokens::componentFieldCaptionedRadius, s));
      return input;
    };

    auto column = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
    column->addChild(field(
        m_nameInput, tr("control-center.detail.wifi.network-name"), false, m_ssid,
        [this, updateJoin](const std::string& text) {
          m_ssid = text;
          updateJoin();
        },
        nullptr
    ));
    column->addChild(ui::row(
        {.align = FlexAlign::Center},
        ui::segmented({
            .options =
                std::vector<ui::SegmentedOption>{
                    ui::SegmentedOption{.label = tr("control-center.detail.wifi.security-open")},
                    ui::SegmentedOption{.label = tr("control-center.network.password"), .glyph = "lock"},
                },
            .selectedIndex = m_security == INetworkService::HiddenSecurity::Open ? 0U : 1U,
            .scale = s,
            .onChange =
                [this](std::size_t index) {
                  m_security = index == 0 ? INetworkService::HiddenSecurity::Open
                                          : INetworkService::HiddenSecurity::Password;
                  requestRebuild();
                },
        })
    ));
    if (m_security == INetworkService::HiddenSecurity::Password) {
      column->addChild(field(
          m_passwordInput, tr("control-center.network.password"), true, m_psk,
          [this, updateJoin](const std::string& text) {
            util::secureWipe(m_psk);
            m_psk = text;
            updateJoin();
          },
          [this](const std::string&) { join(); }
      ));
    }

    const auto button = [s](Button*& out, std::string text, ButtonVariant variant, std::function<void()> onClick) {
      auto b = std::make_unique<Button>();
      out = b.get();
      b->setVariant(variant);
      b->setText(std::move(text));
      b->setControlHeight(Tokens::componentFieldHeight * s);
      b->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
      b->setPadding(0.0F, Tokens::componentButtonInsetM * s, 0.0F, Tokens::componentButtonInsetM * s);
      b->setOnClick(std::move(onClick));
      return b;
    };
    auto actions = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::componentButtonGap * s});
    Button* cancel = nullptr;
    actions->addChild(button(cancel, tr("control-center.detail.wifi.cancel"), ButtonVariant::Default, [this] {
      if (m_back) {
        m_back();
      }
    }));
    actions->addChild(button(m_joinButton, tr("control-center.network.join"), ButtonVariant::Primary, [this] { join(); }));
    m_joinButton->setEnabled(canJoin());
    column->addChild(std::move(actions));
    addBlock(std::move(column));
  }

  // ---- Wi-Fi sign in ----

  WifiSignInDetailPage::WifiSignInDetailPage(INetworkService* network, std::function<void()> back)
      : m_network(network),
        m_signIn(network, {.changed = [this] { requestRebuild(); }, .cancel = back, .joined = back}) {}

  bool WifiSignInDetailPage::available() const { return m_network != nullptr && m_network->available(); }

  void WifiSignInDetailPage::open(const AccessPointInfo& ap) {
    m_signIn.open(ap);
    requestRebuild();
  }

  void WifiSignInDetailPage::open(const AccessPointInfo& ap, const network_sign_in::EnterpriseSignIn::Prefill& prefill) {
    m_signIn.open(ap, prefill);
    requestRebuild();
  }

  void WifiSignInDetailPage::setActive(bool active) {
    if (!active) {
      m_signIn.close();
    }
  }

  std::string WifiSignInDetailPage::headerTitle() const {
    if (!m_signIn.isOpen()) {
      return tr("control-center.sign-in.title-fallback");
    }
    return i18n::tr("control-center.sign-in.title", "ssid", m_signIn.ssid());
  }

  std::string WifiSignInDetailPage::headerSubtitle() const { return m_signIn.isOpen() ? m_signIn.subtitle() : std::string{}; }

  std::string WifiSignInDetailPage::structureKey() const {
    return std::format("{}|{}", available(), m_signIn.isOpen() ? m_signIn.structureKey() : std::string{});
  }

  void WifiSignInDetailPage::releaseControls() { m_signIn.releaseControls(); }

  void WifiSignInDetailPage::build() {
    m_signIn.releaseControls();
    if (!available()) {
      addEmpty("wifi-off", tr("control-center.detail.wifi.unavailable"), tr("control-center.detail.wifi.unavailable-body"));
      return;
    }
    if (m_signIn.isOpen()) {
      addBlock(m_signIn.build({.scale = contentScale(), .surfaceOpacity = panelCardOpacity()}));
    }
  }

  void WifiSignInDetailPage::sync() {
    m_signIn.update();
    if (Input* target = m_signIn.takeFocusTarget(); target != nullptr) {
      PanelManager::instance().inputDispatcher().setFocus(target->inputArea());
    }
  }

  // ---- Wi-Fi network details ----

  namespace {

    std::string securityLabel(const std::string& security) {
      static constexpr std::array<std::pair<std::string_view, const char*>, 10> kLabels{{
          {"open", "control-center.detail.wifi.security-open"},
          {"wep", "control-center.detail.wifi.security-wep"},
          {"none", "control-center.detail.wifi.security-wep"},
          {"wpa-psk", "control-center.detail.wifi.security-wpa-psk"},
          {"psk", "control-center.detail.wifi.security-psk"},
          {"sae", "control-center.detail.wifi.security-sae"},
          {"owe", "control-center.detail.wifi.security-owe"},
          {"wpa-eap", "control-center.detail.wifi.security-wpa-eap"},
          {"wpa-eap-suite-b-192", "control-center.detail.wifi.security-wpa-eap-suite-b-192"},
          {"ieee8021x", "control-center.detail.wifi.security-802-1x"},
      }};
      for (const auto& [value, key] : kLabels) {
        if (security == value) {
          return tr(key);
        }
      }
      return security;
    }

    std::string joinList(const std::vector<std::string>& items) {
      std::string out;
      for (const std::string& item : items) {
        if (!out.empty()) {
          out += ", ";
        }
        out += item;
      }
      return out;
    }

    std::string addressText(const IpAddressInfo& address) {
      return address.prefix > 0 ? std::format("{}/{}", address.address, address.prefix) : address.address;
    }

  } // namespace

  bool WifiNetworkDetailPage::available() const { return m_network != nullptr && m_network->available(); }

  std::string WifiNetworkDetailPage::headerTitle() const {
    if (available() && !m_network->state().ssid.empty()) {
      return m_network->state().ssid;
    }
    return tr("control-center.detail.wifi.details-title");
  }

  std::string WifiNetworkDetailPage::headerSubtitle() const {
    if (!available() || !wirelessConnected(m_network->state())) {
      return {};
    }
    const AccessPointInfo* active = activeAccessPoint(*m_network);
    return connectionStatus(m_network->state(), active != nullptr && active->secured);
  }

  std::unique_ptr<Flex> WifiNetworkDetailPage::createHeaderActions() {
    const float s = contentScale();
    auto row = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * s});
    auto share = std::make_unique<Button>();
    share->setVariant(ButtonVariant::Default);
    share->setGlyph("qrcode");
    share->setGlyphSize(Tokens::sizeSymbol * s);
    share->setText(tr("control-center.detail.wifi.share"));
    share->setFontSize(Tokens::typeFootnote.size * s);
    share->setControlHeight(Tokens::sizeControlM * s);
    share->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
    share->setPadding(0.0F, Tokens::componentButtonInsetS * s, 0.0F, Tokens::componentButtonInsetS * s);
    share->setOnClick(m_openShare);
    m_share = share.get();
    row->addChild(std::move(share));
    return row;
  }

  std::string WifiNetworkDetailPage::stateSignature() const {
    const NetworkState& state = m_network->state();
    return std::format("{}|{}|{}|{}|{}|{}|{}", static_cast<int>(state.kind), state.connected, state.resolving,
                       state.ssid, state.ipv4, state.frequencyMhz, state.interfaceName);
  }

  void WifiNetworkDetailPage::setActive(bool active) {
    m_active = active;
    m_requestedSignature.clear();
    if (!active) {
      ++m_generation;
      m_details.reset();
      m_detailsSsid.clear();
    }
  }

  void WifiNetworkDetailPage::requestDetails() {
    const NetworkState& state = m_network->state();
    const std::uint64_t generation = ++m_generation;
    if (state.kind != NetworkConnectivity::Wireless || !state.connected || state.ssid.empty()) {
      m_details.reset();
      m_detailsSsid.clear();
      return;
    }
    if (m_detailsSsid != state.ssid) {
      m_details.reset();
      m_detailsSsid = state.ssid;
    }
    m_network->requestConnectionDetails(
        [this, generation, lifetime = std::weak_ptr<int>(m_lifetime)](std::optional<ConnectionDetails> details) {
          if (lifetime.expired() || generation != m_generation) {
            return;
          }
          m_details = std::move(details);
          requestRebuild();
        }
    );
  }

  void WifiNetworkDetailPage::sync() {
    if (m_share != nullptr) {
      const bool shareable = canShare(m_network) && !(m_details.has_value() && enterpriseSecurity(m_details->security));
      if (m_share->visible() != shareable) {
        m_share->setVisible(shareable);
        PanelManager::instance().requestLayout();
      }
    }
    if (!m_active || !available()) {
      return;
    }
    if (const std::string signature = stateSignature(); signature != m_requestedSignature) {
      m_requestedSignature = signature;
      requestDetails();
    }
  }

  std::string WifiNetworkDetailPage::structureKey() const {
    if (!available()) {
      return "unavailable";
    }
    return std::format("{}|{}|{}", stateSignature(), m_network->supportsAutoconnect(),
                       m_network->hasSavedConnection(m_network->state().ssid));
  }

  void WifiNetworkDetailPage::copy(const std::string& value) { copyWithToast(m_clipboard, m_showToast, value); }

  void WifiNetworkDetailPage::addValueRow(Flex& card, std::string title, std::string value, bool wide) {
    if (value.empty()) {
      return;
    }
    DetailRow row;
    row.title = std::move(title);
    (wide ? row.secondary : row.trailing) = value;
    row.onClick = [this, value = std::move(value)] { copy(value); };
    addRow(card, row);
  }

  void WifiNetworkDetailPage::build() {
    if (!available()) {
      addEmpty("wifi-off", tr("control-center.detail.wifi.unavailable"), tr("control-center.detail.wifi.unavailable-body"));
      return;
    }
    const NetworkState& state = m_network->state();
    if (state.kind != NetworkConnectivity::Wireless || !state.connected || state.ssid.empty()) {
      addEmpty("wifi-off", tr("control-center.network.not-connected"), tr("control-center.detail.wifi.details-empty-body"));
      return;
    }

    const ConnectionDetails* details = m_details.has_value() ? &*m_details : nullptr;
    const std::string ssid = state.ssid;

    if (details != nullptr && details->autoconnect.has_value() && m_network->supportsAutoconnect()) {
      Flex* card = addDeviceGroup();
      DetailRow row;
      row.title = tr("control-center.detail.wifi.autoconnect");
      row.toggle = *details->autoconnect;
      row.onToggle = [this, ssid](bool on) {
        if (m_details.has_value()) {
          m_details->autoconnect = on;
        }
        const auto refresh = [this, lifetime = std::weak_ptr<int>(m_lifetime)] {
          if (!lifetime.expired()) {
            m_requestedSignature.clear();
          }
        };
        if (!m_network->setAutoconnect(ssid, on, [refresh](bool) { refresh(); })) {
          refresh();
        }
      };
      addRow(*card, row);
    }

    Flex* card = addDeviceGroup();
    {
      DetailRow row;
      row.title = tr("control-center.detail.wifi.status");
      row.trailing = state.resolving ? tr("control-center.quick.connecting") : tr("control-center.detail.wifi.status-connected");
      addRow(*card, row);
    }
    if (details != nullptr && !details->ipv4.empty()) {
      addValueRow(*card, tr("control-center.detail.wifi.ip-address"), addressText(details->ipv4.front()));
    } else {
      addValueRow(*card, tr("control-center.detail.wifi.ip-address"), state.ipv4);
    }
    if (details != nullptr) {
      for (const IpAddressInfo& address : details->ipv6) {
        addValueRow(*card, tr("control-center.detail.wifi.ipv6-address"), addressText(address), true);
      }
      addValueRow(*card, tr("control-center.detail.wifi.gateway"), details->gateway);
      addValueRow(*card, tr("control-center.detail.wifi.dns"), joinList(details->dns), true);
    }
    const std::uint32_t frequency = details != nullptr && details->frequencyMhz.has_value() ? *details->frequencyMhz : state.frequencyMhz;
    if (const char* band = network_display::wifiFrequencyBandLabel(frequency); band != nullptr) {
      const std::optional<std::uint32_t> channel = network_display::wifiChannelForFrequency(frequency);
      addValueRow(*card, tr("control-center.detail.wifi.band"),
                  channel.has_value() ? i18n::tr("control-center.detail.wifi.band-channel", "band", band, "channel", *channel)
                                      : std::string(band));
    }
    if (details != nullptr) {
      addValueRow(*card, tr("control-center.detail.wifi.security"), securityLabel(details->security));
      addValueRow(*card, tr("control-center.detail.wifi.mac-address"), details->macAddress);
      if (details->linkSpeedMbps.has_value()) {
        addValueRow(*card, tr("control-center.detail.wifi.link-speed"),
                    i18n::tr("control-center.detail.wifi.link-speed-value", "speed", *details->linkSpeedMbps));
      }
    }

    if (!m_network->hasSavedConnection(ssid)) {
      return;
    }
    const float s = contentScale();
    auto forget = std::make_unique<Button>();
    forget->setVariant(ButtonVariant::Destructive);
    forget->setText(tr("control-center.detail.wifi.forget"));
    forget->setControlHeight(Tokens::componentFieldHeight * s);
    forget->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
    forget->setPadding(0.0F, Tokens::componentButtonInsetM * s, 0.0F, Tokens::componentButtonInsetM * s);
    forget->setOnClick([this, ssid] {
      m_network->forgetSsid(ssid);
      if (m_back) {
        m_back();
      }
    });
    addBlock(std::move(forget));
  }

  // ---- Share network ----

  struct WifiSharePage::View {
    enum class Kind : std::uint8_t { NotConnected, Reading, Unsupported, Open, Saved, Typing };
    Kind kind = Kind::NotConnected;
    std::string ssid;
    std::string psk;     // Saved: the saved password; Typing: the typed one
    std::string payload; // empty: no code to show
  };

  WifiSharePage::View WifiSharePage::view() const {
    using Kind = View::Kind;
    View result;
    if (m_network == nullptr || !m_network->available() || !wirelessConnected(m_network->state())) {
      return result;
    }
    result.ssid = m_network->state().ssid;
    const AccessPointInfo* active = activeAccessPoint(*m_network);
    if (active != nullptr && active->isEnterprise()) {
      result.kind = Kind::Unsupported;
      return result;
    }
    const bool sae = active != nullptr && active->keyManagement == network_manager_security::KeyManagement::Sae;
    const bool openAccessPoint =
        active != nullptr && (!active->secured || active->keyManagement == network_manager_security::KeyManagement::Owe);
    network_qr::Security security = openAccessPoint ? network_qr::Security::Open : m_security;
    const bool profileRead = m_secretReady && m_secretSsid == result.ssid;
    const bool hidden = profileRead && m_hidden;
    if (!openAccessPoint && !profileRead) {
      result.kind = Kind::Reading;
      return result;
    }
    if (security == network_qr::Security::Unsupported) {
      result.kind = Kind::Unsupported;
      return result;
    }
    if (security == network_qr::Security::Open) {
      result.kind = Kind::Open;
      result.payload = network_qr::wifiPayload(result.ssid, security, {}, hidden);
      return result;
    }
    if (sae) {
      security = network_qr::Security::Sae;
    }
    result.kind = m_psk.has_value() ? Kind::Saved : Kind::Typing;
    result.psk = m_psk.has_value() ? *m_psk : m_typed;
    if (!result.psk.empty()) {
      result.payload = network_qr::wifiPayload(result.ssid, security, result.psk, hidden);
    }
    return result;
  }

  std::string WifiSharePage::headerTitle() const {
    if (m_network != nullptr && m_network->available() && wirelessConnected(m_network->state())) {
      return i18n::tr("control-center.detail.wifi.share-title", "ssid", m_network->state().ssid);
    }
    return tr("control-center.detail.wifi.share");
  }

  std::string WifiSharePage::headerSubtitle() const {
    return view().payload.empty() ? std::string() : tr("control-center.detail.wifi.share-subtitle");
  }

  void WifiSharePage::resetTyped() {
    m_typed.clear();
    m_revealed = false;
    if (m_typedInput != nullptr) {
      m_typedInput->setValue("");
      m_typedInput->setPasswordRevealed(false);
    }
    if (m_eye != nullptr) {
      m_eye->setGlyph("eye");
    }
  }

  void WifiSharePage::setActive(bool active) {
    m_active = active;
    ++m_generation;
    m_secretSsid.clear();
    m_secretReady = false;
    m_psk.reset();
    m_security = network_qr::Security::Wpa;
    m_hidden = false;
    resetTyped();
  }

  void WifiSharePage::requestSecret(const std::string& ssid) {
    const std::uint64_t generation = ++m_generation;
    m_secretSsid = ssid;
    m_secretReady = false;
    m_psk.reset();
    m_security = network_qr::Security::Wpa;
    m_hidden = false;
    resetTyped();
    m_network->requestWifiSecret(
        ssid, [this, generation, lifetime = std::weak_ptr<int>(m_lifetime)](
                  std::optional<std::string> psk, network_qr::Security security, bool hidden
              ) {
          if (lifetime.expired() || generation != m_generation) {
            return;
          }
          m_psk = std::move(psk);
          m_security = security;
          m_hidden = hidden;
          m_secretReady = true;
          requestRebuild();
        }
    );
  }

  void WifiSharePage::sync() {
    if (m_active && canShare(m_network)) {
      const std::string& ssid = m_network->state().ssid;
      if (m_secretSsid != ssid) {
        requestSecret(ssid);
      }
    }
    if (m_typedRow != nullptr) {
      const bool typing = view().kind == View::Kind::Typing;
      if (m_typedRow->visible() != typing) {
        m_typedRow->setVisible(typing);
        PanelManager::instance().requestLayout();
      }
    }
  }

  std::unique_ptr<Node> WifiSharePage::createTop() {
    const float s = contentScale();
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .visible = false});
    m_typedRow = row.get();
    row->addChild(ui::input({
        .out = &m_typedInput,
        .placeholder = tr("control-center.detail.wifi.share-password"),
        .controlHeight = Tokens::componentFieldHeight * s,
        .passwordMode = true,
        .surfaceOpacity = panelCardOpacity(),
        .surfaceRole = ColorRole::Fill2,
        .flexGrow = 1.0F,
        .onChange = [this](const std::string& text) {
          m_typed = text;
          PanelManager::instance().refresh();
        },
    }));
    auto eye = std::make_unique<Button>();
    panel_button_style::configureHeaderIconButton(*eye, s);
    eye->setGlyph("eye");
    eye->setTooltip(tr("control-center.detail.wifi.share-show"));
    eye->setOnClick([this] {
      m_revealed = !m_revealed;
      if (m_typedInput != nullptr) {
        m_typedInput->setPasswordRevealed(m_revealed);
      }
      if (m_eye != nullptr) {
        m_eye->setGlyph(m_revealed ? "eye-off" : "eye");
        m_eye->setTooltip(tr(m_revealed ? "control-center.detail.wifi.share-hide" : "control-center.detail.wifi.share-show"));
      }
    });
    m_eye = eye.get();
    row->addChild(std::move(eye));
    return row;
  }

  std::string WifiSharePage::structureKey() const {
    const View current = view();
    return std::format("{}|{}|{}|{}", static_cast<int>(current.kind), current.ssid, current.payload, m_revealed);
  }

  void WifiSharePage::build() {
    using Kind = View::Kind;
    const View current = view();
    const float s = contentScale();
    switch (current.kind) {
    case Kind::NotConnected:
      addEmpty("wifi-off", tr("control-center.network.not-connected"), tr("control-center.detail.wifi.share-not-connected-body"));
      return;
    case Kind::Reading:
      addEmpty("qrcode", tr("control-center.detail.wifi.share-reading"), "");
      return;
    case Kind::Unsupported:
      addEmpty("qrcode", tr("control-center.detail.wifi.share-unsupported"), "");
      return;
    case Kind::Open:
    case Kind::Saved:
    case Kind::Typing:
      break;
    }

    if (current.payload.empty()) {
      auto hint = ui::column({.align = FlexAlign::Stretch, .paddingV = Tokens::spaceP24 * s});
      hint->addChild(ui::label({
          .text = tr("control-center.detail.wifi.share-hint"),
          .fontSize = Tokens::typeFootnote.size * s,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .textAlign = TextAlign::Center,
          .ellipsize = TextEllipsize::End,
      }));
      addBlock(std::move(hint));
      return;
    }
    const auto qr = qr_image::render(current.payload, Tokens::componentShareQrSize * s);
    if (!qr.has_value()) {
      addEmpty("qrcode", tr("control-center.detail.wifi.share-unsupported"), "");
      return;
    }
    auto holder = ui::column({.align = FlexAlign::Center});
    auto card = paperCard(FlexDirection::Vertical, Tokens::componentShareQrPadding, s);
    Image* image = nullptr;
    card->addChild(qrImage(image, Tokens::componentShareQrSize, s));
    bindImage(image, {}, 0, qrPixels(*qr));
    holder->addChild(std::move(card));
    addBlock(std::move(holder));

    if (current.kind != Kind::Saved) {
      return;
    }
    Flex* group = addDeviceGroup();
    DetailRow row;
    row.title = m_revealed ? current.psk : "••••••••••";
    row.monoTitle = true;
    row.secondary = tr("control-center.detail.wifi.share-password");
    row.labelAbove = true;
    row.icons.push_back({.glyph = m_revealed ? "eye-off" : "eye",
                         .tooltip = tr(m_revealed ? "control-center.detail.wifi.share-hide" : "control-center.detail.wifi.share-show"),
                         .onClick = [this] {
                           m_revealed = !m_revealed;
                           requestRebuild();
                         }});
    row.icons.push_back({.glyph = "copy",
                         .tooltip = tr("control-center.detail.wifi.share-copy"),
                         .onClick = [this, psk = current.psk] { copyWithToast(m_clipboard, m_showToast, psk); }});
    addRow(*group, row);
  }

  // ---- Hotspot ----

  std::string HotspotDetailPage::headerSubtitle() const {
    return m_hotspot != nullptr ? hotspotStatus(*m_hotspot, m_network) : std::string();
  }

  std::unique_ptr<Flex> HotspotDetailPage::createHeaderActions() {
    return headerToggle(m_toggle, m_hotspot != nullptr && m_hotspot->active(), contentScale(), [this](bool on) {
      if (m_hotspot != nullptr) {
        (void)m_hotspot->setEnabled(on);
        PanelManager::instance().refresh();
      }
    });
  }

  void HotspotDetailPage::setActive(bool active) {
    m_active = active;
    m_detailsAsked = false;
    m_regenError.clear();
    if (!active) {
      m_tick.stop();
      return;
    }
    m_tick.startRepeating(std::chrono::seconds(5), [this] {
      if (m_hotspot != nullptr) {
        m_hotspot->refreshDetails();
      }
    });
  }

  void HotspotDetailPage::sync() {
    if (m_toggle != nullptr) {
      m_toggle->setVisible(m_hotspot != nullptr);
      if (m_hotspot != nullptr) {
        m_toggle->setEnabled(!m_hotspot->pending());
        m_toggle->setChecked(m_hotspot->active());
      }
    }
    if (m_hotspot == nullptr || !m_active) {
      return;
    }
    const HotspotState state = m_hotspot->state();
    if (!m_detailsAsked || state != m_seenState) {
      m_detailsAsked = true;
      m_seenState = state;
      m_hotspot->refreshDetails();
    }
  }

  std::string HotspotDetailPage::structureKey() const {
    if (m_hotspot == nullptr) {
      return "unavailable";
    }
    std::string key = std::format("{}|{}|{}|{}|{}", static_cast<int>(m_hotspot->state()), m_hotspot->lastError(),
                                  m_hotspot->pending(), m_regenerating, m_regenError);
    if (const auto& credentials = m_hotspot->credentials(); credentials.has_value()) {
      key += std::format("|{}:{}", credentials->ssid, credentials->psk);
    }
    for (const hotspot_clients::Client& client : m_hotspot->clients()) {
      key += std::format("|{}:{}:{}", client.mac, client.ip, client.name.value_or(std::string()));
    }
    return key;
  }

  void HotspotDetailPage::regenerate() {
    if (m_hotspot == nullptr || m_regenerating) {
      return;
    }
    m_regenError.clear();
    m_regenerating = true;
    const bool started = m_hotspot->regeneratePassword(
        [this, lifetime = std::weak_ptr<int>(m_lifetime)](std::optional<std::string> error) {
          if (lifetime.expired()) {
            return;
          }
          m_regenerating = false;
          if (error.has_value()) {
            m_regenError = error->empty() ? tr("control-center.detail.hotspot.password-failed") : *error;
          } else {
            m_hotspot->refreshDetails();
          }
          requestRebuild();
        }
    );
    if (!started) {
      m_regenerating = false;
    }
    requestRebuild();
  }

  void HotspotDetailPage::build() {
    if (m_hotspot == nullptr) {
      addEmpty("access-point", tr("control-center.detail.hotspot.unavailable"),
               tr("control-center.detail.hotspot.unavailable-body"));
      return;
    }
    if (!m_hotspot->lastError().empty()) {
      addError(m_hotspot->lastError(), [this] {
        (void)m_hotspot->setEnabled(m_hotspot->requestedOn());
        requestRebuild();
      });
    }
    switch (m_hotspot->state()) {
    case HotspotState::Off:
      addEmpty("access-point", tr("control-center.detail.hotspot.off"), tr("control-center.detail.hotspot.off-body"));
      return;
    case HotspotState::Activating:
      addEmpty("access-point", tr("control-center.detail.hotspot.starting"), "");
      return;
    case HotspotState::Deactivating:
      addEmpty("access-point", tr("control-center.detail.hotspot.stopping"), "");
      return;
    case HotspotState::On:
      break;
    }
    if (const auto& credentials = m_hotspot->credentials(); credentials.has_value()) {
      addCode(*credentials);
      addPassword(*credentials);
    }
    if (!m_regenError.empty()) {
      addError(m_regenError, [this] { regenerate(); });
    }
    addClients();
  }

  void HotspotDetailPage::addCode(const NmHotspot::Credentials& credentials) {
    const float s = contentScale();
    const ColorSpec ink = fixedColorSpec(rgbHex(qr_image::kInkRgb));
    const ColorSpec inkSecondary = fixedColorSpec(rgbHex(qr_image::kInkSecondaryRgb));
    auto card = paperCard(FlexDirection::Horizontal, Tokens::componentShareQrPaddingSmall, s);
    card->setGap(Tokens::componentShareQrGapSmall * s);
    if (!credentials.psk.empty()) {
      if (const auto qr = qr_image::render(network_qr::wifiPayload(credentials.ssid, network_qr::Security::Wpa,
                                                                  credentials.psk, false),
                                           Tokens::componentShareQrSizeSmall * s);
          qr.has_value()) {
        Image* image = nullptr;
        card->addChild(qrImage(image, Tokens::componentShareQrSizeSmall, s));
        bindImage(image, {}, 0, qrPixels(*qr));
      }
    }
    auto text = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    text->addChild(ui::label({
        .text = credentials.ssid,
        .fontSize = Tokens::typeBody.size * s,
        .fontWeight = static_cast<FontWeight>(Style::glassWeight(600)),
        .color = ink,
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
    }));
    text->addChild(ui::label({
        .text = tr(credentials.psk.empty() ? "control-center.detail.hotspot.no-password"
                                           : "control-center.detail.hotspot.scan-to-join"),
        .fontSize = Tokens::typeFootnote.size * s,
        .color = inkSecondary,
        .maxLines = 2,
        .ellipsize = TextEllipsize::End,
    }));
    card->addChild(std::move(text));
    addBlock(std::move(card));
  }

  void HotspotDetailPage::addPassword(const NmHotspot::Credentials& credentials) {
    if (credentials.psk.empty()) {
      return;
    }
    Flex* group = addDeviceGroup();
    DetailRow row;
    row.secondary = tr("control-center.detail.hotspot.password");
    row.labelAbove = true;
    if (m_regenerating) {
      row.title = tr("control-center.detail.hotspot.password-changing");
    } else {
      row.title = credentials.psk;
      row.monoTitle = true;
    }
    row.icons.push_back({.glyph = "refresh",
                         .tooltip = tr("control-center.detail.hotspot.regenerate"),
                         .enabled = !m_regenerating && !m_hotspot->pending(),
                         .onClick = [this] { regenerate(); }});
    row.icons.push_back({.glyph = "copy",
                         .tooltip = tr("control-center.detail.hotspot.copy"),
                         .enabled = !m_regenerating,
                         .onClick = [this, psk = credentials.psk] { copyWithToast(m_clipboard, m_showToast, psk); }});
    addRow(*group, row);
  }

  void HotspotDetailPage::addClients() {
    const std::vector<hotspot_clients::Client>& clients = m_hotspot->clients();
    Flex* group = addDeviceGroup(i18n::tr("control-center.detail.hotspot.clients", "count", clients.size()));
    if (clients.empty()) {
      DetailRow row;
      row.title = tr("control-center.detail.hotspot.no-clients");
      row.enabled = false;
      addRow(*group, row);
      return;
    }
    for (const hotspot_clients::Client& client : clients) {
      DetailRow row;
      row.glyph = "device-mobile";
      row.title = client.name.has_value() && !client.name->empty() ? *client.name
                                                                   : tr("control-center.detail.hotspot.unknown-device");
      row.secondary = client.ip;
      addRow(*group, row);
    }
  }

  // ---- Bluetooth ----

  std::unique_ptr<Flex> BluetoothDetailPage::createHeaderActions() {
    const bool on = m_bluetooth != nullptr && m_bluetooth->state().powered;
    return headerToggle(m_toggle, on, contentScale(), [this](bool enabled) {
      if (m_bluetooth != nullptr) {
        m_bluetooth->setPowered(enabled);
      }
    });
  }

  void BluetoothDetailPage::stopScan() {
    // Not gated on state().discovering: that turns true only when BlueZ's property change arrives, so a page
    // left right after StartDiscovery would otherwise leave its scan running with nothing to stop it.
    if (m_startedScan && m_bluetooth != nullptr) {
      m_bluetooth->stopDiscovery();
    }
    m_startedScan = false;
  }

  void BluetoothDetailPage::startScan() {
    constexpr auto kRetry = std::chrono::seconds(5);
    const auto now = std::chrono::steady_clock::now();
    if (m_bluetooth == nullptr || m_bluetooth->state().discovering || now - m_scanAttempt < kRetry) {
      return;
    }
    m_scanAttempt = now;
    m_bluetooth->startDiscovery();
    m_startedScan = true;
  }

  void BluetoothDetailPage::setActive(bool active) {
    m_active = active;
    if (!active) {
      stopScan();
      m_showNearby = false;
      m_error.clear();
    }
  }

  void BluetoothDetailPage::onClose() {
    m_active = false;
    stopScan();
    m_showNearby = false;
    DetailPage::onClose();
  }

  void BluetoothDetailPage::sync() {
    if (m_bluetooth == nullptr) {
      return;
    }
    const BluetoothState& state = m_bluetooth->state();
    if (m_toggle != nullptr) {
      // No adapter: no switch at all, the empty state says why (a disabled switch reads as broken).
      m_toggle->setVisible(state.adapterPresent);
      m_toggle->setChecked(state.powered);
    }
    setFooterVisible(state.adapterPresent);
    // The page scans while it is open; BlueZ may end a scan on its own, so the state decides.
    if (m_active && state.adapterPresent && state.powered) {
      startScan();
    } else if (!state.powered) {
      m_startedScan = false;
    }
  }

  std::string BluetoothDetailPage::structureKey() const {
    if (m_bluetooth == nullptr || !m_bluetooth->state().adapterPresent) {
      return "unavailable";
    }
    const BluetoothState& state = m_bluetooth->state();
    std::string key = std::format("{}|{}|{}|{}|{}|{}", state.powered, state.discovering, state.discoverable, m_showNearby,
                                  m_showAllPaired, m_error);
    if (m_agent != nullptr && m_agent->hasPendingRequest()) {
      const BluetoothPairingRequest req = m_agent->pendingRequest();
      key += std::format("|pair:{}:{}:{}:{}", static_cast<int>(req.kind), req.devicePath, req.passkey, req.pin);
    }
    for (const BluetoothDeviceInfo& d : m_bluetooth->devices()) {
      key += std::format("|{}:{}:{}:{}:{}:{}:{}", d.path, d.alias, d.paired, d.connected, d.connecting, d.hasBattery,
                         d.batteryPercent);
    }
    return key;
  }

  bool BluetoothDetailPage::holdsOutput() const {
    return (m_agent != nullptr && m_agent->hasPendingRequest()) || deferRebuild();
  }

  bool BluetoothDetailPage::deferRebuild() const {
    return m_code != nullptr
        && (!m_code->value().empty() || PanelManager::instance().inputDispatcher().focusedArea() == m_code->inputArea());
  }

  // The device's pairing question (.agent/DESIGN.md "Control Center pages", gaps): code to compare, PIN or passkey to
  // type, or a yes/no; it shows while the agent holds a request and this page is open (Pair starts here).
  void BluetoothDetailPage::addPairingPrompt() {
    const BluetoothPairingRequest req = m_agent->pendingRequest();
    std::string alias = req.devicePath;
    for (const BluetoothDeviceInfo& d : m_bluetooth->devices()) {
      if (d.path == req.devicePath && !d.alias.empty()) {
        alias = d.alias;
      }
    }
    const float s = contentScale();
    Flex* card = addGroup();
    auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = Tokens::spaceP12 * s});
    body->addChild(ui::label({.text = i18n::tr("control-center.bluetooth.pair-title", "device", alias),
                              .fontSize = Tokens::typeHeadline.size * s, .fontWeight = FontWeight::SemiBold,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End}));
    std::string detail;
    switch (req.kind) {
    case BluetoothPairingKind::Confirm: detail = tr("control-center.bluetooth.pairing-detail.confirm"); break;
    case BluetoothPairingKind::Authorize: detail = tr("control-center.bluetooth.pairing-detail.authorize"); break;
    case BluetoothPairingKind::AuthorizeService:
      detail = i18n::tr("control-center.bluetooth.pairing-detail.authorize-service", "uuid", bluetoothServiceLabel(req.uuid));
      break;
    case BluetoothPairingKind::DisplayPinCode: detail = tr("control-center.bluetooth.pairing-detail.display-pin"); break;
    case BluetoothPairingKind::DisplayPasskey: detail = tr("control-center.bluetooth.pairing-detail.display-passkey"); break;
    case BluetoothPairingKind::PinCode: detail = tr("control-center.bluetooth.pairing-detail.pin-code"); break;
    case BluetoothPairingKind::Passkey: detail = tr("control-center.bluetooth.pairing-detail.passkey"); break;
    case BluetoothPairingKind::None: break;
    }
    body->addChild(ui::label({.text = detail, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                              .maxLines = 3}));
    const bool needsInput = req.kind == BluetoothPairingKind::PinCode || req.kind == BluetoothPairingKind::Passkey;
    const bool showsCode = req.kind == BluetoothPairingKind::Confirm || req.kind == BluetoothPairingKind::DisplayPasskey
        || req.kind == BluetoothPairingKind::DisplayPinCode;
    if (showsCode) {
      const std::string code = req.kind == BluetoothPairingKind::DisplayPinCode ? req.pin : std::format("{:06}", req.passkey);
      body->addChild(ui::label({.text = code, .fontSize = Tokens::typeTitle2.size * s, .fontWeight = FontWeight::SemiBold,
                                .color = colorSpecFromRole(ColorRole::Label1)}));
    }
    const auto submit = [this, kind = req.kind](const std::string& value) {
      if (kind == BluetoothPairingKind::PinCode) {
        m_agent->submitPin(value);
      } else if (const auto passkey = parseNumber<std::uint32_t>(StringUtils::trim(value)); passkey.has_value() && *passkey <= 999999) {
        m_agent->submitPasskey(*passkey);
      } else {
        m_agent->cancelPending();
      }
      m_code = nullptr;
      requestRebuild();
    };
    if (needsInput) {
      body->addChild(ui::input({
          .out = &m_code,
          .placeholder = tr("control-center.detail.bluetooth.code"),
          .controlHeight = Tokens::componentFieldHeight * s,
          .surfaceOpacity = panelCardOpacity(),
          .surfaceRole = ColorRole::Fill2,
          .onSubmit = submit,
      }));
      m_code->setCapsule(true);
    }
    auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
    const auto button = [s](const std::string& text, bool primary, std::function<void()> onClick) {
      auto b = std::make_unique<Button>();
      b->setVariant(primary ? ButtonVariant::Primary : ButtonVariant::Default);
      b->setText(text);
      b->setControlHeight(Tokens::componentButtonHeightM * s);
      b->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
      b->setOnClick(std::move(onClick));
      return b;
    };
    const bool yesNo = req.kind == BluetoothPairingKind::Confirm || req.kind == BluetoothPairingKind::Authorize
        || req.kind == BluetoothPairingKind::AuthorizeService;
    buttons->addChild(button(tr("control-center.detail.bluetooth.cancel"), false, [this, yesNo] {
      if (yesNo) {
        m_agent->rejectConfirm();
      } else {
        m_agent->cancelPending();
      }
      requestRebuild();
    }));
    if (yesNo || req.kind == BluetoothPairingKind::DisplayPinCode) {
      buttons->addChild(button(tr("control-center.detail.bluetooth.pair"), true, [this] {
        m_agent->acceptConfirm();
        requestRebuild();
      }));
    } else if (needsInput) {
      buttons->addChild(button(tr("control-center.detail.bluetooth.pair"), true, [this, submit] {
        if (m_code != nullptr) {
          submit(m_code->value());
        }
      }));
    }
    body->addChild(std::move(buttons));
    card->addChild(std::move(body));
  }

  void BluetoothDetailPage::build() {
    if (m_bluetooth == nullptr || !m_bluetooth->state().adapterPresent) {
      addEmpty("bluetooth-off", tr("control-center.detail.bluetooth.unavailable"),
               tr("control-center.detail.bluetooth.unavailable-body"));
      return;
    }
    if (m_agent != nullptr && m_agent->hasPendingRequest()) {
      addPairingPrompt();
    }
    if (!m_bluetooth->state().powered) {
      addEmpty("bluetooth-off", tr("control-center.detail.bluetooth.off"), tr("control-center.detail.bluetooth.off-body"));
      return;
    }
    // Status line "Connected · 82 %" and one trailing action (Disconnect, Connect, Pair) per device.
    const auto deviceRow = [this](const BluetoothDeviceInfo& d, std::function<void()> click) {
      DetailRow row;
      row.key = d.path;
      row.glyph = bluetoothDeviceGlyph(d.kind);
      row.title = d.alias;
      if (d.connecting) {
        row.secondary = tr("control-center.quick.connecting");
      } else if (d.connected) {
        row.secondary = tr("control-center.detail.bluetooth.status-connected");
        if (d.hasBattery) {
          row.secondary += std::format(" · {} %", d.batteryPercent);
        }
      } else if (d.paired) {
        row.secondary = tr("control-center.detail.bluetooth.status-not-connected");
      }
      row.selected = d.connected;
      row.action = tr(d.connected ? "control-center.detail.bluetooth.disconnect"
                      : d.paired  ? "control-center.detail.bluetooth.connect"
                                  : "control-center.detail.bluetooth.pair");
      row.onAction = click;
      row.onClick = std::move(click);
      return row;
    };
    std::vector<BluetoothDeviceInfo> connected;
    std::vector<BluetoothDeviceInfo> paired;
    std::vector<BluetoothDeviceInfo> nearby;
    for (const BluetoothDeviceInfo& d : m_bluetooth->devices()) {
      (d.connected ? connected : d.paired ? paired : nearby).push_back(d);
    }
    if (!connected.empty()) {
      Flex* card = addGroup(tr("control-center.detail.bluetooth.connected-devices"));
      for (const BluetoothDeviceInfo& d : connected) {
        addRow(*card, deviceRow(d, [this, path = d.path] { m_bluetooth->disconnectDevice(path); }));
      }
    }
    if (!paired.empty()) {
      Flex* card = addGroup(tr("control-center.detail.bluetooth.paired"));
      const std::size_t shown = m_showAllPaired ? paired.size() : std::min(paired.size(), kCollapsedRows);
      for (std::size_t i = 0; i < shown; ++i) {
        addRow(*card, deviceRow(paired[i], [this, path = paired[i].path] { m_bluetooth->connect(path); }));
      }
      if (paired.size() > kCollapsedRows) {
        addShowAll(*card, m_showAllPaired, [this] {
          m_showAllPaired = !m_showAllPaired;
          requestRebuild();
        });
      }
    }
    if (m_showNearby) {
      Flex* card = addGroup(tr("control-center.detail.bluetooth.nearby"));
      for (const BluetoothDeviceInfo& d : nearby) {
        addRow(*card, deviceRow(d, [this, path = d.path] { m_bluetooth->pair(path); }));
      }
      if (nearby.empty()) {
        DetailRow row;
        row.title = tr("control-center.detail.bluetooth.scanning");
        addRow(*card, row);
      }
    }
    if (connected.empty() && paired.empty() && !m_showNearby) {
      addEmpty("bluetooth", tr("control-center.bluetooth.no-devices"), "");
    }
    DetailRow visible;
    visible.title = tr("control-center.detail.bluetooth.visible");
    visible.toggle = m_bluetooth->state().discoverable;
    visible.onToggle = [this](bool on) {
      m_error.clear();
      m_bluetooth->setDiscoverable(on, [this, alive = std::weak_ptr<int>(m_lifetime)](std::string error) {
        if (alive.expired()) {
          return;
        }
        m_error = std::move(error);
        requestRebuild();
      });
    };
    if (!m_error.empty()) {
      addError(m_error, [this] {
        m_error.clear();
        requestRebuild();
      });
    }
    addRow(*addGroup(), visible);
  }

  std::vector<DetailPage::FooterButton> BluetoothDetailPage::footerButtons() {
    return {
        {tr("control-center.detail.bluetooth.pair-new"),
         [this] {
           m_showNearby = true;
           startScan();
           requestRebuild();
         }},
        {tr("control-center.detail.bluetooth.settings"), [] { openSettings("bluetooth"); }},
    };
  }

  // ---- Sound ----

  std::string SoundDetailPage::structureKey() const {
    if (m_audio == nullptr) {
      return "unavailable";
    }
    const AudioState& state = m_audio->state();
    std::string key = std::format("{}|{}|{}|{}", m_showAllOutputs, m_showAllApps, state.defaultSinkId, state.defaultSourceId);
    for (const AudioNode& n : state.sinks) {
      key += std::format("|o{}:{}:{}:{}", n.id, n.name, n.description, n.available);
      key += ":" + n.enhances + ":" + n.portType;
      key += audioPortSignature(n);
    }
    for (const AudioNode& n : state.sources) {
      key += std::format("|i{}:{}:{}:{}", n.id, n.name, n.description, n.available);
    }
    key += otherProfileSignature(state);
    for (const AudioNode& n : state.programOutputs) {
      key += std::format("|p{}:{}:{}:{}:{}:{}", n.id, n.applicationName, n.iconName, n.applicationId, n.applicationBinary, audioDeviceLabel(n));
      key += std::format(":{}:{}", n.routePinned, n.routeSinkId);
    }
    if (m_effects != nullptr) {
      key += std::format("|e{}", static_cast<int>(m_openEffects));
      for (const AudioEffectsProfileKind kind : {AudioEffectsProfileKind::Output, AudioEffectsProfileKind::Input}) {
        key += std::format("|{}", m_effects->activeEffectsProfile(kind));
        for (const std::string& p : m_effects->effectsProfiles(kind)) {
          key += ":" + p;
        }
      }
    }
    return key;
  }

  void SoundDetailPage::setActive(bool active) {
    if (active && m_effects != nullptr) {
      m_effects->refreshAsync();
    }
    if (!active) {
      m_openEffects = EffectsList::None;
      m_output = {};
      m_input = {};
    }
  }

  // An "Effects" row with the active EasyEffects profile; a click opens the profile list inline. None without profiles.
  void SoundDetailPage::addEffectsRows(Flex& card, EffectsList list) {
    if (m_effects == nullptr) {
      return;
    }
    const AudioEffectsProfileKind kind = list == EffectsList::Input ? AudioEffectsProfileKind::Input : AudioEffectsProfileKind::Output;
    const std::vector<std::string>& profiles = m_effects->effectsProfiles(kind);
    if (profiles.empty()) {
      return;
    }
    const bool open = m_openEffects == list;
    const std::string active = m_effects->activeEffectsProfile(kind);
    DetailRow row;
    row.glyph = list == EffectsList::Input ? "microphone" : "volume";
    row.title = tr("control-center.audio.effects-profile");
    row.trailing = active;
    row.trailingGlyphs = {open ? "chevron-up" : "chevron-down"};
    row.onClick = [this, list, open] {
      m_openEffects = open ? EffectsList::None : list;
      requestRebuild();
    };
    addRow(card, row);
    if (!open) {
      return;
    }
    for (const std::string& profile : profiles) {
      DetailRow item;
      item.title = profile;
      item.selected = profile == active;
      item.onClick = [this, kind, profile] {
        if (m_effects->loadEffectsProfile(kind, profile)) {
          m_effects->refreshAsync();
        }
        m_openEffects = EffectsList::None;
        requestRebuild();
      };
      addRow(card, item);
    }
  }

  void SoundDetailPage::releaseControls() {
    m_devices.clear();
    m_output = {};
    m_input = {};
  }

  void SoundDetailPage::switchDevice(std::uint32_t id, bool input, AudioPortId port) {
    const auto& state = m_audio->state();
    const auto& nodes = input ? state.sources : state.sinks;
    const auto target = std::ranges::find(nodes, id, &AudioNode::id);
    if (id != 0 && (target == nodes.end() || (!target->available && port.index < 0))) {
      return;
    }
    auto& change = input ? m_input : m_output;
    if (change.target == id && change.port == port && change.timer.active()) {
      return;
    }
    change.timer.stop();
    change.target = id;
    change.port = port;
    change.name = id != 0 ? target->name : std::string{};
    if (m_audio->requestDefaultDevice(id, port)) {
      change.timer.start(kPendingTimeout, [] { PanelManager::instance().refresh(); });
    }
    PanelManager::instance().refresh();
  }

  void SoundDetailPage::sync() {
    if (m_audio == nullptr) {
      return;
    }
    const auto& state = m_audio->state();
    const auto settle = [&state](Switch& change, const auto& nodes, std::uint32_t current) {
      if (change.target == 0) {
        // Another profile's port leaves its list once the card switched profile.
        const auto& other = &nodes == &state.sources ? state.otherProfileInputs : state.otherProfileOutputs;
        if (change.port.index >= 0 && std::ranges::find(other, change.port, &AudioPort::id) == other.end()) {
          change = {};
        }
        return;
      }
      const auto it = std::ranges::find(nodes, change.target, &AudioNode::id);
      if (change.port.index >= 0) {
        const auto choices = sinkChoices(state);
        const auto row = std::ranges::find_if(choices, [&](const SinkChoice& c) {
          return c.pickId == change.target && c.portId() == change.port;
        });
        if (row == choices.end() || row->current || !row->available() || it == nodes.end() || it->name != change.name) {
          change = {};
        }
      } else if (change.target == current || it == nodes.end() || it->name != change.name || !it->available) {
        change = {};
      }
    };
    settle(m_output, state.sinks, state.defaultSinkId);
    settle(m_input, state.sources, state.defaultSourceId);
    for (auto& device : m_devices) {
      const auto& change = device.input ? m_input : m_output;
      const bool switching = change.target == device.id && change.port == device.port;
      const bool failed = switching && !change.timer.active();
      const std::string message = failed ? tr("control-center.detail.sound.retry")
          : switching ? tr("control-center.detail.sound.switching")
          : device.current ? tr("control-center.detail.sound.default") : "";
      device.indicator.update(device.current, message, failed);
    }
  }

  void SoundDetailPage::build() {
    m_devices.clear();
    if (m_audio == nullptr) {
      addEmpty("volume-off", tr("control-center.detail.sound.unavailable"), tr("control-center.detail.sound.unavailable-body"));
      return;
    }
    const AudioState& state = m_audio->state();
    const auto level = [this](std::uint32_t id, bool input) {
      return [this, id, input]() -> std::optional<float> {
        for (const AudioNode& n : input ? m_audio->state().sources : m_audio->state().sinks) {
          if (n.id == id) {
            return std::min(n.volume, 1.0F);
          }
        }
        return std::nullopt;
      };
    };

    auto outputs = sinkChoices(state);
    // The default must stay reachable even with the list collapsed.
    std::ranges::stable_partition(outputs, &SinkChoice::current);
    Flex* card = addDeviceGroup(tr("control-center.detail.sound.output"));
    if (outputs.empty()) {
      DetailRow row;
      row.title = tr("control-center.audio.no-output-devices");
      addRow(*card, row);
    }
    const std::size_t shownOutputs = m_showAllOutputs ? outputs.size() : std::min(outputs.size(), kCollapsedRows);
    for (std::size_t i = 0; i < shownOutputs; ++i) {
      const SinkChoice& choice = outputs[i];
      const bool bluetooth = choice.node != nullptr && choice.node->name.starts_with("bluez_output.");
      DetailRow row;
      const auto& type = choice.port ? choice.port->type : choice.node->portType;
      row.glyph = bluetooth || type == "headphones" || type == "headset" ? "headphones"
          : type == "hdmi" || type == "displayport" ? "device-desktop" : "volume";
      row.title = choice.label();
      if (!choice.available()) {
        row.secondary = tr("control-center.detail.sound.missing");
      } else if (bluetooth) {
        row.secondary = tr("control-center.tabs.bluetooth");
        if (choice.node->portConnected) {
          row.secondary += " · " + tr("control-center.detail.bluetooth.status-connected");
        } else if (!choice.current) {
          row.secondary += " · " + tr("control-center.bluetooth.sections.available");
        }
      }
      row.selected = choice.current;
      const auto port = choice.portId();
      row.indicator = &m_devices.emplace_back(Device{choice.pickId, false, choice.current, {}, port}).indicator;
      if (!choice.current && choice.available()) {
        row.onClick = [this, id = choice.pickId, port] { switchDevice(id, false, port); };
      }
      addRow(*card, row)->setTooltip(row.title);
      if (choice.current) {
        const auto id = state.defaultSinkId;
        addSliderRow(*card, {.glyph = "volume", .compact = true,
                             .value = level(id, false),
                             .onChange = [this, id](float v) { m_audio->setSinkVolume(id, v); }});
      }
    }
    if (outputs.size() > kCollapsedRows) {
      addShowAll(*card, m_showAllOutputs, [this] {
        m_showAllOutputs = !m_showAllOutputs;
        requestRebuild();
      });
    }
    addEffectsRows(*card, EffectsList::Output);

    Flex* inputs = addDeviceGroup(tr("control-center.detail.sound.input"));
    const auto* source = m_audio->defaultSource();
    const auto addInput = [this, inputs](const AudioNode& node) {
      DetailRow row;
      row.glyph = "microphone";
      row.title = audioDeviceLabel(node);
      row.selected = node.isDefault;
      row.indicator = &m_devices.emplace_back(Device{node.id, true, node.isDefault, {}, {}}).indicator;
      if (!node.isDefault) {
        row.onClick = [this, id = node.id] { switchDevice(id, true); };
      }
      addRow(*inputs, row)->setTooltip(row.title);
    };
    if (source != nullptr) {
      addInput(*source);
      addSliderRow(*inputs, {.glyph = "microphone", .compact = true,
                             .value = level(source->id, true),
                             .onChange = [this, id = source->id](float v) { m_audio->setSourceVolume(id, v); }});
    } else if (std::ranges::none_of(state.sources, &AudioNode::available) && state.otherProfileInputs.empty()) {
      DetailRow row;
      row.title = tr("control-center.detail.sound.no-input");
      addRow(*inputs, row);
    }
    for (const auto& n : state.sources) {
      if (n.available && !n.isDefault) {
        addInput(n);
      }
    }
    for (const AudioPort& port : state.otherProfileInputs) {
      DetailRow row;
      row.glyph = "microphone";
      row.title = port.label;
      row.indicator = &m_devices.emplace_back(Device{0, true, false, {}, port.id}).indicator;
      row.onClick = [this, id = port.id] { switchDevice(0, true, id); };
      addRow(*inputs, row)->setTooltip(row.title);
    }
    addEffectsRows(*inputs, EffectsList::Input);

    if (!state.programOutputs.empty()) {
      Flex* apps = addDeviceGroup(tr("control-center.detail.sound.applications"));
      const std::size_t shown = m_showAllApps ? state.programOutputs.size() : std::min(state.programOutputs.size(), kCollapsedRows);
      for (std::size_t i = 0; i < shown; ++i) {
        const AudioNode& n = state.programOutputs[i];
        DetailSliderRow row;
        row.glyph = "volume";
        for (const std::string& candidate : {n.iconName, n.applicationId, n.applicationBinary}) {
          if (!candidate.empty()) {
            row.iconCandidates.push_back(candidate);
          }
        }
        if (row.iconCandidates.empty()) {
          row.iconCandidates.emplace_back("application-default-icon");
        }
        row.title = !n.applicationName.empty() ? n.applicationName : audioDeviceLabel(n);
        if (n.routePinned) {
          const auto it = std::ranges::find(state.sinks, n.routeSinkId, &AudioNode::id);
          DetailRow route;
          route.title = row.title;
          route.secondary = i18n::tr("control-center.detail.sound.override", "output",
              it != state.sinks.end() ? audioDeviceLabel(*it) : tr("control-center.detail.sound.missing"));
          route.action = tr("control-center.detail.sound.use-default");
          route.onAction = [this, id = n.id] {
            const auto& streams = m_audio->state().programOutputs;
            const auto stream = std::ranges::find(streams, id, &AudioNode::id);
            if (stream != streams.end() && stream->routePinned) {
              m_audio->moveProgramOutput(id, 0);
            }
          };
          addRow(*apps, route)->setTooltip(route.secondary);
          row.title = tr("bar.widgets.volume.volume");
        } else {
          row.subtitle = tr("control-center.detail.sound.following");
        }
        row.value = [this, id = n.id]() -> std::optional<float> {
          for (const AudioNode& p : m_audio->state().programOutputs) {
            if (p.id == id) {
              return std::min(p.volume, 1.0F);
            }
          }
          return std::nullopt;
        };
        row.onChange = [this, id = n.id](float v) { m_audio->setProgramOutputVolume(id, v); };
        addSliderRow(*apps, row);
      }
      if (state.programOutputs.size() > kCollapsedRows) {
        addShowAll(*apps, m_showAllApps, [this] {
          m_showAllApps = !m_showAllApps;
          requestRebuild();
        });
      }
    }
  }

  std::vector<DetailPage::FooterButton> SoundDetailPage::footerButtons() {
    return {{tr("control-center.detail.sound.settings"), [] { openSettings("sound"); }}};
  }

  // ---- Power ----

  namespace {
    std::string batteryName(const UPowerDeviceInfo& info) {
      return !info.model.empty() ? info.model : !info.vendor.empty() ? info.vendor : tr("control-center.power.unknown-device");
    }

    // Laptop batteries whose charge limit UPower can switch, and present peripheral batteries.
    struct PowerBatteries {
      std::vector<UPowerDeviceInfo> limits;
      std::vector<UPowerDeviceInfo> peripherals;
    };

    PowerBatteries powerBatteries(UPowerService* upower) {
      PowerBatteries out;
      if (upower == nullptr) {
        return out;
      }
      for (UPowerDeviceInfo& d : upower->batteryDevices()) {
        if (!d.isPresent) {
          continue;
        }
        if (!d.isLaptopBattery()) {
          out.peripherals.push_back(std::move(d));
        } else if (charge_limit::controlState(d.chargeLimit).visible) {
          out.limits.push_back(std::move(d));
        }
      }
      return out;
    }
  } // namespace

  std::string PowerDetailPage::headerTitle() const {
    return tr(m_upower != nullptr && m_upower->state().isPresent ? "control-center.power.battery" : "control-center.tabs.power");
  }

  std::string PowerDetailPage::structureKey() const {
    // Neither readings nor the current/requested profile change the row tree.
    std::string key = m_upower != nullptr && m_upower->state().isPresent ? "battery" : "power";
    if (m_profiles != nullptr) {
      for (const std::string& p : m_profiles->profiles()) {
        key += "|" + p;
      }
    }
    const PowerBatteries batteries = powerBatteries(m_upower);
    if (m_upower != nullptr && m_upower->defaultSystemBattery() != nullptr) {
      key += std::format("|h{}", std::lround(m_upower->defaultSystemBattery()->healthPercent().value_or(-1.0)));
    }
    for (const UPowerDeviceInfo& d : batteries.limits) {
      const auto c = charge_limit::controlState(d.chargeLimit);
      key += std::format("|l{}:{}:{}:{}:{}", d.path, batteryName(d), c.checked, c.enabled,
                         d.chargeLimit.effectiveEnd.value_or(0));
    }
    for (const UPowerDeviceInfo& d : batteries.peripherals) {
      key += std::format("|p{}:{}:{}:{}", d.path, batteryName(d), static_cast<int>(d.type),
                         std::lround(d.state.percentage));
    }
    return key;
  }

  void PowerDetailPage::releaseControls() {
    m_modes.clear();
    m_summary = {};
  }

  void PowerDetailPage::buildBattery() {
    const float s = contentScale();
    Flex* card = addDeviceGroup();
    card->setPadding(Tokens::componentListRowInset * s);
    card->setGap(Tokens::spaceP8 * s);
    auto headline = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    headline->addChild(ui::glyph({.out = &m_summary.icon, .glyphSize = Tokens::spaceP24 * s,
                                  .color = colorSpecFromRole(ColorRole::Label1)}));
    headline->addChild(ui::label({.out = &m_summary.level, .fontSize = Tokens::typeLarge.size * s,
                                  .color = colorSpecFromRole(ColorRole::Label1)}));
    auto description = std::make_unique<Flex>();
    description->setDirection(FlexDirection::Vertical);
    description->setAlign(FlexAlign::Stretch);
    description->setFlexGrow(1.0F);
    description->setFlexShrink(1.0F);
    description->addChild(ui::label({.out = &m_summary.state, .fontSize = Tokens::typeHeadline.size * s,
        .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1),
        .maxLines = 1, .ellipsize = TextEllipsize::End}));
    description->addChild(ui::label({.out = &m_summary.time, .fontSize = Tokens::typeFootnote.size * s,
        .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .ellipsize = TextEllipsize::End}));
    headline->addChild(std::move(description));
    card->addChild(std::move(headline));
    card->addChild(ui::progressBar({.out = &m_summary.gauge, .fill = colorSpecFromRole(ColorRole::Success),
        .track = colorSpecFromRole(ColorRole::Fill3), .radius = Tokens::spaceP4 * s, .height = Tokens::spaceP8 * s}));
    auto rate = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    rate->addChild(ui::glyph({.glyph = "bolt", .glyphSize = Tokens::sizeSymbol * s,
                              .color = colorSpecFromRole(ColorRole::Label2)}));
    rate->addChild(ui::label({.out = &m_summary.rateTitle, .fontSize = Tokens::typeFootnote.size * s,
        .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
    m_summary.rateTitle->setFlexShrink(1.0F);
    rate->addChild(ui::label({.out = &m_summary.rate, .fontSize = Tokens::typeFootnote.size * s,
        .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1)}));
    card->addChild(std::move(rate));
  }

  void PowerDetailPage::sync() {
    for (auto& mode : m_modes) {
      const bool pending = m_profiles->pendingProfile() == mode.name;
      const bool failed = m_profiles->failedProfile() == mode.name;
      mode.indicator.update(m_profiles->confirmedProfile() == mode.name,
          pending ? tr("control-center.detail.power.applying") : failed ? tr("control-center.detail.power.retry") : "", failed);
    }
    if (m_summary.level == nullptr || m_upower == nullptr) {
      return;
    }
    const auto& state = m_upower->state();
    const auto* device = m_upower->defaultSystemBattery();
    const auto reading = batteryReading(state, chargeCapped(device));
    const bool charging = state.state == BatteryState::Charging;
    const bool discharging = state.state == BatteryState::Discharging;
    m_summary.icon->setGlyph(batteryGlyphName(reading.percent.value_or(0), state.state));
    m_summary.level->setText(reading.percent ? std::format("{}%", *reading.percent) : "—");
    m_summary.state->setText(state.state == BatteryState::FullyCharged && !chargeCapped(device)
        ? tr("control-center.detail.power.full") : batteryStateLabel(state.state));
    std::string time;
    if (reading.seconds) {
      time = i18n::tr(charging ? "control-center.power.time-to-full" : "control-center.power.time-to-empty", "time",
                      formatDuration(std::chrono::seconds(*reading.seconds)));
    } else if (!discharging && chargeCapped(device)) {
      time = i18n::tr("control-center.power.charging.stops", "end",
                      device->chargeLimit.effectiveEnd.value_or(device->chargeLimit.configuredEnd.value_or(100)));
    } else if (charging || discharging) {
      time = tr("control-center.detail.power.no-estimate");
    }
    m_summary.time->setText(time);
    m_summary.time->setVisible(!time.empty());
    m_summary.gauge->setVisible(reading.percent.has_value());
    if (reading.percent) {
      m_summary.gauge->setProgress(static_cast<float>(*reading.percent) / 100.0F);
    }
    m_summary.rateTitle->setText(tr(charging ? "control-center.detail.power.charge-rate"
        : discharging ? "control-center.detail.power.draw" : "control-center.detail.power.rate"));
    m_summary.rate->setText(reading.watts ? std::format("{:.1f} W", *reading.watts)
                                         : tr("control-center.power.charging.unreadable"));
  }

  void PowerDetailPage::build() {
    releaseControls();
    const bool hasProfiles = m_profiles != nullptr && !m_profiles->profiles().empty();
    const bool hasBattery = m_upower != nullptr && m_upower->state().isPresent;
    const PowerBatteries batteries = powerBatteries(m_upower);
    if (hasBattery) {
      buildBattery();
    }
    if (hasProfiles) {
      Flex* card = addDeviceGroup(tr("control-center.detail.power.modes"));
      const auto addMode = [this, card](const std::string& name) {
        auto& mode = m_modes.emplace_back();
        mode.name = name;
        DetailRow row;
        row.glyph = std::string(profileGlyphName(name));
        row.title = profileLabel(name);
        row.indicator = &mode.indicator;
        row.onClick = [this, name] {
          if (m_profiles->pendingProfile() != name && (m_profiles->confirmedProfile() != name || !m_profiles->pendingProfile().empty())) {
            (void)m_profiles->setActiveProfile(name);
          }
        };
        addRow(*card, row);
      };
      for (const auto profile : powerProfileOrder()) {
        if (std::ranges::contains(m_profiles->profiles(), profile)) {
          addMode(std::string(profile));
        } else {
          DetailRow row;
          row.glyph = std::string(profileGlyphName(profile));
          row.title = profileLabel(profile);
          row.trailing = tr("control-center.power.charging.unreadable");
          row.enabled = false;
          addRow(*card, row);
        }
      }
      for (const auto& profile : m_profiles->profiles()) {
        if (!std::ranges::contains(powerProfileOrder(), profile)) {
          addMode(profile);
        }
      }
    } else if (hasBattery) {
      DetailRow row;
      row.title = tr("control-center.detail.power.unavailable");
      row.enabled = false;
      addRow(*addDeviceGroup(tr("control-center.detail.power.modes")), row);
    } else if (batteries.limits.empty() && batteries.peripherals.empty()) {
      addEmpty("battery-off", tr("control-center.detail.power.unavailable"), tr("control-center.detail.power.unavailable-body"));
      return;
    }
    const auto* device = hasBattery ? m_upower->defaultSystemBattery() : nullptr;
    const auto health = device != nullptr ? device->healthPercent() : std::optional<double>{};
    if (!batteries.limits.empty() || health.has_value()) {
      Flex* card = addDeviceGroup();
      for (const UPowerDeviceInfo& d : batteries.limits) {
        const charge_limit::ControlState c = charge_limit::controlState(d.chargeLimit);
        DetailRow row;
        row.glyph = batteryGlyphName(d.state.percentage, d.state.state);
        row.title = tr("control-center.detail.power.charge-limit");
        if (batteries.limits.size() > 1) {
          row.secondary = batteryName(d);
        }
        if (c.checked && d.chargeLimit.effectiveEnd && *d.chargeLimit.effectiveEnd < 100) {
          if (!row.secondary.empty()) {
            row.secondary += " · ";
          }
          row.secondary += i18n::tr("control-center.power.charging.stops", "end", *d.chargeLimit.effectiveEnd);
        }
        row.toggle = c.checked;
        row.toggleEnabled = c.enabled;
        row.onToggle = [this, path = d.path](bool on) {
          (void)m_upower->enableChargeThreshold(path, on);
          requestRebuild();
        };
        addRow(*card, row);
      }
      if (health) {
        DetailRow row;
        row.glyph = "activity-heartbeat";
        row.title = tr("control-center.power.health");
        row.trailing = std::format("{}%", std::lround(*health));
        row.trailingGlyphs = {Style::rtl() ? "chevron-left" : "chevron-right"};
        row.onClick = [] { openSettings("power"); };
        addRow(*card, row);
      }
    }
    if (!batteries.peripherals.empty()) {
      Flex* card = addDeviceGroup(tr("control-center.power.peripherals"));
      for (const UPowerDeviceInfo& d : batteries.peripherals) {
        DetailRow row;
        row.glyph = batteryDeviceGlyphName(d.type, d.model);
        row.title = batteryName(d);
        row.trailing = std::format("{} %", std::lround(d.state.percentage));
        addRow(*card, row);
      }
    }
  }

  std::vector<DetailPage::FooterButton> PowerDetailPage::footerButtons() {
    return {{tr("control-center.detail.power.settings"), [] { openSettings("power"); }}};
  }

  // ---- Focus ----

  namespace {

    // The next 8:00 local time: the "Until 8:00" choice.
    std::int64_t nextEightOClock(std::time_t now) {
      std::tm local{};
      localtime_r(&now, &local);
      if (local.tm_hour >= 8) {
        local.tm_mday += 1;
      }
      local.tm_hour = 8;
      local.tm_min = 0;
      local.tm_sec = 0;
      local.tm_isdst = -1;
      return std::mktime(&local);
    }

    std::string clockTime(std::int64_t epoch) {
      return control_center::clockTime(std::chrono::system_clock::from_time_t(static_cast<std::time_t>(epoch)));
    }

  } // namespace

  std::unique_ptr<Flex> FocusDetailPage::createHeaderActions() {
    const bool on = m_notifications != nullptr && m_notifications->doNotDisturb();
    return headerToggle(m_toggle, on, contentScale(), [this](bool enabled) {
      if (m_notifications != nullptr && enabled != m_notifications->doNotDisturb()) {
        (void)m_notifications->toggleFocus();
      }
      requestRebuild();
    });
  }

  void FocusDetailPage::sync() {
    if (m_toggle != nullptr && m_notifications != nullptr) {
      m_toggle->setChecked(m_notifications->doNotDisturb());
    }
  }

  std::string FocusDetailPage::structureKey() const {
    if (m_notifications == nullptr) {
      return "off";
    }
    std::string quiet;
    for (const AppMute& mute : m_notifications->mutedApps()) {
      quiet += std::format("|{}{}", mute.app, mute.untilEpochSec.value_or(0));
    }
    if (!m_notifications->focus().active().has_value()) {
      return "off" + quiet;
    }
    const auto& active = *m_notifications->focus().active();
    int held = 0;
    for (const auto& [app, count] : m_notifications->heldByApp()) {
      held += count;
    }
    return std::format("{}|{}|{}{}", active.focusId, active.untilEpochSec.value_or(0), held, quiet);
  }

  void FocusDetailPage::build() {
    if (m_notifications == nullptr) {
      return;
    }
    const auto& active = m_notifications->focus().active();
    const std::time_t now = std::time(nullptr);
    const float scale = contentScale();
    Flex* card = addGroup();
    for (const focus::Focus& f : m_notifications->focus().focuses()) {
      const bool on = active.has_value() && active->focusId == f.id;
      DetailRow row;
      row.glyph = f.glyph;
      row.title = f.id == "dnd" ? tr("control-center.detail.focus.dnd") : f.name;
      row.selected = on;
      if (!on) {
        row.onClick = [this, id = f.id] {
          (void)m_notifications->startFocus(id, std::nullopt, "user");
          requestRebuild();
        };
        addRow(*card, row);
        continue;
      }
      std::vector<std::string> parts;
      if (active->untilEpochSec.has_value()) {
        parts.push_back(i18n::tr("control-center.detail.focus.until-time", "time", clockTime(*active->untilEpochSec)));
      }
      int held = 0;
      for (const auto& [app, count] : m_notifications->heldByApp()) {
        held += count;
      }
      if (held > 0) {
        parts.push_back(i18n::trp("control-center.detail.focus.held", held));
      }
      for (std::size_t i = 0; i < parts.size(); ++i) {
        row.secondary += (i == 0 ? "" : " · ") + parts[i];
      }
      row.action = tr("control-center.detail.focus.end");
      row.onAction = [this] {
        m_notifications->endFocus();
        requestRebuild();
      };
      addRow(*card, row);
      const std::int64_t eight = nextEightOClock(now);
      const std::size_t selected = !active->untilEpochSec.has_value() ? 2 : *active->untilEpochSec == eight ? 1 : 0;
      // Indented to the row text: glyph column plus its gap.
      auto durations = ui::row({.flexGrow = 1.0F});
      durations->setPadding(0.0F, 0.0F, Tokens::spaceP8 * scale, (Tokens::sizeControlS + Tokens::spaceP12) * scale);
      durations->addChild(ui::segmented({
          .options =
              std::vector<ui::SegmentedOption>{
                  ui::SegmentedOption{.label = tr("control-center.detail.focus.one-hour")},
                  ui::SegmentedOption{
                      .label = i18n::tr("control-center.detail.focus.until-time", "time", clockTime(eight))
                  },
                  ui::SegmentedOption{.label = tr("control-center.detail.focus.until-off")},
              },
          .selectedIndex = selected,
          .scale = scale,
          .compact = true,
          .flexGrow = 1.0F,
          .onChange =
              [this, id = f.id](std::size_t index) {
                const std::time_t at = std::time(nullptr);
                const std::optional<std::int64_t> until = index == 0 ? std::optional<std::int64_t>(at + 3600)
                    : index == 1                                     ? std::optional(nextEightOClock(at))
                                                                     : std::nullopt;
                (void)m_notifications->startFocus(id, until, "user");
                requestRebuild();
              },
      }));
      card->addChild(std::move(durations));
    }
    if (const std::vector<AppMute> quiet = m_notifications->mutedApps(); !quiet.empty()) {
      Flex* apps = addGroup(tr("notifications.quiet.apps"));
      for (const AppMute& mute : quiet) {
        DetailRow row;
        row.glyph = "bell-off";
        row.title = mute.name;
        row.secondary = quiet_menu::untilText(mute);
        row.action = tr("notifications.quiet.unmute-short");
        row.onAction = [this, app = mute.app] {
          m_notifications->unmuteApp(app);
          requestRebuild();
        };
        addRow(*apps, row);
      }
    }
  }

  std::vector<DetailPage::FooterButton> FocusDetailPage::footerButtons() {
    return {{tr("control-center.detail.focus.settings"), [] { openSettings("notifications"); }}};
  }

  // ---- Search ----

  namespace {

    bool contains(std::string_view text, std::string_view query) {
      const auto lower = [](std::string_view v) {
        std::string out(v);
        std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
      };
      return lower(text).find(lower(query)) != std::string::npos;
    }

  } // namespace

  void SearchDetailPage::setActive(bool active) {
    if (active) {
      m_query.clear();
      if (m_input != nullptr) {
        m_input->setValue("");
      }
      m_focusPending = true;
    }
  }

  std::unique_ptr<Node> SearchDetailPage::createTop() {
    return ui::input({
        .out = &m_input,
        .placeholder = tr("control-center.detail.search.placeholder"),
        .clearButtonEnabled = true,
        .surfaceOpacity = panelCardOpacity(),
        .surfaceRole = ColorRole::Fill2,
        .onChange = [this](const std::string& text) {
          m_query = text;
        },
        .onSubmit = [this](const std::string&) {
          if (m_firstResult) {
            m_firstResult();
          }
        },
    });
  }

  void SearchDetailPage::sync() {
    if (m_focusPending && m_input != nullptr && m_input->inputArea() != nullptr) {
      m_focusPending = false;
      PanelManager::instance().inputDispatcher().setFocus(m_input->inputArea());
    }
  }

  std::string SearchDetailPage::structureKey() const {
    std::string key = m_query;
    if (m_network != nullptr && m_network->available() && !m_query.empty()) {
      for (const AccessPointInfo& ap : m_network->accessPoints()) {
        if (contains(ap.ssid, m_query)) {
          key += "|" + ap.ssid;
        }
      }
    }
    return key;
  }

  void SearchDetailPage::build() {
    m_firstResult = nullptr;
    struct Module {
      const char* title;
      const char* glyph;
      const char* page;
    };
    static constexpr Module kModules[] = {
        {"control-center.network.wifi", "wifi", "detail-wifi"},
        {"control-center.tabs.bluetooth", "bluetooth", "detail-bluetooth"},
        {"control-center.quick.focus", "moon", "detail-focus"},
        {"control-center.shortcuts.nightlight", "nightlight-on", "detail-night-light"},
        {"control-center.shortcuts.vpn", "shield-check", "detail-vpn"},
        {"control-center.shortcuts.caffeine", "caffeine-on", "detail-caffeine"},
        {"control-center.detail.hotspot.title", "access-point", "detail-hotspot"},
        {"control-center.detail.display.title", "sun", "detail-display"},
        {"control-center.detail.sound.title", "volume", "detail-sound"},
        {"control-center.tabs.power", "battery-charging-2", "detail-power"},
    };
    Flex* modules = nullptr;
    for (const Module& m : kModules) {
      const std::string name = tr(m.title);
      if (!m_query.empty() && !contains(name, m_query)) {
        continue;
      }
      if (modules == nullptr) {
        modules = addGroup(tr("control-center.detail.search.modules"));
      }
      DetailRow row;
      row.glyph = m.glyph;
      row.title = name;
      row.onClick = [this, page = std::string(m.page)] { m_openTab(page); };
      if (!m_firstResult) {
        m_firstResult = row.onClick;
      }
      addRow(*modules, row);
    }
    Flex* networks = nullptr;
    if (!m_query.empty() && m_network != nullptr && m_network->available()) {
      for (const AccessPointInfo& ap : m_network->accessPoints()) {
        if (!contains(ap.ssid, m_query)) {
          continue;
        }
        if (networks == nullptr) {
          networks = addGroup(tr("control-center.detail.search.networks"));
        }
        DetailRow row;
        row.glyph = network_display::wifiGlyphForSignal(ap.strength);
        row.title = ap.ssid;
        if (ap.secured) {
          row.trailingGlyphs.push_back("lock");
        }
        row.onClick = [this] { m_openTab("detail-wifi"); };
        if (!m_firstResult) {
          m_firstResult = row.onClick;
        }
        addRow(*networks, row);
      }
    }
    if (modules == nullptr && networks == nullptr) {
      addEmpty("search", tr("control-center.detail.search.none"), "");
    }
  }

  // ---- Phone ----

  namespace {

    constexpr std::size_t kPhotoCount = 4;
    constexpr std::uint16_t kThumbnailSize = 160;

    std::string capitalized(std::string text) {
      if (!text.empty()) {
        text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
      }
      return text;
    }

    std::unique_ptr<Flex> chip(std::string_view glyphName, const std::string& text, float s, float opacity) {
      auto g = std::make_unique<Glyph>();
      g->setGlyph(glyphName);
      g->setGlyphSize(Tokens::spaceP12 * s);
      g->setColor(colorSpecFromRole(ColorRole::Label2));
      auto l = std::make_unique<Label>();
      l->setFontSize(Tokens::typeFootnote.size * s);
      l->setLineHeight(Tokens::typeFootnote.line * s);
      l->setColor(colorSpecFromRole(ColorRole::Label1));
      l->setText(text);
      auto c = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s}, std::move(g), std::move(l));
      c->setPadding(0.0F, Tokens::spaceP8 * s);
      c->setMinHeight(Tokens::spaceP24 * s);
      c->setRadius(Tokens::spaceP12 * s);
      c->setFill(colorSpecFromRole(ColorRole::Fill1, opacity));
      return c;
    }

    std::unique_ptr<Button> actionButton(std::string_view glyphName, const std::string& text, bool enabled, float s,
                                         std::function<void()> onClick) {
      auto b = std::make_unique<Button>();
      b->setVariant(ButtonVariant::Default);
      b->setGlyph(glyphName);
      b->setText(text);
      b->setControlHeight(Tokens::componentButtonHeightM * s);
      b->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
      b->setFlexGrow(1.0F);
      b->setEnabled(enabled);
      b->setOnClick(std::move(onClick));
      return b;
    }

  } // namespace

  const LinkDevice* PhoneDetailPage::device() const { return m_link != nullptr ? phone::primary(*m_link) : nullptr; }

  std::string PhoneDetailPage::headerTitle() const {
    const LinkDevice* phone = device();
    return phone != nullptr ? phone->name : std::string{};
  }

  std::vector<PhoneDetailPage::PhoneNotification> PhoneDetailPage::phoneNotifications(const std::string& deviceId) const {
    constexpr std::size_t kMaxShown = 3;
    std::vector<PhoneNotification> out;
    if (m_notifications == nullptr) {
      return out;
    }
    const std::string prefix = deviceId + "/";
    const auto& history = m_notifications->history();
    for (auto it = history.rbegin(); it != history.rend() && out.size() < kMaxShown; ++it) {
      const Notification& n = it->notification;
      if (!it->active || !n.group.has_value() || !n.group->starts_with(prefix)) {
        continue;
      }
      const bool canReply = hasAction(n, "inline-reply");
      PhoneNotification shown{n.id, n.summary.empty() ? n.appName : n.summary, n.body, canReply, {}, {}};
      if (n.imageData.has_value()) {
        shown.image = std::make_shared<const NotificationImageData>(*n.imageData);
      }
      if (n.icon.has_value()) {
        if (std::string icon = uri::normalizeFileUrl(*n.icon); !icon.empty()) {
          shown.icons.push_back(std::move(icon));
        }
      }
      if (n.desktopEntry.has_value() && !n.desktopEntry->empty()) {
        shown.icons.push_back(*n.desktopEntry);
      }
      shown.icons.push_back(n.appName);
      out.push_back(std::move(shown));
    }
    return out;
  }

  std::string PhoneDetailPage::statusText(const LinkDevice& phone) const {
    if (m_link->paused(phone.id)) {
      return tr("control-center.detail.phone.paused");
    }
    if (m_link->connecting(phone.id)) {
      return tr("control-center.detail.phone.connecting");
    }
    return tr("bar.widgets.phone.not-connected");
  }

  std::unique_ptr<Flex> PhoneDetailPage::createHeaderActions() {
    const LinkDevice* phone = device();
    const bool on = phone != nullptr && !m_link->paused(phone->id);
    return headerToggle(m_toggle, on, contentScale(), [this](bool enabled) {
      const LinkDevice* current = device();
      if (current == nullptr) {
        return;
      }
      m_pendingOn = enabled;
      m_pendingSince = std::chrono::steady_clock::now();
      const std::weak_ptr<int> alive = m_alive;
      const auto done = [this, alive, enabled](bool ok) {
        if (alive.expired() || ok) {
          return;
        }
        m_pendingOn.reset();
        showMessage(tr(enabled ? "control-center.detail.phone.connect-failed" : "control-center.detail.phone.pause-failed"));
      };
      if (enabled) {
        m_link->connect(current->id, done);
      } else {
        m_link->disconnect(current->id, done);
      }
    });
  }

  void PhoneDetailPage::setActive(bool active) {
    m_active = active;
    if (!active) {
      m_callTick.stop();
      m_photosAsked = false;
      // A failed command's reason belongs to the press that caused it, not to the next opening.
      if (const LinkDevice* phone = device(); phone != nullptr) {
        m_link->dismissCommandError(phone->id);
      }
    }
  }

  void PhoneDetailPage::showMessage(std::string text) {
    constexpr auto kMessageTime = std::chrono::seconds(4);
    m_message = std::move(text);
    m_messageTimer.start(kMessageTime, [this] {
      m_message.clear();
      if (PanelManager::instance().isOpenPanel("control-center")) {
        requestRebuild();
      }
    });
    requestRebuild();
  }

  void PhoneDetailPage::sync() {
    if (m_focusReply) {
      m_focusReply = false;
      if (m_reply != nullptr && m_reply->inputArea() != nullptr) {
        PanelManager::instance().inputDispatcher().setFocus(m_reply->inputArea());
      }
    }
    syncCallTime();
    const LinkDevice* phone = device();
    if (m_pendingOn.has_value()
        && (*m_pendingOn == !m_link->paused(phone != nullptr ? phone->id : std::string{})
            || std::chrono::steady_clock::now() - m_pendingSince > kPendingTimeout)) {
      m_pendingOn.reset();
    }
    if (m_toggle != nullptr && phone != nullptr) {
      m_toggle->setChecked(m_pendingOn.value_or(!m_link->paused(phone->id)));
    }
    if (phone == nullptr || !phone->connected) {
      m_photosAsked = false;
      m_thumbsReady = 0;
      return;
    }
    if (m_active && !m_photosAsked) {
      m_photosAsked = true;
      m_link->requestPhotos(phone->id, kPhotoCount);
    }
    m_thumbsReady = 0;
    if (const auto* photos = m_link->photos(phone->id); photos != nullptr) {
      for (std::size_t i = 0; i < photos->size() && i < kPhotoCount; ++i) {
        m_thumbsReady += m_link->photoThumbnail(phone->id, (*photos)[i].path, kThumbnailSize) != nullptr ? 1 : 0;
      }
    }
  }

  bool PhoneDetailPage::deferRebuild() const {
    return m_reply != nullptr
        && (!m_reply->value().empty() || PanelManager::instance().inputDispatcher().focusedArea() == m_reply->inputArea());
  }

  std::string PhoneDetailPage::structureKey() const {
    const LinkDevice* phone = device();
    if (phone == nullptr) {
      return "none";
    }
    std::string key = std::format("{}|{}|{}|{}|{}|{}", phone->id, phone->name, phone->connected, m_replyId,
                                  m_link->paused(phone->id), m_link->connecting(phone->id));
    key += std::format("|p{}|{}|{}", static_cast<int>(m_link->photosState(phone->id)), m_thumbsReady, m_message);
    if (const LinkStatus* status = m_link->status(phone->id); status != nullptr) {
      key += std::format("|{}|{}|{}", status->battery, status->charging, status->network);
    }
    if (const LinkControls* controls = m_link->controls(phone->id); controls != nullptr) {
      key += "|" + controls->ringer;
    }
    key += m_link->phoneRinging(phone->id) ? "|r" : "|-";
    if (const auto call = callOf(*phone); call.has_value()) {
      const LinkDeviceInfo* info = m_link->info(phone->id);
      key += std::format("|call{}{}{}{}", call->ringing, call->caller, info != nullptr && info->callAnswer, sharesScreen());
    }
    if (const auto keys = phone->connected ? phone::toggleKeys(*m_link, phone->id) : std::nullopt; keys.has_value()) {
      for (const phone::ToggleKey& toggle : *keys) {
        key += std::format("|t{}{}{}", toggle.on, toggle.enabled, toggle.tooltip);
      }
    }
    if (const LinkCommandState* command = m_link->commandState(phone->id);
        command != nullptr && command->phase == LinkCommandState::Phase::Failed) {
      key += "|e" + command->error;
    }
    key += std::format("|{}", m_link->notificationCount(phone->id));
    for (const PhoneNotification& n : phoneNotifications(phone->id)) {
      key += std::format("|{}", n.id);
    }
    return key;
  }

  void PhoneDetailPage::addReplyForm(Flex& card, std::uint32_t id) {
    const float s = contentScale();
    auto form = notificationReplyField({
        .input = &m_reply,
        .scale = s,
        .onSend =
            [this, id](const std::string& text) {
              if (m_notifications == nullptr || !m_notifications->invokeInlineReply(id, text)) {
                return;
              }
              m_replyId = 0;
              requestRebuild();
            },
        .onCancel =
            [this] {
              m_replyId = 0;
              requestRebuild();
            },
    });
    form->setPadding(Tokens::spaceP4 * s, Tokens::componentListRowInset * s, Tokens::spaceP8 * s,
                     Tokens::componentListRowInset * s);
    card.addChild(std::move(form));
  }

  std::optional<LinkCallStatus> PhoneDetailPage::callOf(const LinkDevice& phone) const {
    auto call = m_link->activeCall();
    // A ringing call that the running Focus holds back stays on the phone, here as in the bar.
    if (call.has_value() && (call->deviceId != phone.id || (call->ringing && m_link->callHeld()))) {
      call.reset();
    }
    return call;
  }

  bool PhoneDetailPage::sharesScreen() const { return m_notifications != nullptr && m_notifications->screenShared(); }

  void PhoneDetailPage::syncCallTime() {
    const auto call = m_link != nullptr ? m_link->activeCall() : std::nullopt;
    if (m_callState == nullptr || !m_active || !call.has_value() || !call->since.has_value()) {
      m_callTick.stop();
      return;
    }
    m_callState->setText(i18n::tr("live-activity.on-call", "time", live_activity::elapsedText(*call->since)));
    if (!m_callTick.active()) {
      m_callTick.startRepeating(std::chrono::seconds(1), [] {
        if (PanelManager::instance().isOpenPanel("control-center")) {
          PanelManager::instance().refresh();
        }
      });
    }
  }

  void PhoneDetailPage::addCall(const LinkCallStatus& call) {
    const float s = contentScale();
    const std::string id = call.deviceId;
    auto caller = std::make_unique<Label>();
    caller->setFontSize(Tokens::typeBody.size * s);
    caller->setLineHeight(Tokens::typeBody.line * s);
    caller->setFontWeight(static_cast<FontWeight>(Style::glassWeight(600)));
    caller->setColor(colorSpecFromRole(ColorRole::Label1));
    caller->setMaxLines(1);
    // On a shared screen the call names nobody.
    caller->setText(sharesScreen() ? i18n::tr("live-activity.call") : call.caller);
    auto state = std::make_unique<Label>();
    state->setFontSize(Tokens::typeFootnote.size * s);
    state->setLineHeight(Tokens::typeFootnote.line * s);
    state->setColor(colorSpecFromRole(ColorRole::Label2));
    state->setMaxLines(1);
    state->setText(i18n::tr("live-activity.call-incoming"));
    m_callState = call.ringing ? nullptr : state.get();
    auto words = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F}, std::move(caller), std::move(state));
    auto headline = ui::row(
        {.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s},
        ui::glyph({.glyph = "phone", .glyphSize = Tokens::sizeSymbolL * s, .color = colorSpecFromRole(ColorRole::Label1)}),
        std::move(words)
    );

    auto buttons = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
    const auto add = [&](std::string_view glyph, const char* text, ButtonVariant variant, std::function<void()> onClick) {
      auto button = actionButton(glyph, tr(text), true, s, std::move(onClick));
      button->setVariant(variant);
      buttons->addChild(std::move(button));
    };
    const LinkDeviceInfo* info = m_link->info(id);
    if (call.ringing && info != nullptr && info->callAnswer) {
      add("phone", "control-center.detail.phone.answer", ButtonVariant::Good, [this, id] { m_link->answerCall(id); });
    }
    add("phone-off", call.ringing ? "control-center.detail.phone.decline" : "control-center.detail.phone.hang-up",
        ButtonVariant::Destructive, [this, id] { m_link->declineCall(id); });
    if (call.ringing) {
      add("bell-off", "control-center.detail.phone.silence", ButtonVariant::Default, [this, id] { m_link->muteCall(id); });
    }

    auto card = ui::column(
        {.align = FlexAlign::Stretch,
         .gap = Tokens::spaceP12 * s,
         .padding = Tokens::spaceP12 * s,
         .fill = colorSpecFromRole(ColorRole::Fill1, panelCardOpacity()),
         .radius = Style::scaledRadius(Tokens::componentListCardRadius, s)},
        std::move(headline), std::move(buttons)
    );
    addBlock(std::move(card));
    syncCallTime();
  }

  void PhoneDetailPage::build() {
    m_reply = nullptr;
    m_callState = nullptr;
    const LinkDevice* phone = device();
    if (phone == nullptr) {
      return;
    }
    const float s = contentScale();
    const std::string id = phone->id;
    const bool connected = phone->connected;

    auto chipRow = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    if (!connected) {
      chipRow->addChild(chip("device-mobile-off", statusText(*phone), s, panelCardOpacity()));
    } else {
      const LinkStatus* status = m_link->status(id);
      if (status != nullptr) {
        chipRow->addChild(chip(phone::glyph(*phone, status), phone::batteryText(*status), s, panelCardOpacity()));
        chipRow->addChild(chip("wifi", capitalized(i18n::tr("bar.widgets.phone.network-" + status->network)), s, panelCardOpacity()));
      }
      const LinkControls* controls = m_link->controls(id);
      if (controls != nullptr && !controls->ringer.empty()) {
        chipRow->addChild(chip(phone::ringerGlyph(controls->ringer), i18n::tr("bar.widgets.phone.ringer-" + controls->ringer), s, panelCardOpacity()));
      }
    }
    addBlock(std::move(chipRow));
    if (const auto call = connected ? callOf(*phone) : std::nullopt; call.has_value()) {
      addCall(*call);
    }

    // Three buttons do not fit one row at 360 without ellipsis: two on the first, one full width on the second.
    const bool ringing = m_link->phoneRinging(id);
    auto buttons = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
    buttons->addChild(ui::row(
        {.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s},
        actionButton("bell-ringing", i18n::tr(ringing ? "bar.widgets.phone.stop-ring" : "bar.widgets.phone.ring"), connected, s,
                     [this, id, ringing] {
                       m_link->ring(id, !ringing);
                       requestRebuild();
                     }),
        actionButton("clipboard", i18n::tr("bar.widgets.phone.send-clipboard"), connected, s,
                     [this, id] { m_link->shareClipboard(id); })));
    buttons->addChild(ui::row(
        {.align = FlexAlign::Stretch},
        actionButton("file-upload", tr("control-center.detail.phone.files"), connected, s, [this, id] {
          FileDialogOptions options;
          options.mode = FileDialogMode::Open;
          options.title = tr("control-center.detail.phone.files-title");
          (void)FileDialog::open(std::move(options), [this, id](std::optional<std::filesystem::path> picked) {
            if (picked.has_value() && m_link != nullptr) {
              (void)m_link->sendFiles(id, {picked->string()});
            }
          });
        })));
    // Wi-Fi, Bluetooth and the torch fit one row at 360: their names are short.
    if (const auto keys = connected ? phone::toggleKeys(*m_link, id) : std::nullopt; keys.has_value()) {
      auto toggles = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
      for (const phone::ToggleKey& key : *keys) {
        auto button = actionButton(key.glyph, i18n::tr(key.label), key.enabled, s,
                                   [this, id, command = std::string(key.command), on = key.on] {
                                     m_link->sendSystemCommand(id, command, on ? 0 : 1);
                                   });
        button->setSelected(key.on);
        button->setTooltip(i18n::tr(key.tooltip));
        toggles->addChild(std::move(button));
      }
      buttons->addChild(std::move(toggles));
    }
    addBlock(std::move(buttons));
    // Rulebook 9.13: an error shows where it happened, with the action that fixes it.
    if (const LinkCommandState* command = connected ? m_link->commandState(id) : nullptr;
        command != nullptr && command->phase == LinkCommandState::Phase::Failed) {
      auto reason = std::make_unique<Label>();
      reason->setFontSize(Tokens::typeFootnote.size * s);
      reason->setLineHeight(Tokens::typeFootnote.line * s);
      reason->setColor(colorSpecFromRole(ColorRole::Label1));
      reason->setMaxLines(2);
      reason->setText(command->error);
      reason->setFlexGrow(1.0F);
      auto retry = std::make_unique<Button>();
      retry->setVariant(ButtonVariant::Ghost);
      retry->setText(i18n::tr("bar.widgets.phone.try-again"));
      retry->setFontSize(Tokens::typeFootnote.size * s);
      retry->setOnClick([this, id, again = command->command, value = command->value] {
        m_link->sendSystemCommand(id, again, value);
      });
      addBlock(ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s},
                       ui::glyph({.glyph = "alert-circle", .glyphSize = Tokens::sizeSymbol * s,
                                  .color = colorSpecFromRole(ColorRole::DangerText)}),
                       std::move(reason), std::move(retry)));
    }

    if (!m_message.empty()) {
      auto note = std::make_unique<Label>();
      note->setFontSize(Tokens::typeFootnote.size * s);
      note->setLineHeight(Tokens::typeFootnote.line * s);
      note->setColor(colorSpecFromRole(ColorRole::Label2));
      note->setText(m_message);
      auto inset = std::make_unique<Flex>();
      inset->setPadding(0.0F, 0.0F, 0.0F, (Tokens::componentListCardPadding + Tokens::componentListRowInset) * s);
      inset->addChild(std::move(note));
      addBlock(std::move(inset));
    }
    if (!connected) {
      return;
    }
    const LinkPhotosState photosState = m_link->photosState(id);
    if (photosState == LinkPhotosState::Denied || photosState == LinkPhotosState::Unavailable) {
      auto note = std::make_unique<Label>();
      note->setFontSize(Tokens::typeFootnote.size * s);
      note->setLineHeight(Tokens::typeFootnote.line * s);
      note->setColor(colorSpecFromRole(ColorRole::Label2));
      note->setText(tr(photosState == LinkPhotosState::Denied ? "control-center.detail.phone.photos-denied"
                                                              : "control-center.detail.phone.photos-unavailable"));
      auto inset = std::make_unique<Flex>();
      inset->setPadding(0.0F, 0.0F, 0.0F, (Tokens::componentListCardPadding + Tokens::componentListRowInset) * s);
      inset->addChild(std::move(note));
      addBlock(std::move(inset));
    }
    if (const auto* photos = m_link->photos(id); photos != nullptr && !photos->empty()) {
      auto section = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::componentListHeaderGap * s});
      auto header = std::make_unique<Label>();
      header->setFontSize(Tokens::typeFootnote.size * s);
      header->setLineHeight(Tokens::typeFootnote.line * s);
      header->setFontWeight(static_cast<FontWeight>(Style::glassWeight(600)));
      header->setColor(colorSpecFromRole(ColorRole::Label2));
      header->setText(tr("control-center.detail.phone.recent-photos"));
      auto inset = std::make_unique<Flex>();
      inset->setPadding(0.0F, 0.0F, 0.0F, (Tokens::componentListCardPadding + Tokens::componentListRowInset) * s);
      inset->addChild(std::move(header));
      section->addChild(std::move(inset));
      auto thumbs = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
      for (std::size_t i = 0; i < photos->size() && i < kPhotoCount; ++i) {
        const LinkPhoto& photo = (*photos)[i];
        auto tile = std::make_unique<Button>();
        tile->setVariant(ButtonVariant::Default);
        tile->setPadding(0.0F);
        tile->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
        tile->setMinHeight(Tokens::spaceP64 * s);
        tile->setFlexGrow(1.0F);
        auto image = std::make_unique<Image>();
        image->setFit(ImageFit::Cover);
        image->setSize(Tokens::spaceP64 * 1.2F * s, Tokens::spaceP64 * s);
        image->setRadius(Style::scaledRadius(Tokens::componentButtonRadius, s));
        image->setParticipatesInLayout(false);
        if (auto thumb = m_link->photoThumbnail(id, photo.path, kThumbnailSize); thumb != nullptr) {
          bindImage(image.get(), {}, static_cast<int>(kThumbnailSize), std::move(thumb));
        }
        tile->addChild(std::move(image));
        tile->setOnClick([this, id, path = photo.path] {
          m_link->savePhoto(id, path, [this, alive = std::weak_ptr<int>(m_alive)](LinkSaveResult result) {
            if (alive.expired()) {
              return;
            }
            showMessage(tr(result == LinkSaveResult::Saved    ? "control-center.detail.phone.photo-saved"
                           : result == LinkSaveResult::Denied ? "control-center.detail.phone.photos-denied"
                                                              : "control-center.detail.phone.photo-failed"));
          });
        });
        thumbs->addChild(std::move(tile));
      }
      section->addChild(std::move(thumbs));
      addBlock(std::move(section));
    }
    const std::vector<PhoneNotification> shown = phoneNotifications(id);
    const std::uint32_t count = m_link->notificationCount(id);
    if (shown.empty() && count == 0) {
      Flex* empty = addGroup(tr("control-center.detail.phone.notifications-title"));
      auto title = std::make_unique<Label>();
      title->setFontSize(Tokens::typeBody.size * s);
      title->setLineHeight(Tokens::typeBody.line * s);
      title->setFontWeight(static_cast<FontWeight>(Style::glassWeight(600)));
      title->setColor(colorSpecFromRole(ColorRole::Label1));
      title->setText(tr("control-center.detail.phone.no-notifications"));
      auto body = std::make_unique<Label>();
      body->setFontSize(Tokens::typeFootnote.size * s);
      body->setLineHeight(Tokens::typeFootnote.line * s);
      body->setColor(colorSpecFromRole(ColorRole::Label2));
      body->setText(tr("control-center.detail.phone.no-notifications-body"));
      auto column = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center}, std::move(title), std::move(body));
      column->setPadding(Tokens::spaceP16 * s, 0.0F);
      empty->addChild(std::move(column));
      return;
    }
    Flex* card = addGroup(tr("control-center.detail.phone.notifications-title"));
    for (const PhoneNotification& n : shown) {
      DetailRow row;
      row.avatarImage = n.image;
      row.avatarIcons = n.icons;
      row.title = n.title;
      row.secondary = n.body;
      if (n.canReply) {
        row.trailing = tr("control-center.detail.phone.reply");
        row.onClick = [this, nid = n.id] {
          m_replyId = m_replyId == nid ? 0 : nid;
          m_focusReply = m_replyId != 0;
          requestRebuild();
        };
      }
      addRow(*card, row);
      if (n.canReply && m_replyId == n.id) {
        addReplyForm(*card, n.id);
      }
    }
  }

  std::vector<DetailPage::FooterButton> PhoneDetailPage::footerButtons() {
    return {{tr("control-center.detail.phone.open-link"), [] { LinkService::openApp(); }}};
  }

  // ---- Night Light ----

  namespace {

    // The ends of the warmth slider: just under daylight, and a candle.
    constexpr float kCoolNight = 6000.0F;
    constexpr float kWarmNight = 1900.0F;

  } // namespace

  NightLightDetailPage::NightLightDetailPage(ConfigService* config, const ShortcutServices& shortcuts)
      : m_config(config), m_gamma(shortcuts.nightLight) {
    if (m_gamma != nullptr) {
      m_shortcut = ShortcutRegistry::create("nightlight", shortcuts);
    }
  }

  NightLightDetailPage::~NightLightDetailPage() = default;

  bool NightLightDetailPage::on() const { return m_gamma != nullptr && (m_gamma->enabled() || m_gamma->forceEnabled()); }

  std::unique_ptr<Flex> NightLightDetailPage::createHeaderActions() {
    return headerToggle(m_toggle, on(), contentScale(), [this](bool enabled) {
      if (m_gamma != nullptr && enabled != on()) {
        m_gamma->setEnabled(enabled);
      }
      requestRebuild();
    });
  }

  void NightLightDetailPage::sync() {
    if (m_toggle != nullptr) {
      m_toggle->setChecked(on());
      m_toggle->setEnabled(m_shortcut != nullptr && m_shortcut->enabled());
    }
  }

  std::string NightLightDetailPage::structureKey() const {
    if (m_shortcut == nullptr || !m_shortcut->enabled()) {
      return "unavailable";
    }
    return std::format("{}|{}|{}|{}", m_gamma->enabled(), m_gamma->forceEnabled(), m_shortcut->displayLabel(),
                       m_config != nullptr && m_config->config().nightlight.adaptive);
  }

  void NightLightDetailPage::build() {
    if (m_shortcut == nullptr || !m_shortcut->enabled()) {
      addEmpty("nightlight-on", tr("control-center.detail.night-light.unavailable"),
               tr("control-center.detail.night-light.unavailable-body"));
      return;
    }
    const bool forced = m_gamma->forceEnabled();
    Flex* card = addGroup();
    DetailRow schedule;
    schedule.glyph = "sunset";
    schedule.title = tr("control-center.detail.night-light.schedule");
    schedule.selected = on() && !forced;
    if (schedule.selected && m_gamma->nextSwitch().has_value()) {
      schedule.secondary = m_shortcut->displayLabel();
    }
    schedule.onClick = [this] {
      // From always on the schedule needs the forced mode off first.
      m_gamma->setForceEnabled(false);
      m_gamma->setEnabled(true);
      requestRebuild();
    };
    addRow(*card, schedule);
    DetailRow always;
    always.glyph = "nightlight-forced";
    always.title = tr("control-center.detail.night-light.always");
    always.selected = forced;
    always.onClick = [this] {
      m_gamma->setForceEnabled(true);
      requestRebuild();
    };
    addRow(*card, always);
    if (m_config == nullptr) {
      return;
    }
    Flex* look = addGroup();
    DetailSliderRow warmth;
    warmth.glyph = "temperature";
    warmth.title = tr("control-center.detail.night-light.warmth");
    warmth.value = [this]() -> std::optional<float> {
      const auto kelvin = static_cast<float>(m_config->config().nightlight.nightTemperature);
      return std::clamp((kCoolNight - kelvin) / (kCoolNight - kWarmNight), 0.0F, 1.0F);
    };
    warmth.onChange = [this](float value) {
      const auto kelvin = static_cast<std::int64_t>(std::lround((kCoolNight - value * (kCoolNight - kWarmNight)) / 50.0F) * 50);
      m_config->setOverride({"nightlight", "temperature_night"}, kelvin);
    };
    addSliderRow(*look, warmth);
    DetailRow room;
    room.glyph = "room-light";
    room.title = tr("control-center.shortcuts.room-light");
    room.secondary = tr("control-center.detail.night-light.room-light-body");
    room.toggle = m_config->config().nightlight.adaptive;
    room.onToggle = [this](bool enabled) { m_config->setOverride({"nightlight", "adaptive"}, enabled); };
    addRow(*look, room);
  }

  std::vector<DetailPage::FooterButton> NightLightDetailPage::footerButtons() {
    return {{tr("control-center.detail.display.settings"), [] { openSettings("displays"); }}};
  }

  // ---- Caffeine ----

  std::unique_ptr<Flex> CaffeineDetailPage::createHeaderActions() {
    return headerToggle(m_toggle, m_inhibitor != nullptr && m_inhibitor->enabled(), contentScale(), [this](bool enabled) {
      if (m_inhibitor != nullptr && enabled != m_inhibitor->enabled()) {
        m_inhibitor->setEnabled(enabled);
      }
      requestRebuild();
    });
  }

  void CaffeineDetailPage::sync() {
    if (m_toggle != nullptr && m_inhibitor != nullptr) {
      m_toggle->setChecked(m_inhibitor->enabled());
      m_toggle->setEnabled(m_inhibitor->available());
    }
  }

  std::string CaffeineDetailPage::structureKey() const {
    if (m_inhibitor == nullptr) {
      return "none";
    }
    const auto end = m_inhibitor->end();
    return std::format("{}|{}|{}|{}|{}", m_inhibitor->available(), m_inhibitor->enabled(),
                       end.has_value() ? control_center::clockTime(*end) : std::string{}, m_inhibitor->lidAvailable(),
                       m_inhibitor->lidKeepAwake());
  }

  void CaffeineDetailPage::build() {
    if (m_inhibitor == nullptr || !m_inhibitor->available()) {
      addEmpty("caffeine-on", tr("control-center.detail.caffeine.unavailable"),
               tr("control-center.detail.caffeine.unavailable-body"));
      return;
    }
    const auto end = m_inhibitor->end();
    if (!end.has_value()) {
      m_picked = std::chrono::minutes{0};
    }
    struct Choice {
      const char* title;
      std::chrono::minutes duration; // 0 = without an end
    };
    static constexpr std::array<Choice, 4> kChoices{{
        {"control-center.detail.caffeine.thirty-minutes", std::chrono::minutes{30}},
        {"control-center.detail.caffeine.one-hour", std::chrono::minutes{60}},
        {"control-center.detail.caffeine.two-hours", std::chrono::minutes{120}},
        {"control-center.detail.caffeine.until-off", std::chrono::minutes{0}},
    }};
    Flex* card = addGroup(tr("control-center.detail.caffeine.keep-on"));
    for (const Choice& choice : kChoices) {
      DetailRow row;
      row.glyph = choice.duration.count() > 0 ? "clock" : "caffeine-on";
      row.title = tr(choice.title);
      row.selected = m_inhibitor->enabled() && end.has_value() == (choice.duration.count() > 0) && m_picked == choice.duration;
      if (row.selected && end.has_value()) {
        row.trailing = i18n::tr("control-center.quick.until", "time", control_center::clockTime(*end));
      }
      row.onClick = [this, duration = choice.duration] {
        m_picked = duration;
        if (duration.count() > 0) {
          m_inhibitor->enableUntil(std::chrono::system_clock::now() + duration);
        } else {
          m_inhibitor->setEnabled(true);
        }
        requestRebuild();
      };
      addRow(*card, row);
    }
    if (m_inhibitor->lidAvailable()) {
      Flex* lid = addGroup();
      DetailRow row;
      row.glyph = "device-laptop";
      row.title = tr("control-center.shortcuts.lid-keep-awake");
      row.toggle = m_inhibitor->lidKeepAwake();
      row.onToggle = [this](bool enabled) { m_inhibitor->setLidKeepAwake(enabled); };
      addRow(*lid, row);
    }
  }

  std::vector<DetailPage::FooterButton> CaffeineDetailPage::footerButtons() {
    return {{tr("control-center.detail.power.settings"), [] { openSettings("power"); }}};
  }

  // ---- VPN ----

  std::string VpnDetailPage::structureKey() const {
    if (m_network == nullptr) {
      return "none";
    }
    std::string key;
    for (const VpnConnectionInfo& vpn : m_network->vpnConnections()) {
      key += std::format("|{}:{}{}{}", vpn.name, vpn.active, vpn.connected, vpn.dropped);
      key += vpn.failure.has_value() ? static_cast<char>('a' + static_cast<int>(*vpn.failure)) : '-';
    }
    return key;
  }

  void VpnDetailPage::build() {
    if (m_network == nullptr || m_network->vpnConnections().empty()) {
      addEmpty("shield", tr("control-center.detail.vpn.none"), tr("control-center.detail.vpn.none-body"));
      return;
    }
    Flex* card = addGroup();
    for (const VpnConnectionInfo& vpn : m_network->vpnConnections()) {
      DetailRow row;
      row.glyph = vpn.connected ? "shield-check" : "shield";
      row.title = vpn.name;
      row.secondary = vpn.connected ? tr("control-center.detail.vpn.connected")
          : vpn.active              ? tr("control-center.detail.vpn.connecting")
          : vpn.dropped             ? tr("control-center.detail.vpn.dropped")
          : vpn.failure.has_value() ? tr("control-center.detail.vpn.failed")
                                    : std::string{};
      row.toggle = vpn.active;
      row.onToggle = [this, vpn](bool on) {
        if (!on) {
          (void)m_network->deactivateVpnConnection(vpn);
          return;
        }
        // The one-press control turns this one on next time.
        if (m_config != nullptr) {
          (void)m_config->setStateString("control_center", "last_vpn", vpn.name);
        }
        (void)m_network->activateVpnConnection(vpn);
      };
      addRow(*card, row);
    }
  }

  std::vector<DetailPage::FooterButton> VpnDetailPage::footerButtons() {
    return {{tr("control-center.detail.vpn.settings"), [] { openSettings("network"); }}};
  }

  // ---- Display ----

  DisplayDetailPage::DisplayDetailPage(BrightnessService* brightness, const ShortcutServices& shortcuts)
      : m_brightness(brightness), m_darkMode(ShortcutRegistry::create("dark_mode", shortcuts)) {
    if (shortcuts.nightLight != nullptr) {
      m_nightLight = ShortcutRegistry::create("nightlight", shortcuts);
    }
  }

  DisplayDetailPage::~DisplayDetailPage() = default;

  std::string DisplayDetailPage::structureKey() const {
    std::string key;
    if (m_brightness != nullptr) {
      for (const BrightnessDisplay& display : m_brightness->displays()) {
        if (display.controllable) {
          key += display.id + "|" + display.label + "|";
        }
      }
    }
    for (const Shortcut* shortcut : {m_darkMode.get(), m_nightLight.get()}) {
      if (shortcut != nullptr) {
        key += std::format("{}{}|{}", shortcut->id(), shortcut->active() ? 1 : 0, shortcut->displayLabel());
      }
    }
    return key;
  }

  void DisplayDetailPage::build() {
    const auto& displays = m_brightness != nullptr ? m_brightness->displays() : std::vector<BrightnessDisplay>{};
    Flex* sliders = nullptr;
    for (const BrightnessDisplay& display : displays) {
      if (!display.controllable) {
        continue;
      }
      if (sliders == nullptr) {
        sliders = addGroup(tr("control-center.detail.display.brightness"));
      }
      DetailSliderRow row;
      row.glyph = "sun";
      row.title = display.label;
      row.value = [this, id = display.id]() -> std::optional<float> {
        const BrightnessDisplay* current = m_brightness->findDisplay(id);
        return current != nullptr ? std::optional<float>(current->brightness) : std::nullopt;
      };
      row.onChange = [this, id = display.id](float value) { m_brightness->setBrightness(id, value); };
      addSliderRow(*sliders, row);
    }
    Flex* card = addGroup();
    for (Shortcut* shortcut : {m_darkMode.get(), m_nightLight.get()}) {
      if (shortcut == nullptr) {
        continue;
      }
      DetailRow row;
      row.glyph = std::string(shortcut->currentIcon());
      row.title = shortcut->defaultLabel();
      row.trailing = shortcut->active() ? tr("control-center.detail.display.on") : tr("control-center.detail.display.off");
      row.selected = shortcut->active();
      row.onClick = [this, shortcut] {
        shortcut->onClick();
        requestRebuild();
      };
      addRow(*card, row);
    }
  }

  std::vector<DetailPage::FooterButton> DisplayDetailPage::footerButtons() {
    return {{tr("control-center.detail.display.settings"), [] { openSettings("displays"); }}};
  }

  // ---- System ----

  SystemDetailPage::~SystemDetailPage() { retain(false); }

  void SystemDetailPage::setActive(bool active) {
    retain(active);
    if (active) {
      m_tick.startRepeating(std::chrono::seconds(1), [] { PanelManager::instance().requestUpdateOnly(); });
    } else {
      m_tick.stop();
    }
  }

  void SystemDetailPage::retain(bool on) {
    if (m_monitor == nullptr || on == m_retained) {
      return;
    }
    m_retained = on;
    if (on) {
      m_monitor->retainSampling();
      m_monitor->retainCpuTemp();
      m_monitor->retainGpuUsage();
      m_monitor->retainDiskPath("/");
      return;
    }
    m_monitor->releaseSampling();
    m_monitor->releaseCpuTemp();
    m_monitor->releaseGpuUsage();
    m_monitor->releaseDiskPath("/");
  }

  std::string SystemDetailPage::structureKey() const {
    if (m_monitor == nullptr) {
      return "unavailable";
    }
    const SystemStats stats = m_monitor->latest();
    return std::format("{}|{}|{}", stats.gpuUsagePercent.has_value(), stats.cpuTempC.has_value(),
                       m_monitor->diskStats("/").has_value());
  }

  namespace {
    std::string percentText(double percent) { return std::format("{} %", std::lround(percent)); }

    std::string diskText(const SystemMonitorService& monitor) {
      const std::uint64_t total = monitor.diskTotalBytes("/");
      const std::uint64_t free = monitor.diskAvailBytes("/");
      return FormatUnits::formatDecimalBytesUsage(static_cast<double>(total - std::min(free, total)), static_cast<double>(total));
    }

    std::string networkText(const SystemStats& stats) {
      return std::format("{} ↓ · {} ↑", FormatUnits::formatDecimalBytesPerSecond(stats.netRxBytesPerSec),
                         FormatUnits::formatDecimalBytesPerSecond(stats.netTxBytesPerSec));
    }

    std::string temperatureText(double celsius) { return std::format("{} °C", std::lround(celsius)); }

    // A live value of a page that stays as built.
    void showValue(Label* label, const std::string& text) {
      if (label != nullptr && label->text() != text) {
        label->setText(text);
        PanelManager::instance().requestLayout();
      }
    }
  } // namespace

  void SystemDetailPage::releaseControls() { m_values = {}; }

  void SystemDetailPage::sync() {
    if (m_monitor == nullptr || m_values.cpu.ring == nullptr) {
      return;
    }
    const SystemStats stats = m_monitor->latest();
    const auto show = [](const Meter& meter, double percent) {
      if (meter.ring != nullptr) {
        meter.ring->setProgress(std::clamp(static_cast<float>(percent) / 100.0F, 0.0F, 1.0F));
        showValue(meter.value, percentText(percent));
      }
    };
    show(m_values.cpu, stats.cpuUsagePercent);
    show(m_values.memory, stats.ramUsagePercent);
    show(m_values.gpu, stats.gpuUsagePercent.value_or(0.0));
    if (m_values.disk != nullptr) {
      showValue(m_values.disk, diskText(*m_monitor));
    }
    showValue(m_values.network, networkText(stats));
    showValue(m_values.temperature, temperatureText(stats.cpuTempC.value_or(0.0)));
    PanelManager::instance().requestRedraw();
  }

  void SystemDetailPage::build() {
    m_values = {};
    if (m_monitor == nullptr) {
      addEmpty("activity-heartbeat", tr("control-center.detail.system.unavailable"), {});
      return;
    }
    const float s = contentScale();
    const SystemStats stats = m_monitor->latest();
    Flex* card = addGroup();
    auto rings = ui::row({.align = FlexAlign::Start, .justify = FlexJustify::Center, .gap = Tokens::spaceP32 * s,
                          .paddingV = Tokens::spaceP12 * s});
    const auto addRing = [&](Meter& meter, float percent, const char* nameKey) {
      const float size = (Tokens::spaceP64 + Tokens::spaceP8) * s;
      auto cell = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
      auto stack = std::make_unique<Flex>();
      stack->setMinWidth(size);
      stack->setMinHeight(size);
      for (const bool value : {false, true}) {
        auto ring = std::make_unique<CountdownRing>();
        ring->setRingSize(size);
        ring->setThickness(Tokens::spaceP8 * s);
        ring->setProgress(value ? std::clamp(percent / 100.0F, 0.0F, 1.0F) : 1.0F);
        ring->setColor(colorSpecFromRole(value ? ColorRole::AccentText : ColorRole::Fill2));
        if (value) {
          ring->setParticipatesInLayout(false);
          meter.ring = ring.get();
        }
        stack->addChild(std::move(ring));
      }
      cell->addChild(std::move(stack));
      cell->addChild(ui::label({.out = &meter.value, .text = percentText(percent), .fontSize = Tokens::typeHeadline.size * s,
                                .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1)}));
      cell->addChild(ui::label({.text = tr(nameKey), .fontSize = Tokens::typeFootnote.size * s,
                                .color = colorSpecFromRole(ColorRole::Label2)}));
      rings->addChild(std::move(cell));
    };
    addRing(m_values.cpu, static_cast<float>(stats.cpuUsagePercent), "control-center.detail.system.cpu");
    addRing(m_values.memory, static_cast<float>(stats.ramUsagePercent), "control-center.detail.system.memory");
    if (stats.gpuUsagePercent.has_value()) {
      addRing(m_values.gpu, static_cast<float>(*stats.gpuUsagePercent), "control-center.detail.system.gpu");
    }
    card->addChild(std::move(rings));

    Flex* rows = addGroup();
    if (m_monitor->diskStats("/").has_value()) {
      addRow(*rows, {.glyph = "database",
                     .title = tr("control-center.detail.system.disk"),
                     .trailing = diskText(*m_monitor),
                     .trailingLabel = &m_values.disk});
    }
    addRow(*rows, {.glyph = "network",
                   .title = tr("control-center.detail.system.network"),
                   .trailing = networkText(stats),
                   .trailingLabel = &m_values.network});
    if (stats.cpuTempC.has_value()) {
      addRow(*rows, {.glyph = "temperature",
                     .title = tr("control-center.detail.system.temperature"),
                     .trailing = temperatureText(*stats.cpuTempC),
                     .trailingLabel = &m_values.temperature});
    }
  }

  std::vector<DetailPage::FooterButton> SystemDetailPage::footerButtons() {
    return {{tr("control-center.detail.system.activity"), [this] {
      if (m_ipc != nullptr) {
        const IpcService::InvocationScope scope(*m_ipc, IpcInvocationContext{.userInput = true});
        (void)m_ipc->execute("activity-open");
      }
    }}};
  }

  // ---- Screen Time ----

  namespace {
    std::string formatScreenTime(std::chrono::seconds total) {
      const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(total).count();
      if (minutes < 60) {
        return i18n::tr("control-center.detail.screen-time.minutes", "minutes", static_cast<int>(minutes));
      }
      return i18n::tr("control-center.detail.screen-time.hours", "hours", static_cast<int>(minutes / 60), "minutes",
                      static_cast<int>(minutes % 60));
    }
  } // namespace

  void ScreenTimeDetailPage::setActive(bool active) {
    if (active) {
      // The service records once a minute; the page follows while shown.
      m_tick.startRepeating(std::chrono::seconds(30), [] { PanelManager::instance().requestUpdateOnly(); });
    } else {
      m_tick.stop();
    }
  }

  std::string ScreenTimeDetailPage::structureKey() const {
    if (m_screenTime == nullptr || !m_screenTime->enabled()) {
      return "off";
    }
    const ScreenTimeSnapshot week = m_screenTime->snapshot(14);
    std::string key = std::to_string(week.total.count());
    for (const auto& bucket : week.buckets) {
      key += "|" + std::to_string(bucket.count() / 60);
    }
    return key;
  }

  void ScreenTimeDetailPage::build() {
    if (m_screenTime == nullptr || !m_screenTime->enabled()) {
      addEmpty("hourglass", tr("control-center.detail.screen-time.off"), tr("control-center.detail.screen-time.off-body"));
      return;
    }
    const float s = contentScale();
    const ScreenTimeSnapshot fortnight = m_screenTime->snapshot(14);
    const std::size_t n = fortnight.buckets.size();
    const std::size_t split = n >= 7 ? n - 7 : 0;
    std::chrono::seconds thisWeek{0};
    std::chrono::seconds lastWeek{0};
    std::chrono::seconds peak{0};
    for (std::size_t i = 0; i < n; ++i) {
      (i >= split ? thisWeek : lastWeek) += fortnight.buckets[i];
      if (i >= split) {
        peak = std::max(peak, fortnight.buckets[i]);
      }
    }
    const std::chrono::seconds today = n > 0 ? fortnight.buckets.back() : std::chrono::seconds{0};

    Flex* card = addGroup();
    auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = Tokens::spaceP12 * s});
    auto top = ui::row({.align = FlexAlign::End, .justify = FlexJustify::SpaceBetween});
    top->addChild(ui::label({.text = formatScreenTime(today), .fontSize = Tokens::typeHero.size * s,
                             .fontWeight = FontWeight::Light, .color = colorSpecFromRole(ColorRole::Label1)}));
    top->addChild(ui::label({.text = tr("control-center.detail.screen-time.today"), .fontSize = Tokens::typeFootnote.size * s,
                             .color = colorSpecFromRole(ColorRole::Label2)}));
    body->addChild(std::move(top));
    std::string average = i18n::tr("control-center.detail.screen-time.average", "time", formatScreenTime(thisWeek / 7));
    if (lastWeek.count() > 0) {
      const long change = std::lround(100.0 * static_cast<double>(thisWeek.count() - lastWeek.count())
                                      / static_cast<double>(lastWeek.count()));
      average += " · " + i18n::tr(change >= 0 ? "control-center.detail.screen-time.more" : "control-center.detail.screen-time.less",
                                  "percent", static_cast<int>(std::abs(change)));
    }
    body->addChild(ui::label({.text = average, .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .ellipsize = TextEllipsize::End}));
    const float barsHeight = (Tokens::spaceP64 + Tokens::spaceP32) * s;
    auto bars = ui::row({.align = FlexAlign::End, .justify = FlexJustify::SpaceBetween, .paddingH = Tokens::spaceP8 * s});
    auto days = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween, .paddingH = Tokens::spaceP8 * s});
    for (std::size_t i = split; i < n; ++i) {
      const float share = peak.count() > 0 ? static_cast<float>(fortnight.buckets[i].count()) / static_cast<float>(peak.count()) : 0.0F;
      auto column = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::End, .minHeight = barsHeight});
      column->addChild(ui::box({.fill = colorSpecFromRole(i + 1 == n ? ColorRole::Accent : ColorRole::Fill3),
                                .radius = Tokens::spaceP4 * s, .width = (Tokens::spaceP24 + Tokens::spaceP4) * s,
                                .height = std::max(Tokens::spaceP4, share * barsHeight / s) * s}));
      bars->addChild(std::move(column));
      const std::string dayKey = i < fortnight.bucketDayKeys.size() ? fortnight.bucketDayKeys[i] : std::string();
      days->addChild(ui::label({.text = dayKey.empty() ? std::string() : ScreenTimeService::dayDisplayName(dayKey).substr(0, 1),
                                .fontSize = Tokens::typeCaption.size * s, .fontWeight = FontWeight::SemiBold,
                                .color = colorSpecFromRole(ColorRole::Label3), .width = (Tokens::spaceP24 + Tokens::spaceP4) * s,
                                .textAlign = TextAlign::Center}));
    }
    body->addChild(std::move(bars));
    body->addChild(std::move(days));
    card->addChild(std::move(body));

    const ScreenTimeSnapshot day = m_screenTime->snapshot(1);
    if (!day.apps.empty()) {
      Flex* apps = addGroup(tr("control-center.detail.screen-time.most-used"));
      for (std::size_t i = 0; i < std::min<std::size_t>(day.apps.size(), 3); ++i) {
        const ScreenTimeAppUsage& app = day.apps[i];
        addRow(*apps, {.title = app.displayName, .trailing = formatScreenTime(app.total), .avatarIcons = {app.appKey}});
      }
    }
  }

  std::vector<DetailPage::FooterButton> ScreenTimeDetailPage::footerButtons() { return {}; }

  // ---- Media ----

  namespace {
    std::string clockText(std::int64_t us) { return formatClockTime(us / 1'000'000); }

    std::unique_ptr<Button> mediaButton(std::string_view glyphName, float box, float s, bool enabled,
                                        std::function<void()> onClick, bool filled = false) {
      auto b = std::make_unique<Button>();
      b->setVariant(filled ? ButtonVariant::Default : ButtonVariant::Ghost);
      b->setGlyph(glyphName);
      b->setGlyphSize(Tokens::sizeSymbol * (filled ? 1.25F : 1.0F) * s);
      b->setControlHeight(box * s);
      b->setMinWidth(box * s);
      b->setRadius(box * 0.5F * s);
      b->setEnabled(enabled);
      b->setOnClick(std::move(onClick));
      return b;
    }
  } // namespace

  void MediaDetailPage::setActive(bool active) {
    if (active) {
      // MprisService polls Position about once a second; the seek line follows while shown.
      m_tick.startRepeating(std::chrono::seconds(1), [] { PanelManager::instance().requestUpdateOnly(); });
    } else {
      m_tick.stop();
    }
  }

  std::string MediaDetailPage::structureKey() const {
    if (m_mpris == nullptr) {
      return "none";
    }
    std::string key;
    for (const MprisPlayerInfo& player : m_mpris->listPlayers()) {
      key += std::format("{}|{}|{}|{}|{}|{}|{}|{}|{}|", player.busName, player.identity, playbackStatusName(player.playbackStatus),
                         player.title, joinedArtists(player.artists), player.album, mpris::effectiveArtUrl(player),
                         player.shuffle, player.loopStatus);
      key += std::format("{}{}{}{}{}{}{};", player.canSeek, player.canControl, player.canGoPrevious, player.canGoNext, player.canPlay,
                         player.canPause, player.lengthUs > 0);
    }
    if (const auto active = m_mpris->activePlayer(); active.has_value()) {
      key += std::format("*{}|{}|{}", active->busName, active->nativePresentOwner, active->nativePresentEpoch);
    }
    return key;
  }

  void MediaDetailPage::releaseControls() {
    m_seek = nullptr;
    m_elapsed = nullptr;
    m_left = nullptr;
  }

  // The line and the times follow the playback, or the hand that moves the line.
  void MediaDetailPage::sync() {
    const auto player = m_mpris != nullptr && m_seek != nullptr ? m_mpris->activePlayer() : std::nullopt;
    if (!player.has_value() || player->lengthUs <= 0) {
      return;
    }
    const auto length = static_cast<double>(player->lengthUs);
    if (!m_seek->dragging()) {
      m_syncing = true;
      m_seek->setValue(std::clamp(static_cast<double>(player->positionUs) / length, 0.0, 1.0));
      m_syncing = false;
    }
    showTimes(static_cast<std::int64_t>(m_seek->value() * length), player->lengthUs);
  }

  void MediaDetailPage::showTimes(std::int64_t positionUs, std::int64_t lengthUs) {
    showValue(m_elapsed, clockText(positionUs));
    showValue(m_left, "-" + clockText(lengthUs - positionUs));
  }

  void MediaDetailPage::seekTo(const std::string& bus, std::int64_t lengthUs) {
    if (m_seek != nullptr) {
      (void)m_mpris->setPosition(bus, static_cast<std::int64_t>(m_seek->value() * static_cast<double>(lengthUs)));
    }
  }

  void MediaDetailPage::build() {
    releaseControls();
    const std::optional<MprisPlayerInfo> player = m_mpris != nullptr ? m_mpris->activePlayer() : std::nullopt;
    if (!player.has_value()) {
      addEmpty("disc", tr("control-center.detail.media.empty"), tr("control-center.detail.media.empty-body"));
      return;
    }
    const float s = contentScale();
    const std::string bus = player->busName;
    Flex* card = addGroup();
    const float bodyPadding = Tokens::spaceP8 * s;
    auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .padding = bodyPadding});

    auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
    const float art = Tokens::spaceP64 * s;
    const float artRadius = Style::innerRadius(
        Style::scaledRadius(Tokens::componentListCardRadius, s), Tokens::componentListCardPadding * s + bodyPadding, s
    );
    const std::string path = mpris::resolveArtworkSource(m_http, m_pendingArt, mpris::effectiveArtUrl(*player), [this] {
      requestRebuild();
      PanelManager::instance().refresh();
    }, m_alive);
    auto artBox = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center,
                           .fill = colorSpecFromRole(ColorRole::Fill3), .radius = artRadius, .width = art, .height = art});
    if (path.empty()) {
      artBox->addChild(ui::glyph({.glyph = "music", .glyphSize = Tokens::sizeSymbol * 1.25F * s,
                                  .color = colorSpecFromRole(ColorRole::Label2)}));
    } else {
      auto image = std::make_unique<Image>();
      image->setFit(ImageFit::Cover);
      image->setSize(art, art);
      image->setRadius(artRadius);
      bindImage(image.get(), {path}, static_cast<int>(std::ceil(art * 2.0F)));
      artBox->addChild(std::move(image));
    }
    head->addChild(std::move(artBox));
    auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
    const std::string artist = joinedArtists(player->artists);
    text->addChild(ui::label({.text = player->title.empty() ? player->identity : player->title, .fontSize = Tokens::typeTitle3.size * s,
                              .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                              .ellipsize = TextEllipsize::End}));
    const std::string line = player->album.empty() ? artist : (artist.empty() ? player->album : artist + " · " + player->album);
    if (!line.empty()) {
      text->addChild(ui::label({.text = line, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                                .maxLines = 1, .ellipsize = TextEllipsize::End}));
    }
    text->addChild(ui::label({.text = player->identity, .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label3), .maxLines = 1, .ellipsize = TextEllipsize::End}));
    head->addChild(std::move(text));
    // The art and title open the player.
    auto openArea = ui::inputArea({.cursorShape = CursorShape::Pointer});
    openArea->setOnClick([this, selected = *player](const InputArea::PointerData& press) {
      auto& panels = PanelManager::instance();
      if (!native_player_present::isNative(selected.busName, selected.desktopEntry)) {
        media_player_open::openPlayer(
            *m_mpris, m_platform, selected.busName, selected.desktopEntry, media_player_open::Launch::Allowed
        );
      } else {
        // Commit the gesture request while this exact card's panel is
        // still visible. Never guess a native window on failure.
        panels.requestActivationTokenForPress(
            "control-center", press.serial,
            [alive = std::weak_ptr(m_alive), mpris = m_mpris, selected](std::string token) {
              if (!alive.expired()) {
                mpris->presentNative(selected, std::move(token));
              }
            }
        );
      }
      panels.close();
    });
    head->setCover(std::move(openArea));
    body->addChild(std::move(head));

    if (player->lengthUs > 0) {
      auto seek = std::make_unique<Slider>();
      seek->setRange(0.0, 1.0);
      seek->setStep(0.001);
      seek->setControlHeight(Tokens::sizeSymbol * s);
      seek->setTrackHeight(Tokens::spaceP4 * s);
      seek->setThumbSize(Tokens::spaceP12 * s);
      seek->setColors(ColorRole::Label1, ColorRole::SliderTrack);
      seek->setWheelAdjustEnabled(false); // the page scrolls over it
      seek->setEnabled(player->canSeek);
      const std::int64_t length = player->lengthUs;
      seek->setOnValueChanged([this, bus, length](double value) {
        if (m_syncing || m_seek == nullptr) {
          return;
        }
        if (m_seek->dragging()) {
          showTimes(static_cast<std::int64_t>(value * static_cast<double>(length)), length);
        } else {
          seekTo(bus, length); // a key
        }
      });
      // The player hears of the new place once, at the end of the drag.
      seek->setOnDragEnd([this, bus, length] { seekTo(bus, length); });
      m_seek = seek.get();
      body->addChild(std::move(seek));
      auto times = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween});
      times->addChild(ui::label({.out = &m_elapsed, .fontSize = Tokens::typeFootnote.size * s,
                                 .color = colorSpecFromRole(ColorRole::Label2)}));
      times->addChild(ui::label({.out = &m_left, .fontSize = Tokens::typeFootnote.size * s,
                                 .color = colorSpecFromRole(ColorRole::Label2)}));
      body->addChild(std::move(times));
      sync();
    }

    auto controls = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Tokens::spaceP16 * s});
    const float small = Tokens::spaceP32;
    controls->addChild(mediaButton("arrows-shuffle", small, s, player->canControl,
                                   [this, bus, on = player->shuffle] { m_mpris->setShuffle(bus, !on); }));
    controls->addChild(mediaButton("player-skip-back", small, s, player->canGoPrevious, [this, bus] { m_mpris->previous(bus); }));
    controls->addChild(mediaButton(player->playbackStatus == PlaybackStatus::Playing ? "player-pause" : "player-play", Tokens::spaceP48, s,
                                   player->canPlay || player->canPause, [this, bus] { m_mpris->playPause(bus); }, true));
    controls->addChild(mediaButton("player-skip-forward", small, s, player->canGoNext, [this, bus] { m_mpris->next(bus); }));
    controls->addChild(mediaButton(player->loopStatus == "Track" ? "repeat-once" : "repeat", small, s, player->canControl,
                                   [this, bus, loop = player->loopStatus] {
                                     m_mpris->setLoopStatus(bus, loop == "None" ? "Playlist" : (loop == "Playlist" ? "Track" : "None"));
                                   }));
    body->addChild(std::move(controls));
    card->addChild(std::move(body));

    const std::vector<MprisPlayerInfo> players = m_mpris->listPlayers();
    if (players.size() >= 2) {
      Flex* list = addGroup(tr("control-center.detail.media.players"));
      for (const MprisPlayerInfo& other : players) {
        DetailRow row;
        row.title = other.identity;
        row.secondary = other.title;
        row.trailing = other.playbackStatus == PlaybackStatus::Playing ? tr("control-center.detail.media.playing") : tr("control-center.detail.media.paused");
        row.avatarIcons = {other.desktopEntry, other.identity};
        row.selected = other.busName == bus;
        row.onClick = [this, name = other.busName] {
          m_mpris->setPinnedPlayerPreference(name);
          requestRebuild();
        };
        addRow(*list, row);
      }
    }
  }

} // namespace control_center
