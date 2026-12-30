#include "dbus/link/quickshare_service.h"

#include "cli/schema_msg.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "notification/notification_manager.h"
#include "util/direction_marks.h"
#include "util/event_link.h"
#include "util/string_utils.h"
#include "clipboard/clipboard_service.h"

#include <algorithm>
#include <array>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <utility>

namespace {

  constexpr Logger kLog("quick-share");

  const sdbus::ServiceName kLinkBusName{"org.andromeda.Link1"};
  const sdbus::ObjectPath kLinkPath{"/org/andromeda/Link1"};
  constexpr auto kInterface = "org.andromeda.Link1.QuickShare";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  // The daemon declines an unanswered offer after 60 s; the toast goes with it.
  constexpr std::int32_t kOfferTimeoutMs = 60000;

  using VariantMap = std::map<std::string, sdbus::Variant>;

  std::string humanSize(std::int64_t bytes) {
    constexpr std::array kUnits{"B", "KB", "MB", "GB", "TB"};
    auto value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1000.0 && unit + 1 < kUnits.size()) {
      value /= 1000.0;
      ++unit;
    }
    return unit == 0 ? std::format("{} B", bytes) : std::format("{:.1f} {}", value, kUnits[unit]);
  }

  // The start and the end of a long name, so its ending always shows.
  std::string shownName(const std::string& name) {
    constexpr std::size_t kLongest = 60;
    const std::string clean = withoutDirectionMarks(name);
    if (StringUtils::truncateUtf8CodePoints(clean, kLongest) == clean) {
      return clean;
    }
    std::size_t tail = clean.size() - std::min<std::size_t>(clean.size(), 20);
    while (tail < clean.size() && (static_cast<unsigned char>(clean[tail]) & 0xC0) == 0x80) {
      ++tail;
    }
    return StringUtils::truncateUtf8CodePoints(clean, kLongest - 20) + "…" + clean.substr(tail);
  }

} // namespace

QuickShareService::QuickShareService(SessionBus& bus, NotificationManager& notifications, ClipboardService& clipboard)
    : m_notifications(notifications), m_clipboard(clipboard) {
  m_linkOwner = NameOwnerWatch::name(
      bus.connection(), kLinkBusName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        // Offer and send ids belong to the old daemon: a stale Accept could name a new daemon's offer.
        for (const auto& [notification, id] : std::exchange(m_offerNotifications, {})) {
          m_notifications.close(notification);
        }
        m_offers.clear();
        m_sends.clear();
        m_nearby.clear();
        m_available = false;
        m_visible = false;
        m_discovering = false;
        notify();
        if (!newOwner.empty()) {
          refresh();
        }
      }
  );

  m_proxy = sdbus::createProxy(bus.connection(), kLinkBusName, kLinkPath);
  m_proxy->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](const std::string& interfaceName, const VariantMap& changed, const std::vector<std::string>&) {
        if (interfaceName == kInterface) {
          apply(changed);
        }
      });
  m_proxy->uponSignal("Offer")
      .onInterface(kInterface)
      .call([this](
                std::uint64_t id, const std::string& sender, const std::string& pin,
                const std::vector<sdbus::Struct<std::string, std::int64_t>>& files,
                const std::vector<std::string>& texts
            ) {
        std::vector<std::pair<std::string, std::int64_t>> list;
        list.reserve(files.size());
        for (const auto& file : files) {
          list.emplace_back(file.get<0>(), file.get<1>());
        }
        onOffer(id, sender, pin, list, texts);
      });
  m_proxy->uponSignal("Finished")
      .onInterface(kInterface)
      .call([this](
                std::uint64_t id, const std::string& status, const std::vector<std::string>& files,
                const std::vector<sdbus::Struct<std::string, std::string>>& texts, const std::string& error
            ) {
        std::vector<std::pair<std::string, std::string>> list;
        list.reserve(texts.size());
        for (const auto& text : texts) {
          list.emplace_back(text.get<0>(), text.get<1>());
        }
        onFinished(id, status, files, list, error);
      });
  m_proxy->uponSignal("SendPin")
      .onInterface(kInterface)
      .call([this](std::uint64_t id, const std::string& peer, const std::string& pin) {
        m_sends[id] = peer;
        tell(i18n::tr("quick-share.sending", "device", peer), i18n::tr("quick-share.sending-pin", "pin", pin));
      });
  m_proxy->uponSignal("SendFinished")
      .onInterface(kInterface)
      .call([this](std::uint64_t id, const std::string& status, const std::string& error) {
        const auto it = m_sends.find(id);
        const std::string peer = it != m_sends.end() ? it->second : std::string{};
        if (it != m_sends.end()) {
          m_sends.erase(it);
        }
        if (status == "sent") {
          tell(i18n::tr("quick-share.sent", "device", peer), {});
        } else if (status == "declined") {
          tell(i18n::tr("quick-share.declined", "device", peer), {});
        } else {
          tell(i18n::tr("quick-share.send-failed"), error);
        }
      });
}

QuickShareService::~QuickShareService() = default;

