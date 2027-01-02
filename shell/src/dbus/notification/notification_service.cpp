#include "notification_service.h"
#include "protocols/bus_names.h"

#include "core/log.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "net/uri.h"
#include "notification/notification_link.h"
#include "notification/notification_manager.h"
#include "util/string_utils.h"

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <cstdint>
#include <sdbus-c++/Error.h>
#include <sdbus-c++/Types.h>
#include <string>
#include <tuple>
#include <unistd.h>

namespace {
  constexpr Logger kLog("notification");
} // namespace

static const sdbus::ServiceName kBusName{notification_dbus::kFreedesktopNotificationsBusName};
static const sdbus::ObjectPath kObjectPath{"/org/freedesktop/Notifications"};
static constexpr auto kInterface = "org.freedesktop.Notifications";
static constexpr auto kSignalNotificationReplied = "NotificationReplied";
static constexpr auto kSignalActivationToken = "ActivationToken";

namespace {

  const sdbus::ServiceName kDbusBusName{busname::kDaemon};
  const sdbus::ObjectPath kDbusObjectPath{busname::kDaemonPath};
  constexpr auto kDbusInterface = busname::kDaemon;

  constexpr uint32_t kNameFlagAllowReplacement = 1U;
  constexpr uint32_t kNameFlagDoNotQueue = 4U;

  constexpr uint32_t kNameReplyPrimaryOwner = 1U;
  constexpr uint32_t kNameReplyInQueue = 2U;
  constexpr uint32_t kNameReplyExists = 3U;
  constexpr uint32_t kNameReplyAlreadyOwner = 4U;

  [[nodiscard]] std::unique_ptr<sdbus::IProxy> dbusDaemonProxy(sdbus::IConnection& connection) {
    return sdbus::createProxy(connection, kDbusBusName, kDbusObjectPath);
  }

} // namespace

namespace notification_dbus {

  void acquireBusName(sdbus::IConnection& connection) {
    auto proxy = dbusDaemonProxy(connection);

    const uint32_t flags = kNameFlagAllowReplacement | kNameFlagDoNotQueue;
    uint32_t reply = 0;
    proxy->callMethod("RequestName")
        .onInterface(kDbusInterface)
        .withArguments(std::string{kFreedesktopNotificationsBusName}, flags)
        .storeResultsTo(reply);

    if (reply == kNameReplyPrimaryOwner || reply == kNameReplyAlreadyOwner) {
      return;
    }

    const char* detail = reply == kNameReplyExists ? "org.freedesktop.Notifications is owned by another service"
        : reply == kNameReplyInQueue               ? "org.freedesktop.Notifications acquisition was queued"
                                                   : "unexpected RequestName reply";
    throw sdbus::Error(sdbus::Error::Name{"org.freedesktop.DBus.Error.AccessDenied"}, detail);
  }

  bool ownsBusName(sdbus::IConnection& connection) {
    try {
      auto proxy = dbusDaemonProxy(connection);
      std::string owner;
      proxy->callMethod("GetNameOwner")
          .onInterface(kDbusInterface)
          .withArguments(std::string{kFreedesktopNotificationsBusName})
          .storeResultsTo(owner);
      return owner == connection.getUniqueName();
    } catch (const sdbus::Error& e) {
      kLog.debug("notification GetNameOwner failed: {}", e.what());
      return false;
    }
  }

} // namespace notification_dbus

