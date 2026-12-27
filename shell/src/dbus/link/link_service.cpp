#include "dbus/link/link_service.h"

#include "core/log.h"
#include "core/process/process.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "net/uri.h"
#include "net/url_open.h"
#include "notification/notification_manager.h"
#include "pipewire/sound_player.h"
#include "core/shared_worker.h"
#include "render/core/image_decoder.h"
#include "util/string_utils.h"
#include "clipboard/clipboard_service.h"

#include <ctime>
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <map>
#include <ranges>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace {

  constexpr Logger kLog("link");

  const sdbus::ServiceName kLinkBusName{"org.andromeda.Link1"};
  const sdbus::ObjectPath kLinkPath{"/org/andromeda/Link1"};
  constexpr auto kLinkInterface = "org.andromeda.Link1";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  // The daemon's window length; it reports the close itself through Pairing.
  constexpr auto kPairingWindow = std::chrono::seconds(120);

  constexpr auto kRingSound = "alarm-clock-elapsed";
  // The sound is shorter than this, so the gap between repeats stays short.
  constexpr auto kRingRepeat = std::chrono::milliseconds(2500);
  // A ring stops by itself after this, as link/ARCHITECTURE.md says.
  constexpr auto kRingLimit = std::chrono::minutes(2);

  using VariantMap = std::map<std::string, sdbus::Variant>;

  // The phone waits up to 60 s for Android to report a text sent; the daemon up to 75 s.
  constexpr auto kSendTextTimeout = std::chrono::seconds(90);

  // A number's last 9 digits, so +977 98..., 098..., and 98... match the same contact.
  std::string numberKey(std::string_view number) {
    std::string digits;
    for (const char c : number) {
      if (c >= '0' && c <= '9') {
        digits += c;
      }
    }
    return digits.size() > 9 ? digits.substr(digits.size() - 9) : digits;
  }

  void logFailure(std::string_view method, std::optional<sdbus::Error> error) {
    if (error.has_value()) {
      kLog.warn("{} failed: {}", method, error->what());
    }
  }

  std::string formatBytes(std::uint64_t bytes) {
    static constexpr std::array kUnits{"B", "KB", "MB", "GB", "TB"};
    auto size = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (size >= 1024.0 && unit + 1 < kUnits.size()) {
      size /= 1024.0;
      ++unit;
    }
    return unit == 0 ? std::format("{} {}", bytes, kUnits[0]) : std::format("{:.1f} {}", size, kUnits[unit]);
  }

} // namespace

LinkService::LinkService(
    SessionBus& bus, NotificationManager& notifications, ClipboardService& clipboard, std::weak_ptr<SoundPlayer> sounds
)
    : m_notifications(notifications), m_clipboard(clipboard), m_sounds(std::move(sounds)) {
  m_linkOwner = NameOwnerWatch::name(
      bus.connection(), kLinkBusName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        // A restart hands the name straight to the new owner, so any owner means reload.
        detach();
        if (!newOwner.empty()) {
          refresh();
        }
      }
  );

  m_link = sdbus::createProxy(bus.connection(), kLinkBusName, kLinkPath);
  m_link->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](
                const std::string& interfaceName, const VariantMap& changed, const std::vector<std::string>& invalidated
            ) {
        if (interfaceName != kLinkInterface) {
          return;
        }
        if (!invalidated.empty()) {
          refresh();
          return;
        }
        apply(changed);
      });
  m_link->uponSignal("PairingFinished")
      .onInterface(kLinkInterface)
      .call([this](const std::string& /*deviceId*/, const std::string& name) {
        m_pairing.reset();
        m_outcome = LinkPairingOutcome{.paired = true, .detail = name};
        notify();
      });
  m_link->uponSignal("PairingFailed").onInterface(kLinkInterface).call([this](const std::string& reason) {
    // No window of ours is open: the failure is the echo of cancelPairing(), which already cleared the state. The
    // window's close may arrive first and read as expired; the attempt's reason replaces that.
    if (!m_pairing.has_value() && !(m_outcome.has_value() && m_outcome->expired)) {
      return;
    }
    m_pairing.reset();
    m_outcome = LinkPairingOutcome{.paired = false, .detail = reason};
    notify();
  });
  m_link->uponSignal("SharingAnswered")
      .onInterface(kLinkInterface)
      .call([this](const std::string& deviceId, const std::string& feature, bool allowed) {
        if (m_sharingCallback) {
          m_sharingCallback(deviceId, feature, allowed);
        }
      });
  m_link->uponSignal("Received")
      .onInterface(kLinkInterface)
      .call([this](const std::string& deviceId, const std::string& kind, const std::string& text) {
        onReceived(deviceId, kind, text);
      });
  m_link->uponSignal("TransferOffered")
      .onInterface(kLinkInterface)
      .call([this](
                const std::string& transferId, const std::string& deviceId,
                const std::vector<sdbus::Struct<std::string, std::uint64_t>>& files
            ) {
        std::vector<std::pair<std::string, std::uint64_t>> offered;
        offered.reserve(files.size());
        for (const auto& file : files) {
          offered.emplace_back(file.get<0>(), file.get<1>());
        }
        onOffered(transferId, deviceId, offered);
      });
  m_link->uponSignal("TransferProgress")
      .onInterface(kLinkInterface)
      .call([this](const std::string& transferId, std::uint64_t bytes, std::uint64_t total) {
        onProgress(transferId, bytes, total);
      });
  m_link->uponSignal("TransferFinished")
      .onInterface(kLinkInterface)
      .call([this](const std::string& transferId, const std::string& status, const std::vector<std::string>& paths) {
        onFinished(transferId, status, paths);
      });
  m_notifications.addInternalActionCallback(
      [this](std::uint32_t id, const std::string& action, const std::string& activationToken, const std::string&) {
        onAction(id, action, activationToken);
      }
  );
  m_link->uponSignal("Call")
      .onInterface(kLinkInterface)
      .call([this](
                const std::string& deviceId, const std::string& state, const std::string& number,
                const std::string& name, const std::string& app
            ) { onCall(deviceId, state, number, name, app); });
  m_link->uponSignal("RingRequested").onInterface(kLinkInterface).call([this](const std::string& deviceId, bool on) {
    onRingRequested(deviceId, on);
  });
  m_link->uponSignal("PhoneRinging").onInterface(kLinkInterface).call([this](const std::string& deviceId, bool on) {
    if (on) {
      m_phonesRinging.insert(deviceId);
    } else {
      m_phonesRinging.erase(deviceId);
    }
    notify();
  });
  m_link->uponSignal("Hotspot")
      .onInterface(kLinkInterface)
      .call([this](const std::string& deviceId, const std::string& ssid) { onHotspot(deviceId, ssid); });
  m_link->uponSignal("HotspotRequested")
      .onInterface(kLinkInterface)
      .call([this](const std::string& deviceId, const std::string& ssid) { onHotspotRequested(deviceId, ssid); });
  m_link->uponSignal("Pinged")
      .onInterface(kLinkInterface)
      .call([this](const std::string& deviceId, const std::string& message) { onPinged(deviceId, message); });
  m_notifications.addEventCallback([this](const Notification& notification, NotificationEvent event) {
    if (event != NotificationEvent::Closed) {
      return;
    }
    m_received.erase(notification.id);
    m_transferActions.erase(notification.id);
    for (auto& [id, transfer] : m_transfers) {
      if (transfer.progressNotification == notification.id) {
        transfer.progressNotification = 0;
        transfer.progressDismissed = true;
      }
      if (transfer.offerNotification == notification.id) {
        transfer.offerNotification = 0;
      }
    }
  });
  m_notifications.addCloseObserver([this](std::uint32_t id, CloseReason reason, const std::string&) {
    onNotificationClosed(id, reason);
  });
}

