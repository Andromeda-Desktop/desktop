#include "clipboard/clipboard_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/process/process.h"
#include "core/shared_worker.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/system_bus.h"
#include "dbus/system_interactive_call.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "pipewire/pipewire_service.h"
#include "shell/profile/avatar_path.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_content_about.h"
#include "shell/settings/settings_content_bluetooth.h"
#include "shell/settings/settings_content_power.h"
#include "shell/settings/settings_content_sound.h"
#include "shell/settings/settings_content_users.h"
#include "shell/control_center/detail/detail_pages.h"
#include "shell/control_center/detail/wifi_scan_page.h"
#include "shell/settings/settings_content_wifi.h"
#include "shell/settings/settings_hosted_page.h"
#include "shell/settings/settings_content_workspaces.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/vpn_page.h"
#include "system/battery_warning_monitor.h"
#include "system/desktop_entry.h"
#include "system/display_manager.h"
#include "ui/builders.h"
#include "ui/controls/slider.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/style.h"
#include "util/secure_wipe.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <map>
#include <optional>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <systemd/sd-bus.h>
#include <utility>
#include <vector>

namespace {

  constexpr auto kHostnameInterface = "org.freedesktop.hostname1";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  using VariantMap = std::map<std::string, sdbus::Variant>;

  std::map<std::string, std::string> stringProperties(const VariantMap& properties) {
    std::map<std::string, std::string> out;
    for (const auto& [key, value] : properties) {
      if (value.containsValueOfType<std::string>()) {
        out[key] = value.get<std::string>();
      }
    }
    return out;
  }

} // namespace

void SettingsWindow::addWifiContent(float scale) {
  if (m_buildPart != "wifi") {
    return;
  }
  bool joinRowShown = false;
  bool signInShown = false;
  INetworkService* network = m_networkProvider ? m_networkProvider() : nullptr;
  NmHotspot* hotspot = m_hotspotProvider ? m_hotspotProvider() : nullptr;
  m_wifiSearch.start(network);
  if (m_detail == "hotspot") {
    addHostedContent(scale, [this, scale, hotspot, network] {
      return std::make_unique<control_center::HotspotDetailPage>(
          hotspot, network, m_clipboardService, nullptr,
          [this, scale](const HotspotView& view) {
            return settings::hotspotCards(
                view, m_surface != nullptr ? &m_surface->renderTarget().renderer() : nullptr, scale,
                [this](const std::string& value) {
                  if (m_clipboardService != nullptr) {
                    (void)m_clipboardService->copyText(value);
                  }
                }
            );
          }
      );
    });
    return;
  }
  if (m_detail == "wifi-scan") {
    addHostedContent(scale, [this, network] {
      return std::make_unique<control_center::WifiScanDetailPage>(
          network, [this] { leaveDetail(); },
          [this, network](const AccessPointInfo& ap, const network_sign_in::EnterpriseSignIn::Prefill& prefill) {
            // The sheet opens under the network's row on the page.
            signInFor(network).open(ap, prefill);
            leaveDetail();
          }
      );
    });
    return;
  }
  std::function<void()> openPortal;
  if (m_systemBus != nullptr) {
    openPortal = [this] { openSignInPage(); };
  }
  settings::addSettingsWifi(
      *m_contentContainer,
      settings::SettingsWifiContext{
          .scale = scale,
          .network = network,
          .hotspot = hotspot,
          .renderer = m_surface != nullptr ? &m_surface->renderTarget().renderer() : nullptr,
          .page = &m_wifiPage,
          .detail = m_detail,
          .joinSsid = m_wifiJoin.ssid(),
          .joinError = m_wifiJoin.error(),
          .password = [this] { return m_wifiJoin.password(); },
          .signIn = m_signIn.get(),
          .rebuild = [this] { requestContentRebuild(); },
          .openDetail = [this](std::string detail) { openDetail(std::move(detail)); },
          .setJoinSsid =
              [this](std::string ssid) {
                closeSignIn();
                m_wifiJoin.open(std::move(ssid));
                requestContentRebuild();
              },
          .setPassword = [this](const std::string& text) { m_wifiJoin.setPassword(text); },
          .setJoinError =
              [this](std::string error) {
                m_wifiJoin.fail(std::move(error));
                requestContentRebuild();
              },
          .openSignIn =
              [this, network](const AccessPointInfo& ap) {
                m_wifiJoin.close();
                signInFor(network).open(ap);
                requestContentRebuild();
              },
          .joinRowShown = [&joinRowShown] { joinRowShown = true; },
          .focusArea = [this](InputArea* area) { m_inputDispatcher.setFocus(area); },
          .signInShown = [&signInShown] { signInShown = true; },
          .back = [this] { leaveDetail(); },
          .copy =
              [this](const std::string& value) {
                if (m_clipboardService != nullptr) {
                  (void)m_clipboardService->copyText(value);
                }
              },
          .openPortal = std::move(openPortal),
          .openNetworkPage = [this] { navigateTo("network"); },
      }
  );
  // The network left the list, joined Known networks or a detail page is open: the row is gone with its Cancel
  // button, so the form closes here instead of staying open and holding the page's connectivity rebuilds.
  if (m_wifiJoin.isOpen() && !joinRowShown) {
    m_wifiJoin.close();
  }
  if (m_signIn != nullptr && m_signIn->isOpen() && !signInShown) {
    closeSignIn();
  }
}