NotificationService::NotificationService(
    SessionBus& bus, NotificationManager& manager, notification_dbus::SettingsPageExists settingsPageExists
)
    : m_bus(bus), m_manager(manager), m_settingsPageExists(std::move(settingsPageExists)) {
  try {
    m_object = sdbus::createObject(m_bus.connection(), kObjectPath);

    m_object
        ->addVTable(
            sdbus::registerMethod("Notify")
                .withInputParamNames(
                    "app_name", "replaces_id", "app_icon", "summary", "body", "actions", "hints", "expire_timeout"
                )
                .withOutputParamNames("id")
                .implementedAs([this](
                                   const std::string& app_name, uint32_t replaces_id, const std::string& app_icon,
                                   const std::string& summary, const std::string& body,
                                   const std::vector<std::string>& actions,
                                   const std::map<std::string, sdbus::Variant>& hints, int32_t expire_timeout
                               ) {
                  return onNotify(app_name, replaces_id, app_icon, summary, body, actions, hints, expire_timeout);
                }),

            sdbus::registerMethod("GetCapabilities").withOutputParamNames("capabilities").implementedAs([this] {
              return onGetCapabilities();
            }),

            sdbus::registerMethod("GetNotifications")
                .withOutputParamNames("active_notifications")
                .implementedAs([this] { return onGetNotifications(); }),

            sdbus::registerMethod("GetServerInformation")
                .withOutputParamNames("name", "vendor", "version", "spec_version")
                .implementedAs([this] { return onGetServerInformation(); }),

            sdbus::registerMethod("CloseNotification").withInputParamNames("id").implementedAs([this](uint32_t id) {
              onCloseNotification(id);
            }),

            sdbus::registerMethod("InvokeAction")
                .withInputParamNames("id", "action_key")
                .implementedAs([this](uint32_t id, const std::string& actionKey) { onInvokeAction(id, actionKey); }),

            sdbus::registerSignal("NotificationClosed").withParameters<uint32_t, uint32_t>("id", "reason"),

            sdbus::registerSignal(kSignalActivationToken)
                .withParameters<uint32_t, std::string>("id", "activation_token"),

            sdbus::registerSignal("ActionInvoked").withParameters<uint32_t, std::string>("id", "action_key"),

            sdbus::registerSignal(kSignalNotificationReplied).withParameters<uint32_t, std::string>("id", "text")
        )
        .forInterface(kInterface);

    notification_dbus::acquireBusName(m_bus.connection());
    m_nameAcquired = true;
    m_manager.setActionInvokeCallback([this](
                                          uint32_t id, const std::string& actionKey, const std::string& activationToken,
                                          const std::string& sender
                                      ) { emitActionInvoked(id, actionKey, activationToken, sender); });
    m_manager.setCloseCallback([this](uint32_t id, CloseReason reason, const std::string& sender) {
      emitClose(id, reason, sender);
    });
    m_manager.setReplyCallback(
        [this](uint32_t id, const std::string& text, const std::string& activationToken, const std::string& sender) {
          emitNotificationReplied(id, text, activationToken, sender);
        }
    );
  } catch (...) {
    m_manager.setCloseCallback(nullptr);
    m_manager.setActionInvokeCallback(nullptr);
    m_manager.setReplyCallback(nullptr);
    if (m_nameAcquired) {
      try {
        m_bus.connection().releaseName(kBusName);
      } catch (const sdbus::Error& e) {
        kLog.debug("notification daemon release after init failure failed: {}", e.what());
      }
      m_nameAcquired = false;
    }
    throw;
  }
}

NotificationService::~NotificationService() {
  m_manager.setCloseCallback(nullptr);
  m_manager.setActionInvokeCallback(nullptr);
  m_manager.setReplyCallback(nullptr);

  if (m_nameAcquired) {
    try {
      m_bus.connection().releaseName(kBusName);
    } catch (const sdbus::Error& e) {
      kLog.debug("notification daemon bus name release failed: {}", e.what());
    }
    m_nameAcquired = false;
  }

  if (m_object != nullptr) {
    try {
      m_object->unregister();
    } catch (const sdbus::Error& e) {
      kLog.debug("notification daemon object unregister failed: {}", e.what());
    }
  }
}

void NotificationService::processExpired() { m_manager.processExpired(); }

bool NotificationService::isHealthy() const {
  if (!m_nameAcquired) {
    return false;
  }
  return notification_dbus::ownsBusName(m_bus.connection());
}

static constexpr size_t kMaxStringLen = 1024;