LinkService::~LinkService() = default;

void LinkService::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void LinkService::refresh() {
  m_link->callMethodAsync("GetAll")
      .onInterface(kPropertiesInterface)
      .withArguments(std::string{kLinkInterface})
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, VariantMap properties) {
        if (error.has_value()) {
          kLog.debug("link properties unavailable: {}", error->what());
          return;
        }
        m_available = true;
        apply(properties);
      });
}

void LinkService::apply(const std::map<std::string, sdbus::Variant>& properties) {
  const bool hadCall = m_call.has_value();
  const std::string callDevice = hadCall ? m_call->device : std::string();
  const auto statusBefore = m_status;
  applyPhoneProperties(properties);
  // The buttons of a ringing call go with its phone's session.
  for (const std::string& deviceId : m_callNotifications | std::views::keys | std::ranges::to<std::vector>()) {
    if (statusBefore.contains(deviceId) && !m_status.contains(deviceId)) {
      closeCallNotification(deviceId);
    }
  }
  if (hadCall && (!m_call.has_value() || m_call->device != callDevice) && m_activityCallback) {
    m_activityCallback();
  }
  if (properties.contains("Devices")) {
    for (const LinkDevice& device : m_devices) {
      if (device.connected) {
        m_connectDeadline.erase(device.id);
      } else {
        forgetPhotos(device.id);
      }
    }
  }
  if (const auto it = properties.find("Paused"); it != properties.end()) {
    try {
      const auto ids = it->second.get<std::vector<std::string>>();
      m_paused = std::set<std::string>(ids.begin(), ids.end());
      for (auto& [id, wish] : m_connectionWishes) {
        wish.observe(!m_paused.contains(id));
      }
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed Paused: {}", e.what());
    }
  }
  if (const auto it = properties.find("LocalSendVisible"); it != properties.end()) {
    try {
      m_localSendVisible = it->second.get<bool>();
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed LocalSendVisible: {}", e.what());
    }
  }
  if (const auto it = properties.find("Nearby"); it != properties.end()) {
    try {
      m_nearby.clear();
      for (const auto& peer : it->second.get<std::vector<sdbus::Struct<std::string, std::string>>>()) {
        m_nearby.push_back({.id = peer.get<0>(), .alias = peer.get<1>()});
      }
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed Nearby: {}", e.what());
    }
  }
  if (const auto it = properties.find("Texts"); it != properties.end()) {
    try {
      // (id, thread, address, body, date, status, image parts); status 0 is a received text.
      using Text = sdbus::Struct<std::uint64_t, std::uint64_t, std::string, std::string, std::uint64_t, std::uint8_t,
                                 std::vector<sdbus::Struct<std::uint64_t, std::string>>>;
      m_texts.clear();
      for (const auto& [id, texts] : it->second.get<std::map<std::string, std::vector<Text>>>()) {
        auto& list = m_texts[id];
        for (const auto& text : texts) {
          list.push_back({
              .id = text.get<0>(),
              .thread = text.get<1>(),
              .address = text.get<2>(),
              .body = text.get<3>(),
              .date = text.get<4>(),
              .sent = text.get<5>() != 0,
          });
        }
      }
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed Texts: {}", e.what());
    }
  }
  if (const auto it = properties.find("Contacts"); it != properties.end()) {
    try {
      using Contact = sdbus::Struct<std::string, std::vector<std::string>>;
      m_contactNames.clear();
      for (const auto& [id, contacts] : it->second.get<std::map<std::string, std::vector<Contact>>>()) {
        auto& names = m_contactNames[id];
        for (const auto& contact : contacts) {
          for (const auto& number : contact.get<1>()) {
            names.try_emplace(numberKey(number), contact.get<0>());
          }
        }
      }
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed Contacts: {}", e.what());
    }
  }
  if (const auto it = properties.find("Commands"); it != properties.end()) {
    try {
      m_commands.clear();
      for (const auto& command : it->second.get<std::vector<sdbus::Struct<std::string, std::string>>>()) {
        m_commands.push_back({.name = command.get<0>(), .command = command.get<1>()});
      }
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed Commands: {}", e.what());
    }
  }
  if (const auto it = properties.find("AutoAccept"); it != properties.end()) {
    try {
      m_autoAccept = it->second.get<std::vector<std::string>>();
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed AutoAccept: {}", e.what());
    }
  }
  if (const auto it = properties.find("Pairing"); it != properties.end()) {
    try {
      if (!it->second.get<bool>() && m_pairing.has_value()) {
        m_pairing.reset();
        m_outcome = LinkPairingOutcome{.paired = false, .expired = true};
      }
    } catch (const sdbus::Error& e) {
      kLog.warn("malformed Pairing: {}", e.what());
    }
  }
  applyDeviceState(properties);
  notify();
}

void LinkService::detach() {
  // Signals can come before the first properties do, so this runs whether or not the daemon was available yet.
  const bool activity = m_call.has_value() || !m_transfers.empty();
  m_available = false;
  clearPhoneState();
  m_info.clear();
  m_controls.clear();
  m_toggles.clear();
  m_systemCommands.clear();
  m_texts.clear();
  m_contactNames.clear();
  m_nearby.clear();
  m_pairing.reset();
  m_phonesRinging.clear();
  // Each map is emptied before its notifications close: their close handlers look into it.
  for (auto& [id, transfer] : std::exchange(m_transfers, {})) {
    closeTransferNotification(transfer.offerNotification);
    closeTransferNotification(transfer.progressNotification);
  }
  m_callNotifications.clear();
  for (const auto& [id, deviceId] : std::exchange(m_callDevices, {})) {
    (void)m_notifications.close(id, CloseReason::ClosedByCall);
  }
  for (std::uint32_t* notification : {&m_hotspotNotice, &m_hotspotAsk}) {
    if (const std::uint32_t shown = std::exchange(*notification, 0); shown != 0) {
      (void)m_notifications.close(shown, CloseReason::ClosedByCall);
    }
  }
  if (activity && m_activityCallback) {
    m_activityCallback();
  }
  notify();
}

