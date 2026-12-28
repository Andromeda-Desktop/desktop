#pragma once

#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/network/network_qr.h"
#include "shell/network/wifi_share.h"
#include "dbus/network/network_types.h"
#include "dbus/network/nm_hotspot.h"
#include "dbus/bluetooth/bluetooth_search.h"
#include "dbus/network/wifi_search.h"
#include "pipewire/pipewire_service.h"
#include "shell/control_center/detail/detail_page.h"
#include "shell/network/enterprise_sign_in.h"
#include "shell/network/hotspot_view.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <unordered_set>
#include <string>

class BluetoothService;
class BluetoothAgent;
class BrightnessService;
class ClipboardService;
class ConfigService;
class SystemMonitorService;
class ScreenTimeService;
class MprisService;
class CompositorPlatform;
class CountdownRing;
class HttpClient;
class Image;
class IpcService;
class Shortcut;
struct ShortcutServices;
class GammaService;
class IdleInhibitor;
class INetworkService;
class LinkService;
struct LinkCallStatus;
struct LinkDevice;
class EasyEffectsService;
class Input;
class NmHotspot;
class NotificationManager;
class PowerProfilesService;
class ProgressBar;
class Toggle;
class UPowerService;

namespace control_center {

  class WifiDetailPage final : public DetailPage {
  public:
    [[nodiscard]] bool holdsOutput() const override { return !m_passwordSsid.empty() || deferRebuild(); }
    WifiDetailPage(INetworkService* network, NmHotspot* hotspot, std::function<void()> openNetworkDetails,
                   std::function<void()> openShare, std::function<void()> openHotspot,
                   std::function<void()> openOtherNetwork, std::function<void(const AccessPointInfo&)> openSignIn,
                   std::function<void()> openScan)
        : m_network(network), m_hotspot(hotspot), m_openNetworkDetails(std::move(openNetworkDetails)),
          m_openShare(std::move(openShare)), m_openHotspot(std::move(openHotspot)),
          m_openOtherNetwork(std::move(openOtherNetwork)), m_openSignIn(std::move(openSignIn)),
          m_openScan(std::move(openScan)) {}
    std::unique_ptr<Flex> createHeaderActions() override;
    void setActive(bool active) override;
    void onClose() override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void sync() override;
    [[nodiscard]] bool deferRebuild() const override;
    void releaseControls() override;
    [[nodiscard]] bool available() const;
    void buildWireless();
    // Ethernet and Personal Hotspot: shown whether Wi-Fi is on or off.
    void addLinks();

    INetworkService* m_network = nullptr;
    NmHotspot* m_hotspot = nullptr;
    std::function<void()> m_openNetworkDetails;
    std::function<void()> m_openShare;
    std::function<void()> m_openHotspot;
    std::function<void()> m_openOtherNetwork;
    std::function<void(const AccessPointInfo&)> m_openSignIn;
    std::function<void()> m_openScan;
    Toggle* m_toggle = nullptr;
    Input* m_password = nullptr;
    WifiSearch m_search;
    bool m_showAll = false;
    std::string m_passwordSsid;
    std::string m_error;
    std::shared_ptr<int> m_lifetime = std::make_shared<int>(0);
  };

  // Joins a network that does not broadcast its name: name, how it locks, passphrase.
  class WifiOtherDetailPage final : public DetailPage {
  public:
    WifiOtherDetailPage(INetworkService* network, std::function<void()> back)
        : m_network(network), m_back(std::move(back)) {}
    ~WifiOtherDetailPage() override;
    [[nodiscard]] bool holdsOutput() const override {
      // Retarget recreates the page and setActive() resets its unsent form.
      return !m_ssid.empty() || !m_psk.empty() || !m_error.empty()
          || m_security != INetworkService::HiddenSecurity::Password;
    }
    void setActive(bool active) override;
    [[nodiscard]] std::string headerSubtitle() const override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override { return {}; }
    void sync() override;
    void releaseControls() override;
    [[nodiscard]] bool available() const;
    [[nodiscard]] bool canJoin() const;
    void join();
    void resetForm();

    INetworkService* m_network = nullptr;
    std::function<void()> m_back;
    Input* m_nameInput = nullptr;
    Input* m_passwordInput = nullptr;
    Button* m_joinButton = nullptr;
    std::string m_ssid;
    std::string m_psk;
    std::string m_error;
    INetworkService::HiddenSecurity m_security = INetworkService::HiddenSecurity::Password;
    bool m_active = false;
    bool m_focusPending = false;
  };