network_sign_in::EnterpriseSignIn& SettingsWindow::signInFor(INetworkService* network) {
  if (m_signIn == nullptr || m_signInNetwork != network) {
    m_signInNetwork = network;
    m_signIn = std::make_unique<network_sign_in::EnterpriseSignIn>(
        network, network_sign_in::Host{
                     .changed = [this] { requestContentRebuild(); },
                     .cancel =
                         [this] {
                           closeSignIn();
                           requestContentRebuild();
                         },
                     .joined =
                         [this] {
                           closeSignIn();
                           requestContentRebuild();
                         },
                 }
    );
  }
  return *m_signIn;
}

void SettingsWindow::closeSignIn() {
  if (m_signIn != nullptr) {
    m_signIn->close();
  }
}

void SettingsWindow::addHostedContent(
    float scale, const std::function<std::unique_ptr<control_center::DetailPage>()>& make
) {
  const bool fresh = m_hosted == nullptr;
  if (fresh) {
    m_hosted = make();
    m_hostedId = m_detail;
    m_hosted->setHost({
        .changed =
            [this] {
              if (m_surface != nullptr) {
                m_surface->requestLayout();
              }
            },
        .pointerDown = [this] { return m_inputDispatcher.pointerCaptured(); },
    });
    m_hosted->setOnBack([this] { leaveDetail(); });
  }
  m_contentContainer->addChild(settings::hostedPage(*m_hosted, scale));
  if (fresh) {
    m_hosted->setActive(true);
  }
}

void SettingsWindow::releaseHostedContent(bool viewStays) {
  if (m_hosted == nullptr) {
    return;
  }
  if (viewStays && m_hostedId == m_detail) {
    m_hosted->detach();
    return;
  }
  m_hosted->setActive(false);
  m_hosted->onClose();
  m_hosted.reset();
  m_hostedId.clear();
}

// NetworkManager's check address: the portal answers it with its sign-in page.
void SettingsWindow::openSignInPage() {
  constexpr auto kNetworkManager = "org.freedesktop.NetworkManager";
  if (m_systemBus == nullptr) {
    return;
  }
  m_portalProxy = sdbus::createProxy(
      m_systemBus->connection(), sdbus::ServiceName{kNetworkManager},
      sdbus::ObjectPath{"/org/freedesktop/NetworkManager"}
  );
  m_portalProxy->callMethodAsync("Get")
      .onInterface(kPropertiesInterface)
      .withArguments(std::string{kNetworkManager}, std::string{"ConnectivityCheckUri"})
      .uponReplyInvoke([](std::optional<sdbus::Error> err, const sdbus::Variant& value) {
        if (!err.has_value() && value.containsValueOfType<std::string>()) {
          (void)net::openInBrowser(value.get<std::string>());
        }
      });
}

void SettingsWindow::onConnectivityChanged() {
  if (!isOpen()) {
    return;
  }
  // A hosted page follows its services by itself.
  if (m_hosted != nullptr) {
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
    return;
  }
  if (m_signIn != nullptr && m_signIn->isOpen()) {
    m_signIn->update();
    return;
  }
  BluetoothAgent* agent = m_bluetoothAgentProvider ? m_bluetoothAgentProvider() : nullptr;
  // A half-typed code stays while its question does.
  const bool typingCode = m_selectedSection == "bluetooth" && !m_bluetoothPage.code.empty() && agent != nullptr
      && agent->hasPendingRequest() && agent->pendingRequest().id == m_bluetoothPage.codeFor;
  if (m_wifiJoin.isOpen() || (m_selectedSection == "wifi" && m_wifiPage.holdsTyping()) || typingCode
      || (m_vpnPage != nullptr && pageHasPart("network") && m_vpnPage->holdsTyping())) {
    return;
  }
  onHomeValuesChanged();
  if (m_selectedSection == "wifi" || m_selectedSection == "bluetooth" || m_selectedSection == "network") {
    requestContentRebuild();
  }
}