void LinkService::notify() {
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void LinkService::startPairing() {
  m_outcome.reset();
  const LatestRequest::Ticket request = m_pairingRequest.begin();
  m_link->callMethodAsync("StartPairing")
      .onInterface(kLinkInterface)
      .uponReplyInvoke([this, request](std::optional<sdbus::Error> error, std::string code, std::string uri) {
        if (!m_pairingRequest.current(request)) {
          return;
        }
        if (error.has_value()) {
          logFailure("StartPairing", error);
          m_outcome = LinkPairingOutcome{.paired = false, .detail = error->getMessage()};
        } else if (code.size() != 6 || !std::ranges::all_of(code, [](char c) { return c >= '0' && c <= '9'; })) {
          kLog.warn("StartPairing returned a malformed code");
          m_outcome = LinkPairingOutcome{.paired = false, .detail = "Link returned a malformed pairing code"};
        } else {
          m_pairing = LinkPairing{
              .code = std::move(code),
              .uri = std::move(uri),
              .deadline = std::chrono::steady_clock::now() + kPairingWindow,
          };
          m_outcome.reset();
        }
        notify();
      });
}

void LinkService::confirmBluetoothPairing(std::uint32_t passkey, std::function<void(bool)> done) {
  m_link->callMethodAsync("ConfirmBluetoothPairing")
      .onInterface(kLinkInterface)
      .withArguments(passkey)
      .uponReplyInvoke([done = std::move(done)](std::optional<sdbus::Error> error, bool confirmed) {
        logFailure("ConfirmBluetoothPairing", error);
        done(!error.has_value() && confirmed);
      });
}

void LinkService::cancelPairing() {
  m_pairingRequest.cancel();
  m_pairing.reset();
  m_outcome.reset();
  m_link->callMethodAsync("CancelPairing")
      .onInterface(kLinkInterface)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("CancelPairing", error); });
}

void LinkService::unpair(const std::string& deviceId) {
  m_link->callMethodAsync("Unpair")
      .onInterface(kLinkInterface)
      .withArguments(deviceId)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("Unpair", error); });
}

void LinkService::share(const std::string& deviceId, const std::string& kind, const std::string& text) {
  m_link->callMethodAsync("Share")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, kind, text)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("Share", error); });
}

void LinkService::shareClipboard(const std::string& deviceId) {
  const std::optional<std::string> text = m_clipboard.clipboardText();
  if (!text.has_value() || text->empty()) {
    kLog.info("no clipboard text to send");
    return;
  }
  const std::string lower = StringUtils::toLower(text->substr(0, 8));
  const bool link = (lower.starts_with("http://") || lower.starts_with("https://"))
      && std::ranges::none_of(*text, [](unsigned char c) { return std::isspace(c) != 0; });
  share(deviceId, link ? "link" : "text", *text);
}

// Joining a phone's hotspot takes the laptop off its Wi-Fi, so it is said before it joins, and when it ends.
void LinkService::onHotspot(const std::string& deviceId, const std::string& ssid) {
  const bool joined = !ssid.empty();
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = i18n::tr(
      joined ? "notifications.internal.link-hotspot-joined" : "notifications.internal.link-hotspot-left", "device",
      deviceName(deviceId)
  );
  request.body = joined ? i18n::tr("notifications.internal.link-hotspot-joined-body") : std::string();
  request.origin = NotificationOrigin::Internal;
  request.icon = std::string("andromeda-glyph:device-mobile");
  request.replacesId = m_hotspotNotice;
  request.timeout = joined ? 0 : 5000;
  const std::uint32_t shown = m_notifications.addOrReplace(std::move(request));
  m_hotspotNotice = joined ? shown : 0;
}

// The service joins only once the user allows it; no answer in 30 s declines, and it withdraws the question.
void LinkService::onHotspotRequested(const std::string& deviceId, const std::string& ssid) {
  if (ssid.empty()) {
    if (const std::uint32_t shown = std::exchange(m_hotspotAsk, 0); shown != 0) {
      (void)m_notifications.close(shown, CloseReason::ClosedByCall);
    }
    return;
  }
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = i18n::tr("notifications.internal.link-hotspot-ask", "device", deviceName(deviceId));
  request.body = i18n::tr("notifications.internal.link-hotspot-ask-body");
  request.origin = NotificationOrigin::Internal;
  request.urgency = Urgency::Critical;
  request.icon = std::string("andromeda-glyph:device-mobile");
  request.replacesId = m_hotspotAsk;
  request.timeout = 0;
  request.actions = {"hotspot:allow",   i18n::tr("notifications.internal.link-hotspot-allow"),
                     "hotspot:always",  i18n::tr("notifications.internal.link-hotspot-always"),
                     "hotspot:decline", i18n::tr("notifications.internal.link-hotspot-decline")};
  m_hotspotAsk = m_notifications.addOrReplace(std::move(request));
  m_hotspotAskDevice = deviceId;
}

void LinkService::onReceived(const std::string& deviceId, const std::string& kind, const std::string& text) {
  const bool link = kind == "link";
  if (!link && kind != "text") {
    kLog.warn("Received with unknown kind {}", kind);
    return;
  }
  const auto device = std::ranges::find(m_devices, deviceId, &LinkDevice::id);
  const std::string name = device != m_devices.end() ? device->name : deviceId;
  const std::string action = i18n::tr(link ? "notifications.internal.link-open" : "notifications.internal.link-copy");
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = i18n::tr(
      link ? "notifications.internal.link-received-link" : "notifications.internal.link-received-text", "device", name
  );
  request.body = text;
  request.origin = NotificationOrigin::Internal;
  request.icon = std::string("andromeda-glyph:device-mobile");
  // "default" makes a click on the toast do the same as the button.
  request.actions = {"default", action, link ? "open" : "copy", action};
  if (const std::uint32_t id = m_notifications.addOrReplace(std::move(request)); id != 0) {
    m_received[id] = ReceivedShare{.link = link, .text = text};
  }
}

std::vector<std::string> LinkService::sendFiles(const std::string& deviceId, const std::vector<std::string>& paths) {
  std::vector<sdbus::Struct<sdbus::UnixFd, std::string>> files;
  std::vector<std::string> failed;
  for (const auto& path : paths) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) {
      kLog.warn("opening {} to send: {}", path, std::strerror(errno));
      failed.push_back(path);
      continue;
    }
    files.emplace_back(sdbus::UnixFd{fd, sdbus::adopt_fd}, std::filesystem::path(path).filename().string());
  }
  if (files.empty()) {
    return failed;
  }
  m_link->callMethodAsync("SendFiles")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, files)
      .uponReplyInvoke([this, deviceId](std::optional<sdbus::Error> error, std::string transferId) {
        if (error.has_value()) {
          logFailure("SendFiles", error);
          return;
        }
        m_transfers[transferId] = Transfer{.deviceId = deviceId, .incoming = false};
      });
  return failed;
}