void QuickShareService::refresh() {
  m_proxy->callMethodAsync("GetAll")
      .onInterface(kPropertiesInterface)
      .withArguments(std::string{kInterface})
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, VariantMap properties) {
        if (error.has_value()) {
          kLog.debug("quick share unavailable: {}", error->what());
          return;
        }
        m_available = true;
        apply(properties);
      });
}

void QuickShareService::apply(const std::map<std::string, sdbus::Variant>& properties) {
  try {
    if (const auto it = properties.find("Visible"); it != properties.end()) {
      m_visible = it->second.get<bool>();
    }
    if (const auto it = properties.find("Name"); it != properties.end()) {
      m_name = it->second.get<std::string>();
    }
    if (const auto it = properties.find("Nearby"); it != properties.end()) {
      m_nearby.clear();
      for (const auto& peer : it->second.get<std::vector<sdbus::Struct<std::string, std::string>>>()) {
        m_nearby.emplace_back(peer.get<0>(), peer.get<1>());
      }
    }
  } catch (const sdbus::Error& e) {
    kLog.warn("malformed quick share property: {}", e.what());
  }
  notify();
}

void QuickShareService::notify() {
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void QuickShareService::setVisible(bool visible) {
  m_proxy->callMethodAsync("Set")
      .onInterface(kPropertiesInterface)
      .withArguments(std::string{kInterface}, std::string{"Visible"}, sdbus::Variant{visible})
      .uponReplyInvoke([this](std::optional<sdbus::Error> error) {
        if (error.has_value()) {
          kLog.warn("setting quick share visibility failed: {}", error->what());
          tell(i18n::tr("quick-share.visible-failed"), error->getMessage());
        }
      });
}

void QuickShareService::setDiscovering(bool discovering) {
  // Every StartDiscovery renews the daemon's 2 min limit, so a repeated on is not skipped.
  if (!discovering && !m_discovering) {
    return;
  }
  m_discovering = discovering;
  if (!discovering) {
    m_nearby.clear();
  }
  call(discovering ? "StartDiscovery" : "StopDiscovery");
  notify();
}

void QuickShareService::send(const std::string& peer, const std::vector<std::string>& paths) {
  std::vector<sdbus::Struct<sdbus::UnixFd, std::string>> files;
  files.reserve(paths.size());
  for (const auto& path : paths) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      tell(i18n::tr("quick-share.send-failed"), path);
      return;
    }
    files.emplace_back(sdbus::UnixFd{fd, sdbus::adopt_fd}, std::filesystem::path(path).filename().string());
  }
  m_proxy->callMethodAsync("Send")
      .onInterface(kInterface)
      .withArguments(peer, files)
      .uponReplyInvoke([this](std::optional<sdbus::Error> error, std::uint64_t /*id*/) {
        if (error.has_value()) {
          tell(i18n::tr("quick-share.send-failed"), error->getMessage());
        }
      });
}

void QuickShareService::tell(std::string summary, std::string body) {
  (void)m_notifications.addInternal(
      {.appName = i18n::tr("quick-share.app"),
       .summary = std::move(summary),
       .body = std::move(body),
       .target = NoticeTarget::Nothing{}}
  );
}

void QuickShareService::onOffer(
    std::uint64_t id, const std::string& sender, const std::string& pin,
    const std::vector<std::pair<std::string, std::int64_t>>& files, const std::vector<std::string>& texts
) {
  // The banner shows the title and the last lines: the count and the whole size go in the title, and no name is so long
  // that it hides the rest.
  const std::string from = StringUtils::truncateUtf8CodePoints(withoutDirectionMarks(sender), 40);
  std::string body;
  std::int64_t total = 0;
  for (const auto& [name, size] : files) {
    body += std::format("{} ({})\n", shownName(name), humanSize(size));
    total += size;
  }
  for (const auto& kind : texts) {
    body += i18n::tr(kind == "url" ? "quick-share.a-link" : "quick-share.some-text") + "\n";
  }
  body += i18n::tr("quick-share.pin", "pin", pin);
  const auto answer = [this, id](const char* method) -> NoticeCode {
    return [this, id, method](std::uint32_t notification, const std::string&) {
      if (m_offerNotifications.erase(notification) > 0) {
        call(method, id);
      }
    };
  };
  const std::uint32_t notification = m_notifications.addInternal(
      {.appName = i18n::tr("quick-share.app"),
       .summary = files.size() > 1
           ? i18n::tr("quick-share.offer-files", "device", from, "count", files.size(), "size", humanSize(total))
           : i18n::tr("quick-share.offer", "device", from),
       .body = std::move(body),
       .target = NoticeTarget::Nothing{},
       .buttons = {
           {"accept", i18n::tr("quick-share.accept"), answer("Accept")},
           {"decline", i18n::tr("quick-share.decline"), answer("Decline")},
       },
       .timeout = kOfferTimeoutMs,
       .icon = "andromeda-glyph:share"}
  );
  if (notification != 0) {
    m_offers[id] = Pending{.sender = sender};
    m_offerNotifications[notification] = id;
  }
}