namespace notification_dbus {
  // A hint of the wrong D-Bus type (a client bug) reads as absent, as the spec's hints are all optional.
  template <typename T>
  std::optional<T> hintValue(const std::map<std::string, sdbus::Variant>& hints, std::string_view key) {
    const auto it = hints.find(std::string(key));
    if (it == hints.end() || !it->second.containsValueOfType<T>()) {
      return std::nullopt;
    }
    return it->second.get<T>();
  }


  Urgency notifyUrgencyFromHints(const std::map<std::string, sdbus::Variant>& hints) {
    Urgency urgency = Urgency::Normal;
    if (const auto raw = hintValue<uint8_t>(hints, "urgency"); raw.has_value()
        && *raw <= static_cast<uint8_t>(Urgency::Critical)) {
      urgency = static_cast<Urgency>(*raw);
    }
    return urgency;
  }

  bool notifyTransientFromHints(const std::map<std::string, sdbus::Variant>& hints) {
    return hintValue<bool>(hints, "transient").value_or(false);
  }

  static bool notifyBoolHint(const std::map<std::string, sdbus::Variant>& hints, const std::string& key) {
    return hintValue<bool>(hints, key).value_or(false);
  }

  // The de facto progress hint: "value", 0..100. notify-send sends an int; other senders use any number type.
  static std::optional<float> notifyProgressFromHints(const std::map<std::string, sdbus::Variant>& hints) {
    double value = -1.0;
    if (const auto i = hintValue<std::int32_t>(hints, "value"); i.has_value()) {
      value = *i;
    } else if (const auto u = hintValue<std::uint32_t>(hints, "value"); u.has_value()) {
      value = *u;
    } else if (const auto b = hintValue<std::uint8_t>(hints, "value"); b.has_value()) {
      value = *b;
    } else if (const auto d = hintValue<double>(hints, "value"); d.has_value()) {
      value = *d;
    }
    return value >= 0.0 && value <= 100.0 ? std::optional(static_cast<float>(value / 100.0)) : std::nullopt;
  }

  static std::optional<std::string> notifyGroupFromHints(const std::map<std::string, sdbus::Variant>& hints) {
    if (const auto group = hintValue<std::string>(hints, "x-andromeda-group"); group.has_value()) {
      return StringUtils::truncateUtf8(*group, kMaxStringLen);
    }
    return std::nullopt;
  }

  std::vector<std::string> sanitizeNotifyActions(const std::vector<std::string>& actions) {
    std::vector<std::string> sanitized;
    sanitized.reserve(actions.size() - (actions.size() % 2));

    for (size_t i = 0; i + 1 < actions.size(); i += 2) {
      std::string actionKey = StringUtils::truncateUtf8(actions[i], kMaxStringLen);
      std::string label = StringUtils::truncateUtf8(actions[i + 1], kMaxStringLen);

      if (actionKey.empty()) {
        continue;
      }

      if (StringUtils::isBlank(label)) {
        label = i18n::tr("notifications.actions.fallback");
      }

      sanitized.push_back(std::move(actionKey));
      sanitized.push_back(std::move(label));
    }

    return sanitized;
  }

  std::optional<std::string> notifyIcon(
      const std::string& /*appName*/, const std::string& appIcon, const std::map<std::string, sdbus::Variant>& hints
  ) {
    std::optional<std::string> icon;
    if (!appIcon.empty()) {
      icon = StringUtils::truncateUtf8(appIcon, kMaxStringLen);
    }
    for (const char* key : {"image-path", "image_path"}) {
      if (const auto path = hintValue<std::string>(hints, key); path.has_value()) {
        icon = StringUtils::truncateUtf8(*path, kMaxStringLen);
      }
    }
    return icon;
  }

  std::optional<std::string> notifyCategoryFromHints(const std::map<std::string, sdbus::Variant>& hints) {
    if (const auto category = hintValue<std::string>(hints, "category"); category.has_value()) {
      return StringUtils::truncateUtf8(*category, kMaxStringLen);
    }
    return std::nullopt;
  }