void LinkService::setAutoAccept(const std::string& deviceId, bool enabled) {
  m_link->callMethodAsync("SetAutoAccept")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, enabled)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("SetAutoAccept", error); });
}

void LinkService::setGrant(const std::string& deviceId, const std::string& feature, bool granted) {
  m_link->callMethodAsync("SetGrant")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, feature, granted)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("SetGrant", error); });
}

void LinkService::callTransfer(const char* method, const std::string& transferId) {
  m_link->callMethodAsync(method)
      .onInterface(kLinkInterface)
      .withArguments(transferId)
      .uponReplyInvoke([method](std::optional<sdbus::Error> error) { logFailure(method, error); });
}

std::string LinkService::deviceName(const std::string& deviceId) const {
  if (const auto device = std::ranges::find(m_devices, deviceId, &LinkDevice::id); device != m_devices.end()) {
    return device->name;
  }
  const auto peer = std::ranges::find(m_nearby, deviceId, &LinkNearby::id);
  if (peer != m_nearby.end()) {
    return peer->alias;
  }
  // localsend-unverified:<ip>/<alias> (link-daemon localsend::UNVERIFIED): the alias is the sender's own claim.
  constexpr std::string_view kUnverified = "localsend-unverified:";
  if (deviceId.starts_with(kUnverified)) {
    const std::string_view rest = std::string_view(deviceId).substr(kUnverified.size());
    const auto slash = rest.find('/');
    if (slash != std::string_view::npos) {
      return i18n::tr(
          "notifications.internal.link-unverified", "alias", std::string(rest.substr(slash + 1)), "address",
          std::string(rest.substr(0, slash))
      );
    }
  }
  return deviceId;
}

void LinkService::browse(const std::string& deviceId) {
  const char* home = std::getenv("HOME");
  if (home == nullptr) {
    return;
  }
  // andromeda-link-mount names a phone's folder after it, with any slash swapped for U+2215 (∕).
  std::string name = deviceName(deviceId);
  for (std::size_t at = 0; (at = name.find('/', at)) != std::string::npos;) {
    name.replace(at, 1, "\u2215");
  }
  (void)net::openInBrowser(uri::fileUri((std::filesystem::path(home) / "Phone" / name).native()));
}

void LinkService::mirror(const std::string& deviceId) {
  if (!process::runAsync(std::vector<std::string>{"andromeda-link-app", "--action=page", "--", "Mirror", deviceId})) {
    kLog.warn("could not start andromeda-link-app");
  }
}

std::vector<std::pair<std::string, std::string>> LinkService::remoteControlDevices() const {
  std::vector<std::pair<std::string, std::string>> devices;
  for (const auto& [id, info] : m_info) {
    if (info.remoteControl) {
      devices.emplace_back(id, deviceName(id));
    }
  }
  return devices;
}

void LinkService::stopRemoteControl(const std::string& deviceId) {
  m_link->callMethodAsync("StopRemoteControl")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, std::string("stopped on the desktop"))
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("StopRemoteControl", error); });
}

void LinkService::setLocalSendVisible(bool visible) {
  m_link->callMethodAsync("SetLocalSendVisible")
      .onInterface(kLinkInterface)
      .withArguments(visible)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("SetLocalSendVisible", error); });
}

void LinkService::onOffered(
    const std::string& transferId, const std::string& deviceId,
    const std::vector<std::pair<std::string, std::uint64_t>>& files
) {
  if (files.empty()) {
    return;
  }
  std::uint64_t total = 0;
  std::string body;
  for (const auto& [name, size] : files) {
    total += size;
    body += (body.empty() ? "" : "\n") + name;
  }
  const std::string name = deviceName(deviceId);
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = files.size() == 1 ? i18n::tr(
                                            "notifications.internal.link-offer-one", "device", name, "name",
                                            files.front().first, "size", formatBytes(total)
                                        )
                                      : i18n::tr(
                                            "notifications.internal.link-offer", "device", name, "count",
                                            std::to_string(files.size()), "size", formatBytes(total)
                                        );
  request.body = body;
  request.origin = NotificationOrigin::Internal;
  request.icon = std::string("andromeda-glyph:device-mobile");
  // The daemon declines after 120 s without an answer.
  request.timeout = 120000;
  request.actions = {
      "accept", i18n::tr("notifications.internal.link-accept"), "decline",
      i18n::tr("notifications.internal.link-decline")
  };
  const std::uint32_t id = m_notifications.addOrReplace(std::move(request));
  m_transfers[transferId] = Transfer{.deviceId = deviceId, .incoming = true, .offerNotification = id};
  if (id != 0) {
    m_transferActions[id] = TransferAction{.transferId = transferId, .paths = {}};
  }
}

std::optional<LinkService::TransferStatus> LinkService::activeTransfer() const {
  const std::pair<const std::string, Transfer>* latest = nullptr;
  for (const auto& entry : m_transfers) {
    if (entry.second.progressSerial != 0 && (latest == nullptr || entry.second.progressSerial > latest->second.progressSerial)) {
      latest = &entry;
    }
  }
  if (latest == nullptr) {
    return std::nullopt;
  }
  const Transfer& transfer = latest->second;
  const std::string device =
      transfer.deviceId.empty() ? i18n::tr("notifications.internal.link") : deviceName(transfer.deviceId);
  return TransferStatus{
      .transferId = latest->first,
      .title = i18n::tr(
          transfer.incoming ? "notifications.internal.link-receiving" : "notifications.internal.link-sending", "device",
          device
      ),
      .subtitle = i18n::tr(
          "notifications.internal.link-progress", "done", formatBytes(transfer.bytes), "total",
          formatBytes(transfer.total)
      ),
      .progress = transfer.total == 0 ? 0.0F
                                      : static_cast<float>(static_cast<double>(transfer.bytes) /
                                                           static_cast<double>(transfer.total)),
  };
}

void LinkService::setActivityCallback(ChangeCallback callback) { m_activityCallback = std::move(callback); }

void LinkService::cancelTransfer(const std::string& transferId) { callTransfer("CancelTransfer", transferId); }

void LinkService::declineCall(const std::string& deviceId) {
  m_link->callMethodAsync("CallAction")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, std::string{"decline"})
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("CallAction", error); });
}

void LinkService::muteCall(const std::string& deviceId) {
  m_link->callMethodAsync("CallAction")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, std::string{"mute"})
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("CallAction", error); });
}

void LinkService::answerCall(const std::string& deviceId) {
  m_link->callMethodAsync("CallAction")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, std::string{"answer"})
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("CallAction", error); });
}