void SettingsWindow::syncPageHolds() {
  // Later: the agent reports the question again, which rebuilds this page and may open a panel.
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
    const auto onScreen = [this](std::string_view section) {
      return isOpen() && m_surface->presence() == SurfacePresence::Shown && m_selectedSection == section
          && m_searchQuery.empty();
    };
    if (BluetoothAgent* agent = m_bluetoothAgentProvider ? m_bluetoothAgentProvider() : nullptr; agent != nullptr) {
      agent->setHeldByPage(onScreen("bluetooth"));
    }
    if (INetworkService* network = m_networkProvider ? m_networkProvider() : nullptr; network != nullptr) {
      // The list of networks, not a page under it; the form for a hidden one holds back the list's rebuilds.
      network->setHeldByPage(onScreen("wifi") && m_detail.empty() && !m_wifiPage.holdsTyping());
    }
  });
}

void SettingsWindow::addBluetoothContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "bluetooth") {
    return;
  }
  BluetoothService* bluetooth = m_bluetoothProvider ? m_bluetoothProvider() : nullptr;
  if (bluetooth != nullptr && bluetooth->state().powered) {
    m_bluetoothSearch.keep(bluetooth);
  } else {
    m_bluetoothSearch.forget();
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsBluetooth(
      *m_contentContainer,
      settings::SettingsBluetoothContext{
          .rows = shownRows(),
          .factory = &factory,
          .scale = scale,
          .bluetooth = bluetooth,
          .agent = m_bluetoothAgentProvider ? m_bluetoothAgentProvider() : nullptr,
          .page = &m_bluetoothPage,
          .highlight = m_highlightKey,
          .rebuild = [this] { requestContentRebuild(); },
          .openSound = [this] { navigateTo("sound"); },
          .openBattery = [this] { navigateTo("power"); },
          .batteryWarning = [this](const std::string& address) -> std::optional<int> {
            const UPowerDeviceInfo* device =
                m_upower != nullptr ? m_upower->peripheralBatteryForSerial(address) : nullptr;
            if (device == nullptr || m_config == nullptr) {
              return std::nullopt;
            }
            return batteryWarningThresholdForDevice(
                m_config->config().battery, *device, m_upower->defaultSystemBattery()
            );
          },
      }
  );
}

void SettingsWindow::addSoundContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "sound") {
    return;
  }
  if (m_speakerPhase == settings::SpeakerPhase::Unloaded) {
    runSpeaker({"status"}, settings::SpeakerEvent::Open);
  }
  PipeWireService* audio = m_audioProvider ? m_audioProvider() : nullptr;
  m_soundSignature = settings::soundDeviceSignature(audio);
  m_soundProgramSliders.clear();
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsSound(
      *m_contentContainer,
      settings::SettingsSoundContext{
          .scale = scale,
          .audio = audio,
          .outputSlider = &m_soundOutputSlider,
          .inputSlider = &m_soundInputSlider,
          .programSliders = &m_soundProgramSliders,
          .speakerPhase = m_speakerPhase,
          .speakerStatus = shownSpeakers() ? &*shownSpeakers() : nullptr,
          .speakerError = m_speakerError,
          .changeSpeakers = [this](const auto& edit) { changeSpeakers(edit); },
          .importSpeakers = [this] { runSpeaker({"import-windows"}, settings::SpeakerEvent::Import); },
          .rows = shownRows(),
          .factory = &factory,
          .appIcon = [this](const DesktopEntry& entry, float size) { return appIcon(entry, size); },
          .effects = m_effectsProvider ? m_effectsProvider() : nullptr,
          .page = &m_soundPage,
          .animations = &m_animations,
          .highlight = m_highlightKey,
          .rebuild = [this] { requestContentRebuild(); },
          .testSound = m_testSound,
      }
  );
}