  // The 802.1X sign-in of one network (a college or work account, or a certificate); the form is the shared sheet.
  class WifiSignInDetailPage final : public DetailPage {
  public:
    WifiSignInDetailPage(INetworkService* network, std::function<void()> back);
    // Shows the sheet for `ap`; the caller then selects this page.
    void open(const AccessPointInfo& ap);
    // The same with the account details a scanned code carried.
    void open(const AccessPointInfo& ap, const network_sign_in::EnterpriseSignIn::Prefill& prefill);
    void setActive(bool active) override;
    [[nodiscard]] std::string headerTitle() const override;
    [[nodiscard]] std::string headerSubtitle() const override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override { return {}; }
    void sync() override;
    void releaseControls() override;
    [[nodiscard]] bool available() const;

    INetworkService* m_network = nullptr;
    network_sign_in::EnterpriseSignIn m_signIn;
  };

  // The connected Wi-Fi network: address, router, DNS, band, security and the autoconnect switch.
  class WifiNetworkDetailPage final : public DetailPage {
  public:
    WifiNetworkDetailPage(INetworkService* network, ClipboardService* clipboard,
                          std::function<void(std::string)> showToast, std::function<void()> back,
                          std::function<void()> openShare)
        : m_network(network), m_clipboard(clipboard), m_showToast(std::move(showToast)), m_back(std::move(back)),
          m_openShare(std::move(openShare)) {}
    [[nodiscard]] std::string headerTitle() const override;
    [[nodiscard]] std::string headerSubtitle() const override;
    std::unique_ptr<Flex> createHeaderActions() override;
    void setActive(bool active) override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override { return {}; }
    void sync() override;
    void releaseControls() override { m_share = nullptr; }
    [[nodiscard]] bool available() const;
    [[nodiscard]] std::string stateSignature() const;
    void requestDetails();
    void addValueRow(Flex& card, std::string title, std::string value, bool wide = false);
    void copy(const std::string& value);

    INetworkService* m_network = nullptr;
    ClipboardService* m_clipboard = nullptr;
    std::function<void(std::string)> m_showToast;
    std::function<void()> m_back;
    std::function<void()> m_openShare;
    Button* m_share = nullptr;
    std::optional<ConnectionDetails> m_details;
    std::string m_detailsSsid;
    std::string m_requestedSignature;
    std::uint64_t m_generation = 0;
    bool m_active = false;
    std::shared_ptr<int> m_lifetime = std::make_shared<int>(0); // guards async detail replies
  };

  // Share network: the join code of the connected Wi-Fi network and its password. When the saved password cannot be
  // read, a field takes it and the code follows the typed text.
  class WifiSharePage final : public DetailPage {
  public:
    [[nodiscard]] bool holdsOutput() const override { return !m_typed.empty() || m_revealed; }
    WifiSharePage(INetworkService* network, ClipboardService* clipboard, std::function<void(std::string)> showToast)
        : m_network(network), m_clipboard(clipboard), m_showToast(std::move(showToast)) {}
    [[nodiscard]] std::string headerTitle() const override;
    [[nodiscard]] std::string headerSubtitle() const override;
    void setActive(bool active) override;

  private:
    using View = wifi_share::Code;

    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override { return {}; }
    void sync() override;
    std::unique_ptr<Node> createTop() override;
    void releaseControls() override {
      m_typedRow = nullptr;
      m_typedInput = nullptr;
      m_eye = nullptr;
    }
    [[nodiscard]] View view() const;
    void requestSecret(const std::string& ssid);
    void resetTyped();

    INetworkService* m_network = nullptr;
    ClipboardService* m_clipboard = nullptr;
    std::function<void(std::string)> m_showToast;
    Flex* m_typedRow = nullptr;
    Input* m_typedInput = nullptr;
    Button* m_eye = nullptr;
    bool m_active = false;
    bool m_revealed = false;
    std::string m_typed;
    // The saved password of `m_secretSsid`, once NetworkManager (or the backend) has answered.
    std::string m_secretSsid;
    bool m_secretReady = false;
    std::optional<std::string> m_psk;
    network_qr::Security m_security = network_qr::Security::Wpa;
    bool m_hidden = false;
    std::uint64_t m_generation = 0;
    std::shared_ptr<int> m_lifetime = std::make_shared<int>(0); // guards the async secret reply
  };