void LinkService::onProgress(const std::string& transferId, std::uint64_t bytes, std::uint64_t total) {
  auto it = m_transfers.find(transferId);
  if (it == m_transfers.end()) {
    // An auto-accepted offer announces itself with its first progress.
    it = m_transfers.emplace(transferId, Transfer{.deviceId = {}, .incoming = true}).first;
  }
  Transfer& transfer = it->second;
  transfer.bytes = bytes;
  transfer.total = total;
  transfer.progressSerial = ++m_progressVersion;
  closeTransferNotification(transfer.offerNotification);
  if (m_activityCallback) {
    m_activityCallback();
    return;
  }
  const std::string body =
      i18n::tr("notifications.internal.link-progress", "done", formatBytes(bytes), "total", formatBytes(total));
  if (transfer.progressDismissed) {
    return;
  }
  if (transfer.progressNotification != 0 && m_notifications.updateBody(transfer.progressNotification, body)) {
    return;
  }
  const std::string device =
      transfer.deviceId.empty() ? i18n::tr("notifications.internal.link") : deviceName(transfer.deviceId);
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = i18n::tr(
      transfer.incoming ? "notifications.internal.link-receiving" : "notifications.internal.link-sending", "device",
      device
  );
  request.body = body;
  request.origin = NotificationOrigin::Internal;
  request.icon = std::string("andromeda-glyph:device-mobile");
  request.timeout = 0;
  request.transient = true;
  request.actions = {"cancel", i18n::tr("notifications.internal.link-cancel")};
  transfer.progressNotification = m_notifications.addOrReplace(std::move(request));
  if (transfer.progressNotification != 0) {
    m_transferActions[transfer.progressNotification] = TransferAction{.transferId = transferId, .paths = {}};
  }
}

void LinkService::closeTransferNotification(std::uint32_t& id) {
  if (id == 0) {
    return;
  }
  const std::uint32_t closing = id;
  id = 0;
  m_transferActions.erase(closing);
  (void)m_notifications.close(closing);
}

void LinkService::onFinished(
    const std::string& transferId, const std::string& status, const std::vector<std::string>& paths
) {
  const auto it = m_transfers.find(transferId);
  if (it == m_transfers.end()) {
    return;
  }
  Transfer transfer = std::move(it->second);
  m_transfers.erase(it);
  if (m_activityCallback) {
    m_activityCallback();
  }
  closeTransferNotification(transfer.offerNotification);
  closeTransferNotification(transfer.progressNotification);
  const std::string device =
      transfer.deviceId.empty() ? i18n::tr("notifications.internal.link") : deviceName(transfer.deviceId);
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.origin = NotificationOrigin::Internal;
  request.icon = std::string("andromeda-glyph:device-mobile");
  if (status == "done") {
    request.summary = i18n::tr(
        transfer.incoming ? "notifications.internal.link-received-files" : "notifications.internal.link-sent-files",
        "device", device
    );
    for (const auto& path : paths) {
      request.body += (request.body.empty() ? "" : "\n") + std::filesystem::path(path).filename().string();
    }
    if (!paths.empty()) {
      const std::string open = i18n::tr("notifications.internal.link-open");
      request.actions = {"default", open, "open", open, "folder", i18n::tr("notifications.internal.link-show-folder")};
    }
  } else {
    const bool known = status == "declined"
        || status == "no-space"
        || status == "too-large"
        || status == "busy"
        || status == "cancelled";
    request.summary = i18n::tr(
        known ? "notifications.internal.link-transfer-" + status
              : std::string("notifications.internal.link-transfer-failed"),
        "device", device
    );
  }
  if (const std::uint32_t id = m_notifications.addOrReplace(std::move(request)); id != 0 && !paths.empty()) {
    m_transferActions[id] = TransferAction{.transferId = transferId, .paths = paths};
  }
}

bool LinkService::connecting(const std::string& deviceId) const {
  const auto it = m_connectDeadline.find(deviceId);
  if (it == m_connectDeadline.end() || m_paused.contains(deviceId)) {
    return false;
  }
  const auto device = std::ranges::find(m_devices, deviceId, &LinkDevice::id);
  return device != m_devices.end() && !device->connected && std::chrono::steady_clock::now() < it->second;
}

namespace {

  // The daemon's typed refusal: error org.andromeda.Link1.Error.Refused with the reason as its message.
  LinkRefusal refusal(const sdbus::Error& error) {
    constexpr std::string_view kPrefix = "org.andromeda.Link1.Error.";
    const std::string name = error.getName();
    if (name == std::string(kPrefix) + "NotConnected") {
      return LinkRefusal::Away;
    }
    if (name != std::string(kPrefix) + "Refused") {
      return LinkRefusal::Failed;
    }
    const std::string why = error.getMessage();
    return why == "not-allowed" ? LinkRefusal::NotAllowed
        : why == "not-found"    ? LinkRefusal::NotFound
        : why == "update"       ? LinkRefusal::TooOld
                                : LinkRefusal::Failed;
  }

  bool isDenied(const sdbus::Error& error) {
    return error.getName() == "org.andromeda.Link1.Error.Refused" && error.getMessage() == "denied";
  }

} // namespace

Requested<bool>& LinkService::connectionWish(const std::string& deviceId) {
  return m_connectionWishes.try_emplace(deviceId, [this] { notify(); }).first->second;
}

void LinkService::connect(const std::string& deviceId, std::function<void(bool)> done) {
  const auto ticket = connectionWish(deviceId).request(true);
  constexpr auto kPhoneRetry = std::chrono::seconds(30);
  m_connectDeadline[deviceId] = std::chrono::steady_clock::now() + kPhoneRetry;
  m_connectTimer.start(kPhoneRetry + std::chrono::seconds(1), [this] { notify(); });
  m_link->callMethodAsync("Connect")
      .onInterface(kLinkInterface)
      .withArguments(deviceId)
      .uponReplyInvoke([this, deviceId, ticket, done = std::move(done)](std::optional<sdbus::Error> error) {
        logFailure("Connect", error);
        if (error.has_value()) {
          m_connectDeadline.erase(deviceId);
          connectionWish(deviceId).end(ticket);
        } else {
          connectionWish(deviceId).accepted(ticket, !paused(deviceId));
        }
        if (done) {
          done(!error.has_value());
        }
        notify();
      });
}

void LinkService::disconnect(const std::string& deviceId, std::function<void(bool)> done) {
  m_connectDeadline.erase(deviceId);
  const auto ticket = connectionWish(deviceId).request(false);
  m_link->callMethodAsync("Disconnect")
      .onInterface(kLinkInterface)
      .withArguments(deviceId)
      .uponReplyInvoke([this, deviceId, ticket, done = std::move(done)](std::optional<sdbus::Error> error) {
        logFailure("Disconnect", error);
        if (error.has_value()) {
          connectionWish(deviceId).end(ticket);
        } else {
          connectionWish(deviceId).accepted(ticket, !paused(deviceId));
        }
        if (done) {
          done(!error.has_value());
        }
        notify();
      });
}