void SettingsWindow::reloadSpeakerStatus() {
  // A running command reads the status itself when it ends.
  if (const auto next = settings::speakerTransition(m_speakerPhase, settings::SpeakerEvent::Close)) {
    m_speakerPhase = *next;
    if (isOpen()) {
      requestContentRebuild();
    }
  }
}

const std::optional<settings::SpeakerStatus>& SettingsWindow::shownSpeakers() const {
  return m_speakersWanted ? m_speakersWanted : m_speakerStatus;
}

// The card shows the wanted sound at once. The command takes a second or so; what changes meanwhile goes to one more
// command after it.
void SettingsWindow::changeSpeakers(const std::function<void(settings::SpeakerStatus&)>& edit) {
  if (!shownSpeakers()) {
    return;
  }
  settings::SpeakerStatus wanted = *shownSpeakers();
  edit(wanted);
  if (wanted == *shownSpeakers()) {
    return;
  }
  const bool switched = wanted.enabled != shownSpeakers()->enabled;
  m_speakersWanted = std::move(wanted);
  if (settings::speakerBusy(m_speakerPhase)) {
    m_speakersChanged = true;
  } else {
    runSpeaker(settings::speakerArgs(*m_speakersWanted), settings::SpeakerEvent::Apply);
  }
  if (switched) {
    requestContentRebuild();
  }
}

// One andromeda-sound command at a time: speakerTransition rejects a second one.
void SettingsWindow::runSpeaker(std::vector<std::string> args, settings::SpeakerEvent start) {
  const auto next = settings::speakerTransition(m_speakerPhase, start);
  if (!next) {
    return;
  }
  const auto notice = settings::speakerNotice(std::exchange(m_speakerPhase, *next));
  startSpeakerCommand(std::move(args));
  if (settings::speakerNotice(m_speakerPhase) != notice) {
    requestContentRebuild();
  }
}

void SettingsWindow::startSpeakerCommand(std::vector<std::string> args) {
  const bool status = args.front() == "status";
  const bool import = args.front() == "import-windows";
  args.insert(args.begin(), "andromeda-sound");
  auto finish = [this, alive = std::weak_ptr<void>(m_aliveGuard), status, import](process::RunResult result) {
    std::optional<settings::SpeakerStatus> parsed =
        status && result ? settings::parseSpeakerStatus(result.out) : std::nullopt;
    const bool ok = static_cast<bool>(result);
    DeferredCall::callLater([this, alive, status, import, ok, parsed = std::move(parsed),
                             err = std::move(result.err)]() mutable {
      if (!alive.expired()) {
        onSpeakerCommandDone(status, import, ok, std::move(parsed), err);
      }
    });
  };
  // Import can wait for the user's password (udisks mount); apply restarts the filter chain.
  const auto timeout = import ? std::chrono::seconds(120) : std::chrono::seconds(15);
  if (!process::runAsync(args, process::RunCallbacks{.onExit = std::move(finish)},
                         process::RunOptions{.timeout = timeout})) {
    onSpeakerCommandDone(status, import, false, std::nullopt, {});
  }
}

void SettingsWindow::onSpeakerCommandDone(bool status, bool import, bool ok,
                                          std::optional<settings::SpeakerStatus> parsed, const std::string& err) {
  using E = settings::SpeakerEvent;
  const auto shown = shownSpeakers();
  const auto notice = settings::speakerNotice(m_speakerPhase);
  E event = E::CommandDone;
  if (status) {
    event = parsed ? E::StatusOk : E::StatusFailed;
    if (parsed) {
      m_speakerStatus = std::move(parsed);
    }
  } else if (!import && !ok) {
    event = E::ApplyFailed;
    m_speakerError = i18n::tr("settings.sound.apply-error");
  } else if (import && !ok) {
    event = E::ImportFailed;
    m_speakerError = i18n::tr(settings::speakerImportErrorKey(err));
  }
  if (const auto after = settings::speakerTransition(m_speakerPhase, event)) {
    m_speakerPhase = *after;
  }
  // Apply and import end in Loading: read the new state.
  if (m_speakerPhase == settings::SpeakerPhase::Loading) {
    startSpeakerCommand({"status"});
  } else if (m_speakerPhase == settings::SpeakerPhase::Ready && std::exchange(m_speakersChanged, false)) {
    runSpeaker(settings::speakerArgs(*m_speakersWanted), E::Apply);
  } else {
    m_speakersChanged = false;
    m_speakersWanted.reset();
    // Closed during a command: the next open reads the status again.
    if (!isOpen()) {
      if (const auto closed = settings::speakerTransition(m_speakerPhase, E::Close)) {
        m_speakerPhase = *closed;
      }
    }
  }
  if (isOpen() && (shownSpeakers() != shown || settings::speakerNotice(m_speakerPhase) != notice)) {
    requestContentRebuild();
  }
}