  // The hotspot: its switch, the join code, the password and the devices on it.
  class HotspotDetailPage final : public DetailPage {
  public:
    [[nodiscard]] bool holdsOutput() const override { return m_regenerating || !m_regenError.empty(); }
    // With `layout` the host draws the body its own way, switch included; this page still keeps the state.
    HotspotDetailPage(NmHotspot* hotspot, INetworkService* network, ClipboardService* clipboard,
                      std::function<void(std::string)> showToast, HotspotLayout layout = {})
        : m_hotspot(hotspot), m_network(network), m_clipboard(clipboard), m_showToast(std::move(showToast)),
          m_layout(std::move(layout)) {}
    [[nodiscard]] std::string headerSubtitle() const override;
    std::unique_ptr<Flex> createHeaderActions() override;
    void setActive(bool active) override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override { return {}; }
    void sync() override;
    void releaseControls() override { m_toggle = nullptr; }
    void addCode(const NmHotspot::Credentials& credentials);
    void addPassword(const NmHotspot::Credentials& credentials);
    void addClients();
    void regenerate();
    // What the switch's line says: the state, or what turning it on does.
    [[nodiscard]] std::string statusLine() const;

    NmHotspot* m_hotspot = nullptr;
    INetworkService* m_network = nullptr;
    ClipboardService* m_clipboard = nullptr;
    std::function<void(std::string)> m_showToast;
    HotspotLayout m_layout;
    Toggle* m_toggle = nullptr;
    Timer m_tick;
    bool m_active = false;
    bool m_detailsAsked = false;
    HotspotState m_seenState = HotspotState::Off;
    bool m_regenerating = false;
    std::string m_regenError;
    std::shared_ptr<int> m_lifetime = std::make_shared<int>(0); // guards the async password reply
  };

  class BluetoothDetailPage final : public DetailPage {
  public:
    [[nodiscard]] bool holdsOutput() const override;
    BluetoothDetailPage(BluetoothService* bluetooth, BluetoothAgent* agent) : m_bluetooth(bluetooth), m_agent(agent) {}
    std::unique_ptr<Flex> createHeaderActions() override;
    void setActive(bool active) override;
    void onClose() override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void sync() override;
    void releaseControls() override {
      m_toggle = nullptr;
      m_code = nullptr;
    }
    [[nodiscard]] bool deferRebuild() const override;
    void addPairingPrompt();
    // A pairing question is open and no page on screen holds it.
    [[nodiscard]] bool asks() const;

    BluetoothService* m_bluetooth = nullptr;
    BluetoothAgent* m_agent = nullptr;
    Toggle* m_toggle = nullptr;
    Input* m_code = nullptr; // PIN or passkey the device asks for
    bool m_active = false;
    BluetoothSearch m_search;
    bool m_showNearby = false;
    bool m_showAllPaired = false;
    std::string m_error;
    std::shared_ptr<int> m_lifetime = std::make_shared<int>(0); // guards async BlueZ replies
  };

  class SoundDetailPage final : public DetailPage {
  public:
    SoundDetailPage(PipeWireService* audio, EasyEffectsService* effects) : m_audio(audio), m_effects(effects) {}
    void setActive(bool active) override;

  private:
    // The EasyEffects profile list that is open inline.
    enum class EffectsList : std::uint8_t { None, Output, Input };

    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void addEffectsRows(Flex& card, EffectsList list);

    struct Switch {
      std::uint32_t target = 0;
      AudioPortId port;
      std::string name;
      Timer timer;
    };
    struct Device {
      std::uint32_t id;
      bool input;
      bool current;
      ChoiceIndicator indicator;
      AudioPortId port;
    };
    void switchDevice(std::uint32_t id, bool input, AudioPortId port = {});
    void sync() override;
    void releaseControls() override;

    std::vector<Device> m_devices;
    Switch m_output;
    Switch m_input;
    PipeWireService* m_audio = nullptr;
    EasyEffectsService* m_effects = nullptr;
    EffectsList m_openEffects = EffectsList::None;
    bool m_showAllOutputs = false;
    bool m_showAllApps = false;
  };

  class PowerDetailPage final : public DetailPage {
  public:
    PowerDetailPage(PowerProfilesService* profiles, UPowerService* upower) : m_profiles(profiles), m_upower(upower) {}
    [[nodiscard]] std::string headerTitle() const override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;

    void buildBattery();
    void sync() override;
    void releaseControls() override;