void LinkService::forgetPhotos(const std::string& deviceId) {
  m_photoLists.erase(deviceId);
  m_photoEpoch[deviceId].advance();
  m_thumbnails.eraseIf([&](const PhotoKey& key, const auto&) { return key.first == deviceId; });
  std::erase_if(m_thumbnailsLoading, [&](const PhotoKey& key) { return key.first == deviceId; });
}

void LinkService::requestPhotos(const std::string& deviceId, std::uint16_t count) {
  m_photoLists[deviceId].state = LinkPhotosState::Loading;
  m_photoEpoch[deviceId].advance();
  const LatestRequest::Ticket generation = m_photoEpoch[deviceId].ticket();
  m_link->callMethodAsync("RecentPhotos")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, count)
      .uponReplyInvoke([this, deviceId, generation](
                           std::optional<sdbus::Error> error,
                           std::vector<sdbus::Struct<std::string, std::string, std::uint64_t>> photos
                       ) {
        if (!m_photoEpoch[deviceId].current(generation)) {
          return;
        }
        PhotoList& result = m_photoLists[deviceId];
        result.photos.clear();
        if (error.has_value()) {
          result.state = isDenied(*error) ? LinkPhotosState::Denied : LinkPhotosState::Unavailable;
          kLog.debug("RecentPhotos failed: {}", error->getMessage());
        } else {
          result.state = LinkPhotosState::Ready;
          for (const auto& photo : photos) {
            result.photos.push_back({.path = photo.get<0>(), .name = photo.get<1>(), .added = photo.get<2>()});
          }
        }
        notify();
      });
}

LinkPhotosState LinkService::photosState(const std::string& deviceId) const {
  const auto it = m_photoLists.find(deviceId);
  return it != m_photoLists.end() ? it->second.state : LinkPhotosState::Unknown;
}

const std::vector<LinkPhoto>* LinkService::photos(const std::string& deviceId) const {
  const auto it = m_photoLists.find(deviceId);
  return it != m_photoLists.end() && it->second.state == LinkPhotosState::Ready ? &it->second.photos : nullptr;
}

std::shared_ptr<const NotificationImageData>
LinkService::photoThumbnail(const std::string& deviceId, const std::string& path, std::uint16_t size) {
  PhotoKey key{deviceId, path};
  if (const auto* image = m_thumbnails.find(key)) {
    return *image;
  }
  if (!m_thumbnailsLoading.insert(key).second) {
    return nullptr;
  }
  const LatestRequest::Ticket generation = m_photoEpoch[deviceId].ticket();
  m_link->callMethodAsync("Thumbnail")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, path, size)
      .uponReplyInvoke([this, key, generation](std::optional<sdbus::Error> error, std::vector<std::uint8_t> png) {
        logFailure("Thumbnail", error);
        if (!m_photoEpoch[key.first].current(generation)) {
          m_thumbnailsLoading.erase(key);
          return;
        }
        // Phone data is untrusted: the memory-safe decoder, on the worker.
        SharedWorker::instance().post<std::shared_ptr<const NotificationImageData>>(
            m_alive,
            [png = std::move(png)]() -> std::shared_ptr<const NotificationImageData> {
              auto decoded = decodeWuffsImage(png.data(), png.size());
              if (!decoded) {
                return nullptr;
              }
              auto image = std::make_shared<NotificationImageData>();
              image->width = decoded->width;
              image->height = decoded->height;
              image->rowStride = decoded->width * 4;
              image->channels = 4;
              image->hasAlpha = true;
              image->data = std::move(decoded->pixels);
              return image;
            },
            [this, key, generation](std::shared_ptr<const NotificationImageData> image) {
              m_thumbnailsLoading.erase(key);
              if (!m_photoEpoch[key.first].current(generation)) {
                return;
              }
              if (image == nullptr) {
                kLog.debug("thumbnail did not decode");
              }
              m_thumbnails.put(key, std::move(image));
              notify();
            }
        );
      });
  return nullptr;
}

void LinkService::listFiles(
    const std::string& deviceId, const std::string& path,
    std::function<void(std::optional<LinkRefusal>, std::vector<LinkFile>)> done
) {
  m_link->callMethodAsync("ListFiles")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, path)
      .uponReplyInvoke([done = std::move(done)](
                           std::optional<sdbus::Error> error,
                           std::vector<sdbus::Struct<std::string, bool, std::uint64_t, std::uint64_t>> entries
                       ) {
        if (error.has_value()) {
          done(refusal(*error), {});
          return;
        }
        std::vector<LinkFile> files;
        files.reserve(entries.size());
        for (const auto& entry : entries) {
          files.push_back({.name = entry.get<0>(), .folder = entry.get<1>(), .size = entry.get<2>()});
        }
        done(std::nullopt, std::move(files));
      });
}

void LinkService::readFile(
    const std::string& deviceId, const std::string& path, std::uint64_t offset, std::uint32_t length,
    std::function<void(std::optional<LinkRefusal>, std::vector<std::uint8_t>)> done
) {
  m_link->callMethodAsync("ReadFile")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, path, offset, length)
      .uponReplyInvoke([done = std::move(done)](std::optional<sdbus::Error> error, std::vector<std::uint8_t> data) {
        done(error.has_value() ? std::optional(refusal(*error)) : std::nullopt, std::move(data));
      });
}

void LinkService::askSharing(
    const std::string& deviceId, const std::string& feature, std::function<void(std::optional<LinkRefusal>)> done
) {
  m_link->callMethodAsync("AskSharing")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, feature)
      .uponReplyInvoke([done = std::move(done)](std::optional<sdbus::Error> error) {
        logFailure("AskSharing", error);
        done(error.has_value() ? std::optional(refusal(*error)) : std::nullopt);
      });
}

void LinkService::savePhoto(
    const std::string& deviceId, const std::string& path, std::function<void(LinkSaveResult)> done
) {
  m_link->callMethodAsync("SavePhoto")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, path)
      .uponReplyInvoke([done = std::move(done)](std::optional<sdbus::Error> error, std::string) {
        logFailure("SavePhoto", error);
        if (!error.has_value()) {
          done(LinkSaveResult::Saved);
        } else {
          done(isDenied(*error) ? LinkSaveResult::Denied : LinkSaveResult::Failed);
        }
      });
}

void LinkService::setPhoneAudio(const std::string& deviceId, PhoneAudio audio, bool on) {
  const char* method = audio == PhoneAudio::Mic ? (on ? "StartMic" : "StopMic") : (on ? "StartPhoneSound" : "StopPhoneSound");
  m_link->callMethodAsync(method)
      .onInterface(kLinkInterface)
      .withArguments(deviceId)
      .uponReplyInvoke([method](std::optional<sdbus::Error> error) { logFailure(method, error); });
}

void LinkService::ring(const std::string& deviceId, bool on) {
  m_link->callMethodAsync("Ring")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, on)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("Ring", error); });
}