void SettingsWindow::onAudioChanged() {
  onHomeValuesChanged();
  if (!isOpen() || m_selectedSection != "sound" || !m_searchQuery.empty()) {
    return;
  }
  PipeWireService* audio = m_audioProvider ? m_audioProvider() : nullptr;
  const auto dragging = [](const Slider* slider) { return slider != nullptr && slider->dragging(); };
  const bool held = dragging(m_soundOutputSlider) || dragging(m_soundInputSlider)
      || std::ranges::any_of(m_soundProgramSliders, [&](const auto& entry) { return dragging(entry.second); });
  // A rebuild would end the drag; the next audio change after release rebuilds.
  if (!held && settings::soundDeviceSignature(audio) != m_soundSignature) {
    requestContentRebuild();
    return;
  }
  const auto follow = [&](Slider* slider, const AudioNode* node) {
    if (slider != nullptr && node != nullptr && !dragging(slider)) {
      slider->setValue(node->volume);
    }
  };
  follow(m_soundOutputSlider, audio->defaultSink());
  follow(m_soundInputSlider, audio->defaultSource());
  for (const auto& [id, slider] : m_soundProgramSliders) {
    const auto& programs = audio->state().programOutputs;
    const auto it = std::ranges::find(programs, id, &AudioNode::id);
    follow(slider, it != programs.end() ? &*it : nullptr);
  }
}

void SettingsWindow::choosePicture() {
  FileDialogOptions options;
  options.mode = FileDialogMode::Open;
  options.title = i18n::tr("settings.users.choose-picture");
  options.extensions = {".png", ".jpg", ".jpeg", ".webp"};
  (void)FileDialog::open(
      std::move(options), [this, alive = std::weak_ptr<void>(m_aliveGuard)](std::optional<std::filesystem::path> file) {
        // Writing the key applies the picture to AccountsService too.
        if (!alive.expired() && file.has_value()) {
          setSettingOverride({"shell", "avatar_path"}, file->string());
          requestContentRebuild();
        }
      }
  );
}

void SettingsWindow::renameAccount(std::string name) {
  if (m_accounts == nullptr || name.empty()) {
    return;
  }
  m_fullNameError.clear();
  m_accounts->setRealName(name, [this, alive = std::weak_ptr<void>(m_aliveGuard)](std::string error) {
    if (alive.expired()) {
      return;
    }
    m_fullNameError = std::move(error);
    if (m_fullNameError.empty()) {
      m_openPart.clear();
    }
    if (isOpen()) {
      requestContentRebuild();
    }
  });
}