    struct Mode {
      std::string name;
      ChoiceIndicator indicator;
    };
    std::vector<Mode> m_modes;
    struct Summary {
      Glyph* icon = nullptr;
      Label* level = nullptr;
      Label* state = nullptr;
      Label* time = nullptr;
      ProgressBar* gauge = nullptr;
      Label* rateTitle = nullptr;
      Label* rate = nullptr;
    } m_summary;
    PowerProfilesService* m_profiles = nullptr;
    UPowerService* m_upower = nullptr;
  };

  // `/` on the quick sheet: modules with a detail page and Wi-Fi networks that match the typed text.
  class SearchDetailPage final : public DetailPage {
  public:
    [[nodiscard]] bool holdsOutput() const override { return !m_query.empty(); }
    SearchDetailPage(INetworkService* network, std::function<void(std::string_view)> openTab)
        : m_network(network), m_openTab(std::move(openTab)) {}
    void setActive(bool active) override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override { return {}; }
    std::unique_ptr<Node> createTop() override;
    void sync() override;
    void releaseControls() override { m_input = nullptr; }

    INetworkService* m_network = nullptr;
    std::function<void(std::string_view)> m_openTab;
    Input* m_input = nullptr;
    std::string m_query;
    bool m_focusPending = false;
    std::function<void()> m_firstResult;
  };

  // Every Focus in one card; the Focus on now shows its end, held count, End and its duration choices.
  class FocusDetailPage final : public DetailPage {
  public:
    explicit FocusDetailPage(NotificationManager* notifications) : m_notifications(notifications) {}
    std::unique_ptr<Flex> createHeaderActions() override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void sync() override;
    void releaseControls() override { m_toggle = nullptr; }

    NotificationManager* m_notifications = nullptr;
    Toggle* m_toggle = nullptr;
  };

  // The paired phone (Link): status chips, actions and its latest notifications. Link has no connect call, so the
  // page shows the state and cannot change it.
  class PhoneDetailPage final : public DetailPage {
  public:
    [[nodiscard]] bool holdsOutput() const override { return m_reply != nullptr || m_focusReply; }
    PhoneDetailPage(LinkService* link, NotificationManager* notifications)
        : m_link(link), m_notifications(notifications) {}
    [[nodiscard]] std::string headerTitle() const override;
    std::unique_ptr<Flex> createHeaderActions() override;
    void setActive(bool active) override;

  private:
    struct PhoneNotification {
      std::uint32_t id = 0;
      std::string title;
      std::string body;
      bool canReply = false;
      std::shared_ptr<const NotificationImageData> image;
      std::vector<std::string> icons;
    };

    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    [[nodiscard]] bool deferRebuild() const override;
    void releaseControls() override {
      m_reply = nullptr;
      m_toggle = nullptr;
      m_callState = nullptr;
    }
    void sync() override;
    [[nodiscard]] std::string statusText(const LinkDevice& phone) const;
    void showMessage(std::string text);
    [[nodiscard]] const LinkDevice* device() const;
    [[nodiscard]] std::vector<PhoneNotification> phoneNotifications(const std::string& deviceId) const;
    void addReplyForm(Flex& card, std::uint32_t id);
    // The call on this phone, with its buttons: what the call's card in the bar has.
    void addCall(const LinkCallStatus& call);
    [[nodiscard]] std::optional<LinkCallStatus> callOf(const LinkDevice& phone) const;
    [[nodiscard]] bool sharesScreen() const;
    // Counts the call's time while the page shows.
    void syncCallTime();

    LinkService* m_link = nullptr;
    NotificationManager* m_notifications = nullptr;
    Input* m_reply = nullptr;
    Toggle* m_toggle = nullptr;
    Label* m_callState = nullptr;
    Timer m_callTick;
    std::uint32_t m_replyId = 0;
    bool m_focusReply = false;
    bool m_active = false;
    bool m_photosAsked = false;
    std::size_t m_thumbsReady = 0;
    std::string m_message;
    Timer m_messageTimer;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

  // Night Light: the schedule or always on, how warm, and whether the white point follows the room.
  class NightLightDetailPage final : public DetailPage {
  public:
    NightLightDetailPage(ConfigService* config, const ShortcutServices& shortcuts);
    ~NightLightDetailPage() override;
    std::unique_ptr<Flex> createHeaderActions() override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void sync() override;
    void releaseControls() override { m_toggle = nullptr; }
    [[nodiscard]] bool on() const;