  // Only a known Settings page id is kept; anything else is dropped.
  std::optional<std::string> notifySettingsPageFromHints(
      const std::map<std::string, sdbus::Variant>& hints, const SettingsPageExists& settingsPageExists
  ) {
    if (auto page = hintValue<std::string>(hints, "x-andromeda-settings-page");
        page.has_value() && settingsPageExists(*page)) {
      return page;
    }
    return std::nullopt;
  }

  std::optional<std::string> notifyDesktopEntryFromHints(const std::map<std::string, sdbus::Variant>& hints) {
    if (const auto entry = hintValue<std::string>(hints, "desktop-entry"); entry.has_value()) {
      return StringUtils::truncateUtf8(*entry, kMaxStringLen);
    }
    return std::nullopt;
  }

  namespace {

    using NotificationImageDataStruct = sdbus::Struct<
        std::int32_t, std::int32_t, std::int32_t, bool, std::int32_t, std::int32_t, std::vector<std::uint8_t>>;

    std::optional<NotificationImageData> decodeImageDataVariant(const sdbus::Variant& value) {
      try {
        const auto data = value.get<NotificationImageDataStruct>();
        NotificationImageData out;
        out.width = std::get<0>(data);
        out.height = std::get<1>(data);
        out.rowStride = std::get<2>(data);
        out.hasAlpha = std::get<3>(data);
        out.bitsPerSample = std::get<4>(data);
        out.channels = std::get<5>(data);
        out.data = std::get<6>(data);
        return out;
      } catch (const sdbus::Error&) {
      }

      try {
        const auto data = value.get<std::tuple<
            std::int32_t, std::int32_t, std::int32_t, bool, std::int32_t, std::int32_t, std::vector<std::uint8_t>>>();
        NotificationImageData out;
        out.width = std::get<0>(data);
        out.height = std::get<1>(data);
        out.rowStride = std::get<2>(data);
        out.hasAlpha = std::get<3>(data);
        out.bitsPerSample = std::get<4>(data);
        out.channels = std::get<5>(data);
        out.data = std::get<6>(data);
        return out;
      } catch (const sdbus::Error&) {
      }

      return std::nullopt;
    }

    // The bytes of an image-path hint's file, read at once: screenshot tools overwrite one temp file on every capture.
    std::vector<std::uint8_t> readImagePathBytes(std::string_view imagePath) {
      const std::string normalizedPath = uri::normalizeFileUrl(imagePath);
      if (normalizedPath.empty() || normalizedPath.front() != '/') {
        return {};
      }
      // One open, then fstat and read on that fd: the sender may swap the path for a FIFO or a device after a check.
      const int fd = ::open(normalizedPath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
      if (fd < 0) {
        return {};
      }
      // A notification image is a thumbnail: a larger file is not read into memory in the Notify call.
      constexpr std::size_t kMaxImagePathBytes = 16ULL * 1024ULL * 1024ULL;
      std::vector<std::uint8_t> bytes;
      struct stat st{};
      if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && static_cast<std::uintmax_t>(st.st_size) <= kMaxImagePathBytes) {
        bytes.resize(static_cast<std::size_t>(st.st_size));
        std::size_t done = 0;
        while (done < bytes.size()) {
          const ssize_t n = ::read(fd, bytes.data() + done, bytes.size() - done);
          if (n < 0 && errno == EINTR) {
            continue;
          }
          if (n <= 0) {
            break;
          }
          done += static_cast<std::size_t>(n);
        }
        bytes.resize(done);
      }
      ::close(fd);
      return bytes;
    }

    std::vector<std::uint8_t> notifyImagePathBytes(const std::map<std::string, sdbus::Variant>& hints) {
      for (const char* key : {"image-path", "image_path"}) {
        const auto path = hintValue<std::string>(hints, key);
        if (!path.has_value() || path->empty()) {
          continue;
        }
        const std::string truncated = StringUtils::truncateUtf8(*path, kMaxStringLen);
        if (truncated.empty()) {
          continue;
        }
        if (auto bytes = readImagePathBytes(truncated); !bytes.empty()) {
          return bytes;
        }
      }
      return {};
    }

  } // namespace