void SettingsWindow::addUsersContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  // Your own account is the "users" part; the other people stand under the "sign-in" part's ways to unlock.
  const bool others = m_buildPart == "sign-in" && m_detail.empty();
  if ((m_buildPart != "users" && !others) || (!m_detail.empty() && !m_detail.starts_with("user"))) {
    return;
  }
  const auto deleteUser = m_accounts == nullptr ? std::function<void(unsigned)>{} : [this](unsigned uid) {
    m_userDeleteBusy = true;
    requestContentRebuild();
    // The reply leaves only the detail it was asked from: the user may have opened another one meanwhile.
    m_accounts->deleteUser(uid, [this, detail = m_detail](std::string error) {
      m_userDeleteBusy = false;
      m_userDeleteError = std::move(error);
      if (m_userDeleteError.empty() && detail.starts_with("user:") && m_detail == detail) {
        leaveDetail();
      }
      if (isOpen()) {
        requestContentRebuild();
      }
    });
  };
  std::vector<std::pair<std::string, std::string>> loginScreens;
  for (auto& dm : display_manager::installed()) {
    loginScreens.emplace_back(std::move(dm.unit), std::move(dm.name));
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsUsers(
      *m_contentContainer,
      settings::SettingsUsersContext{
          .scale = scale,
          .rows = shownRows(),
          .factory = &factory,
          .renderer = &m_surface->renderTarget().renderer(),
          .avatar = m_config != nullptr ? shell::avatarDisplayPath(m_accounts, m_config->config()) : std::string{},
          .detail = m_detail,
          .draft = m_accounts != nullptr ? &m_newUser : nullptr,
          .others = others,
          .parts = openParts(),
          // A create in flight keeps its draft: the reply writes to it, and a second create must wait.
          .deleteBusy = m_userDeleteBusy,
          .deleteError = m_userDeleteError,
          .confirmDelete =
              [this, scale, deleteUser](unsigned uid, std::string login) {
                m_userDeleteError.clear();
                settings::showSettingsAlert(
                    m_modalHost,
                    settings::SettingsAlertRequest{
                        .title = i18n::tr("settings.users.delete-confirm", "name", login),
                        .body = i18n::tr("settings.users.delete-body"),
                        .buttons = {
                            {.text = i18n::tr("common.actions.cancel")},
                            {.text = i18n::tr("settings.users.delete"),
                             .variant = ButtonVariant::Destructive,
                             .onClick = [deleteUser, uid] { deleteUser(uid); }},
                        },
                        // Cancel is the default for a destructive action, so Enter never deletes.
                        .defaultIndex = 0,
                        .scale = scale,
                    }
                );
              },
          .deleteUser = deleteUser,
          .openDetail =
              [this](std::string detail) {
                if (!m_newUser.busy) {
                  clearNewUser();
                }
                if (!m_userDeleteBusy) {
                  m_userDeleteError.clear();
                }
                openDetail(std::move(detail));
              },
          .create = [this] { createNewUser(); },
          .back =
              [this] {
                if (!m_newUser.busy) {
                  clearNewUser();
                }
                leaveDetail();
              },
          .rebuild = [this] { requestContentRebuild(); },
          .choosePicture = [this] { choosePicture(); },
          .rename = m_accounts == nullptr ? std::function<void(std::string)>{}
                                          : [this](std::string name) { renameAccount(std::move(name)); },
          .renameError = m_fullNameError,
          .loginScreens = loginScreens,
          .activeLoginScreen = m_loginScreen.value(display_manager::activeUnit()),
          .loginScreenStatus = m_loginScreenStatus,
          .loginScreenError = m_loginScreenError,
          .switchLoginScreen =
              [this](std::string unit) {
                m_loginScreenStatus = i18n::tr("settings.users.login-screen-switching");
                m_loginScreenError = false;
                const auto ticket = m_loginScreen.request(unit);
                requestContentRebuild();
                display_manager::switchTo(
                    m_systemBus, unit,
                    [this, ticket, alive = std::weak_ptr<void>(m_aliveGuard)](bool ok, bool denied, std::string error) {
                      if (alive.expired()) {
                        return;
                      }
                      (void)m_loginScreen.end(ticket);
                      m_loginScreenError = !ok;
                      m_loginScreenStatus = ok ? i18n::tr("settings.users.login-screen-next-start")
                                               : (denied ? i18n::tr("settings.users.login-screen-denied") : error);
                      if (isOpen()) {
                        requestContentRebuild();
                      }
                    }
                );
              },
      }
  );
}

void SettingsWindow::clearNewUser() {
  util::secureWipe(m_newUser.password);
  util::secureWipe(m_newUser.verify);
  m_newUser = {};
}

void SettingsWindow::createNewUser() {
  settings::NewUserDraft& draft = m_newUser;
  if (draft.busy || m_accounts == nullptr) {
    return;
  }
  const std::string login = draft.login.empty() ? settings::loginFromName(draft.fullName) : draft.login;
  draft.error.clear();
  if (!settings::validLogin(login)) {
    draft.error = i18n::tr("settings.users.error-login");
  } else if (draft.password.empty()) {
    draft.error = i18n::tr("settings.users.error-password");
  } else if (draft.password != draft.verify) {
    draft.error = i18n::tr("settings.users.error-mismatch");
  }
  if (draft.error.empty()) {
    draft.busy = true;
    // The reply leaves only the create form it was sent from: the user may have moved on meanwhile.
    const std::string detail = m_detail;
    m_accounts->createUser(login, draft.fullName, draft.admin, draft.password, [this, detail](std::string error) {
      m_newUser.busy = false;
      if (error.empty()) {
        clearNewUser();
        if (detail.starts_with("users:") && m_detail == detail) {
          leaveDetail();
        }
      } else {
        m_newUser.error = std::move(error);
      }
      if (isOpen()) {
        requestContentRebuild();
      }
    });
  }
  requestContentRebuild();
}