    ConfigService* m_config = nullptr;
    GammaService* m_gamma = nullptr;
    std::unique_ptr<Shortcut> m_shortcut;
    Toggle* m_toggle = nullptr;
  };

  // Every VPN the network service knows, with a switch each.
  class VpnDetailPage final : public DetailPage {
  public:
    VpnDetailPage(INetworkService* network, ConfigService* config) : m_network(network), m_config(config) {}

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;

    INetworkService* m_network = nullptr;
    ConfigService* m_config = nullptr;
  };

  // Caffeine: for how long the screen stays on, and whether a closed lid sleeps.
  class CaffeineDetailPage final : public DetailPage {
  public:
    explicit CaffeineDetailPage(IdleInhibitor* inhibitor) : m_inhibitor(inhibitor) {}
    std::unique_ptr<Flex> createHeaderActions() override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void sync() override;
    void releaseControls() override { m_toggle = nullptr; }

    IdleInhibitor* m_inhibitor = nullptr;
    Toggle* m_toggle = nullptr;
    std::chrono::minutes m_picked{0}; // the duration of the running end; 0 = none picked here
  };

  // Brightness per output, Dark Mode and Night Light (.agent/DESIGN.md "Control Center pages", Display).
  class DisplayDetailPage final : public DetailPage {
  public:
    DisplayDetailPage(BrightnessService* brightness, const ShortcutServices& shortcuts);
    ~DisplayDetailPage() override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;

    BrightnessService* m_brightness = nullptr;
    std::unique_ptr<Shortcut> m_darkMode;
    std::unique_ptr<Shortcut> m_nightLight;
  };

  // System B "Rings + rates" (.agent/DESIGN.md "Control Center pages"): CPU, Memory, GPU rings, then disk, network and
  // temperature rows. Samples once a second only while the page is shown.
  class SystemDetailPage final : public DetailPage {
  public:
    SystemDetailPage(SystemMonitorService* monitor, IpcService* ipc) : m_monitor(monitor), m_ipc(ipc) {}
    ~SystemDetailPage() override;
    void setActive(bool active) override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;
    void sync() override;
    void releaseControls() override;
    void retain(bool on);

    struct Meter {
      CountdownRing* ring = nullptr;
      Label* value = nullptr;
    };
    // The live values of the built page; null where it has none.
    struct Values {
      Meter cpu;
      Meter memory;
      Meter gpu;
      Label* disk = nullptr;
      Label* network = nullptr;
      Label* temperature = nullptr;
    };
    Values m_values;
    SystemMonitorService* m_monitor = nullptr;
    IpcService* m_ipc = nullptr;
    bool m_retained = false;
    Timer m_tick;
  };

  // Screen Time A "Week + most used" (.agent/DESIGN.md "Control Center pages").
  class ScreenTimeDetailPage final : public DetailPage {
  public:
    explicit ScreenTimeDetailPage(ScreenTimeService* screenTime) : m_screenTime(screenTime) {}
    void setActive(bool active) override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override;

    ScreenTimeService* m_screenTime = nullptr;
    Timer m_tick;
  };

  // Media (rulebook 9.3 "Media"): now-playing card with seek line and controls, then the players list when 2 or more.
  class MediaDetailPage final : public DetailPage {
  public:
    MediaDetailPage(MprisService* mpris, HttpClient* http, CompositorPlatform* platform)
        : m_mpris(mpris), m_http(http), m_platform(platform) {}
    void setActive(bool active) override;

  private:
    [[nodiscard]] std::string structureKey() const override;
    void build() override;
    [[nodiscard]] std::vector<FooterButton> footerButtons() override { return {}; }
    void sync() override;
    void releaseControls() override;
    void showTimes(std::int64_t positionUs, std::int64_t lengthUs);
    void seekTo(const std::string& bus, std::int64_t lengthUs);

    Slider* m_seek = nullptr; // the place in the song, 0..1
    Label* m_elapsed = nullptr;
    Label* m_left = nullptr;
    bool m_syncing = false;
    MprisService* m_mpris = nullptr;
    HttpClient* m_http = nullptr;
    CompositorPlatform* m_platform = nullptr;
    std::unordered_set<std::string> m_pendingArt;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
    Timer m_tick;
  };

  // Notification history (rulebook 9.11 notification center in the sheet): groups by app, newest first, 2 rows per
  // group until "Show all", Clear per group and Clear All.

} // namespace control_center