  std::optional<NotificationImageData> notifyImageDataFromHints(const std::map<std::string, sdbus::Variant>& hints) {
    for (const char* key : {"image-data", "image_data", "icon_data"}) {
      const auto it = hints.find(key);
      if (it == hints.end()) {
        continue;
      }

      auto decoded = decodeImageDataVariant(it->second);
      if (decoded.has_value()) {
        return decoded;
      }
    }

    return std::nullopt;
  }

  uint32_t ingestNotify(
      NotificationManager& manager, const SettingsPageExists& settingsPageExists, const std::string& app_name,
      uint32_t replaces_id, const std::string& app_icon, const std::string& summary, const std::string& body,
      const std::vector<std::string>& actions, const std::map<std::string, sdbus::Variant>& hints,
      int32_t expire_timeout, NotificationOwner owner, const std::string& sender
  ) {
    // A sandboxed app speaks for itself: under its own name, and the shell fetches nothing from the web for it. A sender
    // that left the bus before it could be looked at (Connection) may be one.
    const bool unknown = owner.kind == NotificationOwner::Kind::Connection;
    const bool own = unknown || owner.kind == NotificationOwner::Kind::App;
    const std::optional<std::string> app = own && !unknown ? std::optional(owner.id) : std::nullopt;
    std::optional<std::string> icon = notifyIcon(app_name, app_icon, hints);
    if (own && icon.has_value() && uri::isRemoteUrl(*icon)) {
      icon.reset();
    }
    const Urgency urgency = notifyUrgencyFromHints(hints);
    const bool resident = notifyBoolHint(hints, "x-andromeda-resident");
    const int32_t timeout = resident ? 0 : normalizeNotifyExpireTimeout(expire_timeout, urgency);
    const auto sanitizedActions = sanitizeNotifyActions(actions);

    std::optional<NotificationImageData> image = notifyImageDataFromHints(hints);
    // Notifiers that send only an image path (e.g. HyprCap): the file is read now and decoded on the worker.
    std::vector<std::uint8_t> encoded = image.has_value() ? std::vector<std::uint8_t>{} : notifyImagePathBytes(hints);
    const uint32_t id = manager.addOrReplace(
        NotificationRequest{
            .replacesId = replaces_id,
            .appName = StringUtils::truncateUtf8(app_name, kMaxStringLen),
            .summary = StringUtils::truncateUtf8(summary, kMaxStringLen),
            .body = StringUtils::sanitizeMarkup(StringUtils::truncateUtf8(body, kMaxStringLen)),
            .link = linkInMarkup(StringUtils::truncateUtf8(body, kMaxStringLen)),
            .owner = std::move(owner),
            .sender = sender,
            .urgency = urgency,
            .timeout = timeout,
            .transient = notifyTransientFromHints(hints),
            .suppressSound = notifyBoolHint(hints, "suppress-sound"),
            .actions = sanitizedActions,
            .icon = std::move(icon),
            .imageData = std::move(image),
            .category = notifyCategoryFromHints(hints),
            .desktopEntry = own ? app : notifyDesktopEntryFromHints(hints),
            .group = notifyGroupFromHints(hints),
            .settingsPage = own ? std::optional<std::string>{}
                                            : notifySettingsPageFromHints(hints, settingsPageExists),
            .resident = resident,
            .progress = notifyProgressFromHints(hints),
        }
    );
    if (!encoded.empty()) {
      manager.attachImageLater(id, std::move(encoded));
    }
    return id;
  }

} // namespace notification_dbus