void SettingsWindow::leaveDetail() {
  // The detail is gone (forgotten): Forward must not return to it.
  navigateHistory(-1);
  m_navHistory.resize(m_navIndex + 1);
}

void SettingsWindow::addPowerContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "power" || (!m_detail.empty() && !m_detail.starts_with("app-rules:"))) {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  std::optional<std::chrono::seconds> locksAfter;
  if (m_config != nullptr) {
    const auto& behaviors = m_config->config().idle.behaviors;
    const auto lock = std::ranges::find_if(behaviors, [](const IdleBehaviorConfig& behavior) {
      return behavior.enabled
          && behavior.timeoutSeconds > 0.0
          && (behavior.action == "lock" || behavior.action == "lock_and_suspend");
    });
    if (lock != behaviors.end()) {
      locksAfter = std::chrono::seconds{static_cast<std::int64_t>(lock->timeoutSeconds)};
    }
  }
  settings::addSettingsPower(
      *m_contentContainer,
      settings::SettingsPowerContext{
          .rows = shownRows(),
          .factory = &factory,
          .scale = scale,
          .upower = m_upower,
          .profiles = m_powerProfilesProvider ? m_powerProfilesProvider() : nullptr,
          .powerConfig = m_powerConfigProvider ? m_powerConfigProvider() : nullptr,
          .health = m_systemHealthProvider ? m_systemHealthProvider() : nullptr,
          .activity = m_activityProvider ? m_activityProvider() : nullptr,
          .activityDetails = m_activityDetails,
          .screenTime = m_screenTime,
          .locksAfter = locksAfter,
          .openLockScreen = [this] { navigateTo("lock-screen", {}, "idle.behavior.lock"); },
          .appIcon =
              [this](const std::string& icon, float size) {
                DesktopEntry entry;
                entry.icon = icon;
                return appIcon(entry, size);
              },
          .openActivity = m_openActivityApp,
          .rebuild = [this] { onPowerChanged(); },
          .detail = m_detail,
          .openDetail = [this](std::string detail) { openDetail(std::move(detail)); },
      }
  );
}

void SettingsWindow::onPowerChanged() {
  onHomeValuesChanged();
  if (isOpen() && (m_selectedSection == "power" || m_selectedSection == "displays") && m_searchQuery.empty()) {
    requestContentRebuild();
  }
}

void SettingsWindow::addWorkspacesContent(float scale) {
  if (m_buildPart != "windows") {
    return;
  }
  settings::addSettingsWorkspaces(
      *m_contentContainer,
      settings::SettingsWorkspacesContext{
          .scale = scale,
          .compositor = m_compositorSettings.get(),
          .detail = m_detail,
      }
  );
}