void QuickShareService::onFinished(
    std::uint64_t id, const std::string& status, const std::vector<std::string>& files,
    const std::vector<std::pair<std::string, std::string>>& texts, const std::string& error
) {
  const auto offer = m_offers.find(id);
  const std::string sender = offer != m_offers.end() ? offer->second.sender : std::string{};
  if (offer != m_offers.end()) {
    m_offers.erase(offer);
  }
  // The sender can leave before an answer: its Accept and Decline go with it.
  const auto shown = std::ranges::find(m_offerNotifications, id, [](const auto& entry) { return entry.second; });
  if (shown != m_offerNotifications.end()) {
    const std::uint32_t notification = shown->first;
    m_offerNotifications.erase(shown);
    m_notifications.close(notification);
  }
  if (status == "failed") {
    tell(i18n::tr("quick-share.failed"), error);
    return;
  }
  if (status != "received") {
    return;
  }
  for (const auto& [kind, text] : texts) {
    // The sender says what it is: only a web address opens, anything else is text to copy.
    if (kind == "url" && event_link::isWebLink(text)) {
      (void)m_notifications.addInternal(
          {.appName = i18n::tr("quick-share.app"),
           .summary = i18n::tr("quick-share.received-link", "device", sender),
           .body = text,
           .target = NoticeTarget::Link{text},
           .buttons = {{"open", i18n::tr("quick-share.open"), NoticeTarget(NoticeTarget::Link{text})}},
           .persistInHistory = true,
           .icon = "andromeda-glyph:share"}
      );
      continue;
    }
    const NoticeCode copy = [this, text](std::uint32_t, const std::string&) { (void)m_clipboard.copyText(text); };
    (void)m_notifications.addInternal(
        {.appName = i18n::tr("quick-share.app"),
         .summary = i18n::tr("quick-share.received-text", "device", sender),
         .body = text,
         .target = NoticeTarget::Nothing{},
         .buttons = {
             {"default", i18n::tr("quick-share.copy"), copy},
             {"copy", i18n::tr("quick-share.copy"), copy},
         },
         .icon = "andromeda-glyph:share"}
    );
  }
  if (files.empty()) {
    return;
  }
  std::string body;
  for (const auto& path : files) {
    body += std::filesystem::path(path).filename().string() + "\n";
  }
  // A single file opens itself; several open their folder with all of them selected.
  const NoticeTarget target = files.size() == 1 ? NoticeTarget(NoticeTarget::File{files.front()})
                                                : NoticeTarget(NoticeTarget::InFolder{files});
  (void)m_notifications.addInternal(
      {.appName = i18n::tr("quick-share.app"),
       .summary = i18n::tr("quick-share.received-files", "device", sender),
       .body = StringUtils::trim(body),
       .target = target,
       .buttons = {
           {"open", i18n::tr("quick-share.open"), target},
           {"folder", i18n::tr("quick-share.show-in-folder"), NoticeTarget(NoticeTarget::InFolder{files})},
       },
       .persistInHistory = true,
       .icon = "andromeda-glyph:share"}
  );
}

void QuickShareService::call(const std::string& method) {
  m_proxy->callMethodAsync(method).onInterface(kInterface).uponReplyInvoke([method](std::optional<sdbus::Error> error) {
    if (error.has_value()) {
      kLog.warn("{} failed: {}", method, error->what());
    }
  });
}

void QuickShareService::call(const std::string& method, std::uint64_t id) {
  m_proxy->callMethodAsync(method)
      .onInterface(kInterface)
      .withArguments(id)
      .uponReplyInvoke([method](std::optional<sdbus::Error> error) {
        if (error.has_value()) {
          kLog.warn("{} failed: {}", method, error->what());
        }
      });
}

void QuickShareService::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::quickShareVisible, [this](const std::string& args) -> std::string {
    if (!m_available) {
      return "error: andromeda-linkd is not running\n";
    }
    const std::string arg = StringUtils::trim(args);
    if (arg == "on" || arg == "off" || arg == "toggle") {
      const bool next = arg == "toggle" ? !m_visible : arg == "on";
      setVisible(next);
      return next ? "on\n" : "off\n";
    }
    if (!arg.empty()) {
      return "error: on, off, or toggle\n";
    }
    return m_visible ? "on\n" : "off\n";
  });
  ipc.bind(noctalia::cli::msg::quickShareNearby, [this](const std::string& args) -> std::string {
    if (!m_available) {
      return "error: andromeda-linkd is not running\n";
    }
    const std::string arg = StringUtils::trim(args);
    if (arg == "on" || arg == "off") {
      setDiscovering(arg == "on");
      return "ok\n";
    }
    std::string out;
    for (const auto& [id, name] : m_nearby) {
      out += id + " " + name + "\n";
    }
    return out;
  });
  ipc.bind(noctalia::cli::msg::quickShareSend, [this](const std::string& args) -> std::string {
    const std::string trimmed = StringUtils::trim(args);
    const auto words = StringUtils::split(trimmed, ' ');
    if (words.size() < 2) {
      return "error: usage: quickshare-send <nearby id> <path...>\n";
    }
    send(std::string(words.front()), std::vector<std::string>(words.begin() + 1, words.end()));
    return "ok\n";
  });
}