void LinkService::sendText(
    const std::string& deviceId, const std::string& to, const std::string& body,
    std::function<void(std::optional<std::string>)> done
) {
  m_link->callMethodAsync("SendText")
      .onInterface(kLinkInterface)
      .withTimeout(kSendTextTimeout)
      .withArguments(deviceId, to, body)
      .uponReplyInvoke([done = std::move(done)](std::optional<sdbus::Error> error) {
        logFailure("SendText", error);
        done(error.has_value() ? std::optional<std::string>(error->getMessage()) : std::nullopt);
      });
}

const std::vector<LinkText>* LinkService::texts(const std::string& deviceId) const {
  const auto it = m_texts.find(deviceId);
  return it != m_texts.end() ? &it->second : nullptr;
}

std::string LinkService::contactName(const std::string& deviceId, const std::string& address) const {
  if (const auto names = m_contactNames.find(deviceId); names != m_contactNames.end()) {
    if (const auto name = names->second.find(numberKey(address)); name != names->second.end()) {
      return name->second;
    }
  }
  return address;
}

void LinkService::ping(const std::string& deviceId) {
  m_link->callMethodAsync("Ping")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, std::string())
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("Ping", error); });
}

void LinkService::setCommands(const std::vector<LinkCommand>& commands) {
  std::vector<sdbus::Struct<std::string, std::string>> lines;
  for (const auto& command : commands) {
    lines.emplace_back(command.name, command.command);
  }
  m_link->callMethodAsync("SetCommands")
      .onInterface(kLinkInterface)
      .withArguments(lines)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("SetCommands", error); });
}

void LinkService::onPinged(const std::string& deviceId, const std::string& message) {
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = i18n::tr("notifications.internal.link-ping", "device", deviceName(deviceId));
  request.body = message;
  request.origin = NotificationOrigin::Internal;
  request.icon = std::string("andromeda-glyph:device-mobile-message");
  (void)m_notifications.addOrReplace(std::move(request));
}

void LinkService::onRingRequested(const std::string& deviceId, bool on) {
  if (!on) {
    if (m_ringingFor == deviceId) {
      stopRinging();
    }
    return;
  }
  if (m_ringingFor.has_value()) {
    return;
  }
  m_ringingFor = deviceId;
  const auto playOnce = [this]() {
    if (const auto sounds = m_sounds.lock()) {
      sounds->playAlert(kRingSound);
    }
  };
  playOnce();
  // The sound player has no loop, so the ring is the sound played again until it stops.
  m_ringRepeat.startRepeating(kRingRepeat, playOnce);
  m_ringLimit.start(kRingLimit, [this]() { stopRinging(); });
  const std::string stop = i18n::tr("notifications.internal.link-ring-stop");
  NotificationRequest request;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = i18n::tr("notifications.internal.link-ring-title", "device", deviceName(deviceId));
  request.body = i18n::tr("notifications.internal.link-ring-body");
  request.origin = NotificationOrigin::Internal;
  request.urgency = Urgency::Critical;
  request.dndPolicy = NotificationDndPolicy::Bypass;
  request.timeout = 0;
  request.icon = std::string("andromeda-glyph:device-mobile");
  request.actions = {"default", stop, "stop", stop};
  m_ringNotification = m_notifications.addOrReplace(std::move(request));
  m_link->callMethodAsync("DesktopRinging")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, true)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("DesktopRinging", error); });
  notify();
}

void LinkService::onCall(
    const std::string& deviceId, const std::string& state, const std::string& number, const std::string& name,
    const std::string& app
) {
  const bool wasRinging = m_call.has_value() && m_call->deviceId == deviceId && m_call->ringing;
  applyCall(deviceId, state, number, name, app);
  if (state == "ringing" && !wasRinging) {
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    // An app call (Messenger) has a name and no number: whoever the app knows by name counts as a contact.
    const bool contact = number.empty() ? !name.empty() : contactName(deviceId, number) != number;
    const bool repeated = m_recentCalls.note(number.empty() ? name : numberKey(number), now);
    const focus::Focus* active = m_notifications.focus().current(now);
    m_callHeld = active != nullptr && active->callsSet
        && focus::decide(active, {.link = focus::LinkKind::Call, .contact = contact, .repeatedCall = repeated}, false).verdict
            == focus::Verdict::Hold;
  }
  if (state == "ringing" && m_callHeld) {
    if (m_activityCallback) {
      m_activityCallback();
    }
    return;
  }
  if (m_activityCallback) {
    m_activityCallback();
    // The island shows the call and its actions; the alert sound replaces the toast's.
    if (state == "ringing" && !wasRinging) {
      if (const auto sounds = m_sounds.lock()) {
        sounds->play(SoundPlayer::kEventNotification);
      }
    }
    return;
  }
  if (state != "ringing") {
    closeCallNotification(deviceId);
    return;
  }
  const auto shown = m_callNotifications.find(deviceId);
  const std::string caller =
      !name.empty() ? name : (!number.empty() ? number : i18n::tr("notifications.internal.link-call-unknown"));
  NotificationRequest request;
  request.replacesId = shown != m_callNotifications.end() ? shown->second : 0;
  request.appName = i18n::tr("notifications.internal.link");
  request.summary = i18n::tr("notifications.internal.link-call-title", "caller", caller);
  const std::string body = i18n::tr("notifications.internal.link-call-body", "device", deviceName(deviceId));
  request.body = !app.empty() ? app + " · " + body : name.empty() || number.empty() ? body : number + " · " + body;
  request.origin = NotificationOrigin::Internal;
  request.urgency = Urgency::Critical;
  request.timeout = 0;
  request.icon = std::string("andromeda-glyph:phone-call");
  request.actions = {
      "call:mute", i18n::tr("notifications.internal.link-call-mute"), "call:decline",
      i18n::tr("notifications.internal.link-call-decline")
  };
  if (const std::uint32_t id = m_notifications.addOrReplace(std::move(request)); id != 0) {
    m_callNotifications[deviceId] = id;
    m_callDevices[id] = deviceId;
  }
}

void LinkService::closeCallNotification(const std::string& deviceId) {
  const auto shown = m_callNotifications.find(deviceId);
  if (shown == m_callNotifications.end()) {
    return;
  }
  const std::uint32_t id = shown->second;
  m_callNotifications.erase(shown);
  m_callDevices.erase(id);
  (void)m_notifications.close(id, CloseReason::ClosedByCall);
}

void LinkService::stopRinging() {
  if (!m_ringingFor.has_value()) {
    return;
  }
  const std::string deviceId = *std::exchange(m_ringingFor, std::nullopt);
  m_ringRepeat.stop();
  m_ringLimit.stop();
  if (const std::uint32_t shown = std::exchange(m_ringNotification, 0); shown != 0) {
    (void)m_notifications.close(shown, CloseReason::ClosedByCall);
  }
  m_link->callMethodAsync("DesktopRinging")
      .onInterface(kLinkInterface)
      .withArguments(deviceId, false)
      .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("DesktopRinging", error); });
  notify();
}