void SettingsWindow::addAboutContent(float scale) {
  if (m_buildPart != "about" || !m_detail.empty()) {
    return;
  }
  if (!m_aboutRequested) {
    m_aboutRequested = true;
    SharedWorker::instance().post<settings::AboutHardware>(
        std::weak_ptr<void>(m_aliveGuard), [] { return settings::readAboutHardware(); },
        [this](settings::AboutHardware hardware) {
          m_aboutFacts.hardware = std::move(hardware);
          if (isOpen() && pageHasPart("about")) {
            requestContentRebuild();
          }
        }
    );
    if (m_systemBus != nullptr) {
      m_hostnameProxy = sdbus::createProxy(
          m_systemBus->connection(), sdbus::ServiceName{kHostnameInterface}, sdbus::ObjectPath{"/org/freedesktop/hostname1"}
      );
      const auto refresh = [this, alive = std::weak_ptr<void>(m_aliveGuard)] {
        m_hostnameProxy->callMethodAsync("GetAll")
            .onInterface(kPropertiesInterface)
            .withArguments(std::string{kHostnameInterface})
            .uponReplyInvoke([this, alive](std::optional<sdbus::Error> err, const VariantMap& properties) {
              if (alive.expired() || err.has_value()) {
                return;
              }
              m_aboutFacts.hostname = stringProperties(properties);
              if (isOpen() && pageHasPart("about")) {
                requestContentRebuild();
              }
            });
      };
      refresh();
      // Keeps the name current after a rename here or with hostnamectl.
      m_hostnameProxy->uponSignal("PropertiesChanged")
          .onInterface(kPropertiesInterface)
          .call([refresh](const std::string& interfaceName, const VariantMap&, const std::vector<std::string>&) {
            if (interfaceName == kHostnameInterface) {
              refresh();
            }
          });
    }
  }
  const auto rename = [this](std::string name) {
    const std::string hostname = settings::hostnameFromName(name);
    m_renaming = true;
    m_renameError.clear();
    requestContentRebuild();
    const auto finish = [this](std::string error) {
      m_renaming = false;
      m_renameError = std::move(error);
      if (isOpen()) {
        requestContentRebuild();
      }
    };
    // The pretty name keeps the user's spelling; the static hostname is its DNS-safe form.
    if (m_systemBus == nullptr) {
      finish("no system bus");
      return;
    }
    dbus::callInteractive(
        *m_systemBus, "org.freedesktop.hostname1", "/org/freedesktop/hostname1", "org.freedesktop.hostname1",
        "SetPrettyHostname", [&name](sd_bus_message* m) { return sd_bus_message_append(m, "sb", name.c_str(), 1); },
        [bus = m_systemBus, finish, hostname](sd_bus_message* done, std::string error) {
          if (done == nullptr || hostname.empty()) {
            finish(std::move(error));
            return;
          }
          dbus::callInteractive(
              *bus, "org.freedesktop.hostname1", "/org/freedesktop/hostname1", "org.freedesktop.hostname1",
              "SetStaticHostname",
              [&hostname](sd_bus_message* m) { return sd_bus_message_append(m, "sb", hostname.c_str(), 1); },
              [finish](sd_bus_message*, std::string staticError) { finish(std::move(staticError)); }
          );
        }
    );
  };
  settings::addSettingsAbout(
      *m_contentContainer,
      settings::SettingsAboutContext{
          .scale = scale,
          .facts = &m_aboutFacts,
          .renaming = m_renaming,
          .renameError = m_renameError,
          .openRename =
              [this, rename](std::string current) {
                if (m_editorSheetModal == nullptr) {
                  m_editorSheetModal = std::make_unique<settings::SettingsSheetModal>();
                  m_editorSheetModal->initialize(m_modalHost, [this] { dismissOpenSelectDropdown(); });
                } else if (m_editorSheetModal->isOpen()) {
                  m_editorSheetModal->close();
                }
                auto draft = std::make_shared<std::string>(current);
                const auto submit = [this, rename, draft, current] {
                  if (!draft->empty() && *draft != current) {
                    rename(*draft);
                  }
                  m_editorSheetModal->close();
                };
                m_editorSheetModal->open(settings::SettingsSheetRequest{
                    .sheetTitle = i18n::tr("settings.about.rename-title"),
                    .populateSheetBody =
                        [this, draft, submit](Flex& body, float sheetScale) {
                          body.addChild(ui::input({
                              .value = *draft,
                              .fontSize = Style::fontSizeBody * sheetScale,
                              .controlHeight = Style::controlHeight * sheetScale,
                              .horizontalPadding = Style::spaceSm * sheetScale,
                              .onChange = [draft](const std::string& text) { *draft = text; },
                              .onSubmit = [submit](const std::string&) { submit(); },
                          }));
                          body.addChild(ui::label({
                              .text = i18n::tr("settings.about.rename-hint"),
                              .fontSize = Tokens::typeFootnote.size * sheetScale,
                              .color = colorSpecFromRole(ColorRole::Label2),
                              .maxLines = 2,
                          }));
                          auto actions = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End,
                                                  .gap = Style::spaceSm * sheetScale, .fillWidth = true});
                          actions->addChild(settings::page_rows::plainButton(
                              i18n::tr("common.actions.cancel"), ButtonVariant::Default, sheetScale,
                              [this] { m_editorSheetModal->close(); }
                          ));
                          actions->addChild(settings::page_rows::plainButton(
                              i18n::tr("settings.about.rename-action"), ButtonVariant::Primary, sheetScale, submit
                          ));
                          body.addChild(std::move(actions));
                        },
                    .minWidth = 360.0F,
                    .maxWidth = 420.0F,
                });
              },
          .openLegal = [] { (void)net::openInBrowser("file:///usr/share/licenses"); },
          .copyInfo =
              [this](std::string text) {
                if (m_clipboardService != nullptr) {
                  (void)m_clipboardService->copyText(std::move(text));
                }
              },
      }
  );
}