uint32_t NotificationService::onNotify(
    const std::string& app_name, uint32_t replaces_id, const std::string& app_icon, const std::string& summary,
    const std::string& body, const std::vector<std::string>& actions,
    const std::map<std::string, sdbus::Variant>& hints, int32_t expire_timeout
) {
  return notification_dbus::ingestNotify(
      m_manager, m_settingsPageExists, app_name, replaces_id, app_icon, summary, body, actions, hints, expire_timeout,
      callerOwner(), m_object->getCurrentlyProcessedMessage().getSender()
  );
}

NotificationOwner NotificationService::callerOwner() const {
  const std::string sender = m_object->getCurrentlyProcessedMessage().getSender();
  const auto caller = busCaller(m_bus.connection(), sender);
  if (!caller.has_value()) {
    return NotificationOwner{.kind = NotificationOwner::Kind::Connection, .id = sender};
  }
  if (caller->kind == BusCaller::Kind::Host) {
    return NotificationOwner{.kind = NotificationOwner::Kind::Host};
  }
  return NotificationOwner{.kind = NotificationOwner::Kind::App, .id = caller->appId};
}

std::vector<std::string> NotificationService::onGetCapabilities() {
  return {"actions", "activation-token", "body", "persistence", "inline-reply"};
}

std::vector<std::map<std::string, sdbus::Variant>> NotificationService::onGetNotifications() {
  std::vector<std::map<std::string, sdbus::Variant>> result;
  const NotificationOwner owner = callerOwner();
  for (const auto& n : m_manager.all()) {
    if (n.owner != owner) {
      continue;
    }
    std::map<std::string, sdbus::Variant> notif;
    notif["id"] = sdbus::Variant(n.id);
    notif["app_name"] = sdbus::Variant(n.appName);
    notif["summary"] = sdbus::Variant(n.summary);
    notif["body"] = sdbus::Variant(n.body);
    notif["timeout"] = sdbus::Variant(n.timeout);
    notif["urgency"] = sdbus::Variant(static_cast<uint8_t>(n.urgency));
    notif["actions"] = sdbus::Variant(n.actions);
    notif["icon"] = sdbus::Variant(n.icon.value_or(""));
    notif["category"] = sdbus::Variant(n.category.value_or(""));
    notif["desktop_entry"] = sdbus::Variant(n.desktopEntry.value_or(""));
    result.push_back(notif);
  }
  return result;
}

void NotificationService::onCloseNotification(uint32_t id) {
  if (!m_manager.isOwnedBy(id, callerOwner()) || !m_manager.close(id, CloseReason::ClosedByCall)) {
    throw sdbus::Error(
        sdbus::Error::Name{"org.freedesktop.Notifications.Error.NotFound"}, "notification id was not found"
    );
  }
}

void NotificationService::emitClose(uint32_t id, CloseReason reason, const std::string& sender) {
  if (m_object == nullptr) {
    return;
  }
  try {
    // Only queue the outgoing signal here. Do NOT pump the bus with
    // processPendingEvent(): emitClose runs inside NotificationManager::close()
    // (itself invoked from the session-bus dispatch loop), and synchronously
    // dispatching the next queued incoming Notify/CloseNotification re-enters the
    // manager mid-mutation — invalidating live references/indices and crashing
    // under a notification burst. The poll loop flushes the queued signal.
    // Like ActionInvoked, address the signal to the notification's owner: other clients must not
    // see (and act on) closes of notifications they never sent.
    if (sender.empty()) {
      m_object->emitSignal("NotificationClosed")
          .onInterface(kInterface)
          .withArguments(id, static_cast<uint32_t>(reason));
      return;
    }
    auto signal = m_object->createSignal(sdbus::InterfaceName{kInterface}, sdbus::SignalName{"NotificationClosed"});
    signal.setDestination(sender);
    signal << id << static_cast<uint32_t>(reason);
    m_object->emitSignal(signal);
  } catch (const sdbus::Error& e) {
    kLog.debug("notification #{}: NotificationClosed emit failed: {}", id, e.what());
  }
}