void LinkService::onNotificationClosed(std::uint32_t id, CloseReason /*reason*/) {
  if (const auto call = m_callDevices.find(id); call != m_callDevices.end()) {
    m_callNotifications.erase(call->second);
    m_callDevices.erase(call);
    return;
  }
  if (id != 0 && id == m_ringNotification) {
    m_ringNotification = 0;
    stopRinging();
    return;
  }
  if (id != 0 && id == m_hotspotAsk) {
    m_hotspotAsk = 0;
  }
}

void LinkService::onAction(std::uint32_t id, const std::string& action, const std::string& activationToken) {
  if (id != 0 && id == m_hotspotAsk && action.starts_with("hotspot:")) {
    m_hotspotAsk = 0;
    if (action == "hotspot:always") {
      setGrant(m_hotspotAskDevice, "nearby", true);
    }
    m_link->callMethodAsync("AnswerHotspot")
        .onInterface(kLinkInterface)
        .withArguments(m_hotspotAskDevice, action != "hotspot:decline")
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("AnswerHotspot", error); });
    return;
  }
  if (const auto call = m_callDevices.find(id); call != m_callDevices.end() && action.starts_with("call:")) {
    m_link->callMethodAsync("CallAction")
        .onInterface(kLinkInterface)
        .withArguments(call->second, action.substr(5))
        .uponReplyInvoke([](std::optional<sdbus::Error> error) { logFailure("CallAction", error); });
    return;
  }
  if (id != 0 && id == m_ringNotification) {
    m_ringNotification = 0;
    stopRinging();
    return;
  }
  if (const auto transfer = m_transferActions.find(id); transfer != m_transferActions.end()) {
    const TransferAction target = transfer->second;
    m_transferActions.erase(transfer);
    if (action == "accept") {
      callTransfer("AcceptTransfer", target.transferId);
    } else if (action == "decline") {
      callTransfer("DeclineTransfer", target.transferId);
    } else if (action == "cancel") {
      callTransfer("CancelTransfer", target.transferId);
    } else if ((action == "default" || action == "open") && !target.paths.empty()) {
      (void)net::openInBrowser(uri::fileUri(target.paths.front()), activationToken);
    } else if (action == "folder" && !target.paths.empty()) {
      (void)net::openInBrowser(uri::fileUri(std::filesystem::path(target.paths.front()).parent_path().native()), activationToken);
    }
    return;
  }
  const auto it = m_received.find(id);
  if (it == m_received.end()) {
    return;
  }
  const ReceivedShare received = std::move(it->second);
  m_received.erase(it);
  if (received.link && (action == "default" || action == "open")) {
    if (!net::openInBrowser(received.text, activationToken)) {
      kLog.warn("opening a received link failed");
    }
  } else if (!received.link && (action == "default" || action == "copy")) {
    (void)m_clipboard.copyText(received.text);
  }
}

void LinkService::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::linkDevices, [this](const std::string&) -> std::string {
    if (!m_available) {
      return "error: andromeda-linkd is not running\n";
    }
    std::string out;
    for (const auto& device : m_devices) {
      out += device.id + (device.connected ? " connected " : " disconnected ") + device.name + "\n";
    }
    return out;
  });
  ipc.bind(noctalia::cli::msg::linkPair, [this](const std::string&) -> std::string {
    if (!m_available) {
      return "error: andromeda-linkd is not running\n";
    }
    startPairing();
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::linkPairing, [this](const std::string&) -> std::string {
    if (m_pairing.has_value()) {
      return "open " + m_pairing->code + " " + m_pairing->uri + "\n";
    }
    if (m_outcome.has_value()) {
      return m_outcome->expired ? std::string("expired\n") : (m_outcome->paired ? "paired " : "failed ") + m_outcome->detail + "\n";
    }
    return "none\n";
  });
  ipc.bind(noctalia::cli::msg::linkUnpair, [this](const std::string& args) -> std::string {
    const std::string id = StringUtils::trim(args);
    if (!std::ranges::contains(m_devices, id, &LinkDevice::id)) {
      return "error: no paired device " + id + "\n";
    }
    unpair(id);
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::linkSendFile, [this](const std::string& args) -> std::string {
    std::vector<std::string> words = noctalia::ipc::splitWords(args);
    if (words.size() < 2) {
      return "error: link-send-file <device-id> <path>...\n";
    }
    const std::string id = words.front();
    const auto device = std::ranges::find(m_devices, id, &LinkDevice::id);
    if (device == m_devices.end()) {
      return "error: no paired device " + id + "\n";
    }
    if (!device->connected) {
      return "error: " + device->name + " is not connected\n";
    }
    words.erase(words.begin());
    const std::vector<std::string> failed = sendFiles(id, words);
    if (!failed.empty()) {
      return "error: cannot open " + failed.front() + "\n";
    }
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::linkRing, [this](const std::string& args) -> std::string {
    const std::string trimmed = StringUtils::trim(args);
    const auto space = trimmed.find(' ');
    const std::string id = trimmed.substr(0, space);
    const std::string mode = space == std::string::npos ? std::string() : StringUtils::trim(trimmed.substr(space + 1));
    const auto device = std::ranges::find(m_devices, id, &LinkDevice::id);
    if (device == m_devices.end()) {
      return "error: no paired device " + id + "\n";
    }
    if (!device->connected) {
      return "error: " + device->name + " is not connected\n";
    }
    if (!mode.empty() && mode != "stop") {
      return "error: link-ring <device-id> [stop]\n";
    }
    ring(id, mode.empty());
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::linkRinging, [this](const std::string&) -> std::string {
    std::string out;
    if (m_ringingFor.has_value()) {
      out += "desktop " + *m_ringingFor + "\n";
    }
    for (const auto& id : m_phonesRinging) {
      out += "phone " + id + "\n";
    }
    return out.empty() ? "none\n" : out;
  });
  ipc.bind(noctalia::cli::msg::linkShare, [this](const std::string& args) -> std::string {
    const std::string trimmed = StringUtils::trim(args);
    const auto firstSpace = trimmed.find(' ');
    const auto secondSpace = firstSpace == std::string::npos ? firstSpace : trimmed.find(' ', firstSpace + 1);
    if (secondSpace == std::string::npos) {
      return "error: link-share <device-id> <text|link> <text>\n";
    }
    const std::string id = trimmed.substr(0, firstSpace);
    const std::string kind = trimmed.substr(firstSpace + 1, secondSpace - firstSpace - 1);
    const auto device = std::ranges::find(m_devices, id, &LinkDevice::id);
    if (device == m_devices.end()) {
      return "error: no paired device " + id + "\n";
    }
    if (!device->connected) {
      return "error: " + device->name + " is not connected\n";
    }
    if (kind != "text" && kind != "link") {
      return "error: kind is text or link\n";
    }
    share(id, kind, trimmed.substr(secondSpace + 1));
    return "ok\n";
  });
}