void NotificationService::onInvokeAction(uint32_t id, const std::string& actionKey) {
  const std::string sanitizedKey = StringUtils::truncateUtf8(actionKey, kMaxStringLen);
  if (sanitizedKey.empty()) {
    throw sdbus::Error(
        sdbus::Error::Name{"org.freedesktop.Notifications.Error.InvalidAction"}, "action_key must not be empty"
    );
  }

  if (!m_manager.isOwnedBy(id, callerOwner()) || !m_manager.invokeAction(id, sanitizedKey, false)) {
    throw sdbus::Error(
        sdbus::Error::Name{"org.freedesktop.Notifications.Error.InvalidAction"},
        "action_key is not available for this notification"
    );
  }

  kLog.debug("notification action #{} key='{}'", id, Private{sanitizedKey});
}

void NotificationService::emitActionInvoked(
    uint32_t id, const std::string& actionKey, const std::string& activationToken, const std::string& sender
) {
  if (actionKey == "inline-reply") {
    kLog.warn("notification #{}: ActionInvoked with bare inline-reply (missing reply text)", id);
  } else {
    kLog.debug("notification #{}: action '{}'", id, Private{actionKey});
  }
  if (m_object == nullptr) {
    return;
  }
  if (!activationToken.empty()) {
    emitActivationToken(id, activationToken, sender);
  }
  try {
    // See emitClose(): never re-enter the bus dispatch from inside a manager
    // callback. Queue the signal; the poll loop flushes it.
    // Address it to the notification's owner: clients that don't check the id would otherwise treat
    // a click on another app's notification as their own (and e.g. request window activation).
    if (sender.empty()) {
      m_object->emitSignal("ActionInvoked").onInterface(kInterface).withArguments(id, actionKey);
      return;
    }
    auto signal = m_object->createSignal(sdbus::InterfaceName{kInterface}, sdbus::SignalName{"ActionInvoked"});
    signal.setDestination(sender);
    signal << id << actionKey;
    m_object->emitSignal(signal);
  } catch (const sdbus::Error& e) {
    kLog.debug("notification #{}: ActionInvoked emit failed key='{}': {}", id, Private{actionKey}, e.what());
  }
}

void NotificationService::emitActivationToken(
    uint32_t id, const std::string& activationToken, const std::string& sender
) {
  if (m_object == nullptr || activationToken.empty()) {
    return;
  }
  try {
    if (sender.empty()) {
      m_object->emitSignal(kSignalActivationToken).onInterface(kInterface).withArguments(id, activationToken);
      kLog.debug("notification #{}: ActivationToken sender is empty", id);
      return;
    }
    auto signal = m_object->createSignal(sdbus::InterfaceName{kInterface}, sdbus::SignalName{kSignalActivationToken});
    signal.setDestination(sender);
    signal << id << activationToken;
    m_object->emitSignal(signal);
  } catch (const sdbus::Error& e) {
    kLog.debug("notification #{}: ActivationToken emit failed: {}", id, e.what());
  }
}

void NotificationService::emitNotificationReplied(
    uint32_t id, const std::string& text, const std::string& activationToken, const std::string& sender
) {
  if (m_object == nullptr || text.empty()) {
    return;
  }
  if (!activationToken.empty()) {
    emitActivationToken(id, activationToken, sender);
  }
  if (sender.empty()) {
    kLog.debug("notification #{}: NotificationReplied sender is empty", id);
    return;
  }
  try {
    auto signal =
        m_object->createSignal(sdbus::InterfaceName{kInterface}, sdbus::SignalName{kSignalNotificationReplied});
    signal.setDestination(sender);
    signal << id << text;
    m_object->emitSignal(signal);
    kLog.debug("notification #{}: NotificationReplied emitted ({} bytes)", id, text.size());
  } catch (const sdbus::Error& e) {
    kLog.debug("notification #{}: NotificationReplied emit failed: {}", id, e.what());
  }
}

std::tuple<std::string, std::string, std::string, std::string> NotificationService::onGetServerInformation() {
  return {"andromeda", "andromeda", NOCTALIA_VERSION, "1.2"};
}
