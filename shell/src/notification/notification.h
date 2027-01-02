#pragma once

#include "dbus/notice_target.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

enum class Urgency : uint8_t {
  Low = 0,
  Normal = 1,
  Critical = 2,
};

// org.freedesktop.Notifications close reason codes
enum class CloseReason : uint32_t {
  Expired = 1,
  Dismissed = 2,
  ClosedByCall = 3,
};

enum class NotificationOrigin : uint8_t {
  External = 0, // org.freedesktop.Notifications
  Internal = 1,
  Portal = 2, // org.freedesktop.impl.portal.Notification
};

enum class NotificationDndPolicy : uint8_t {
  Respect = 0,
  ShowToast = 1,
  Bypass = 2,
};

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using WallClock = std::chrono::system_clock;
using WallTimePoint = WallClock::time_point;

struct NotificationImageData {
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::int32_t rowStride = 0;
  bool hasAlpha = true;
  std::int32_t bitsPerSample = 8;
  std::int32_t channels = 4;
  std::vector<std::uint8_t> data;

  bool operator==(const NotificationImageData&) const = default;
};

// A notification's image: one set of pixels for its banner, the history and whoever draws it. Equal when the pixels are.
class NotificationImage {
public:
  NotificationImage() = default;
  NotificationImage(std::nullopt_t) {}
  NotificationImage(NotificationImageData image)
      : m_image(std::make_shared<const NotificationImageData>(std::move(image))),
        m_hash(std::hash<std::string_view>{}(
            {reinterpret_cast<const char*>(m_image->data.data()), m_image->data.size()}
        )) {}
  NotificationImage(std::optional<NotificationImageData> image) {
    if (image.has_value()) {
      *this = NotificationImage(std::move(*image));
    }
  }

  [[nodiscard]] bool has_value() const noexcept { return m_image != nullptr; }
  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }
  [[nodiscard]] const NotificationImageData& operator*() const noexcept { return *m_image; }
  [[nodiscard]] const NotificationImageData* operator->() const noexcept { return m_image.get(); }
  [[nodiscard]] const std::shared_ptr<const NotificationImageData>& shared() const noexcept { return m_image; }
  // Of the pixels; 0 without an image.
  [[nodiscard]] std::size_t hash() const noexcept { return m_hash; }
  [[nodiscard]] bool operator==(const NotificationImage& other) const {
    return m_image == other.m_image
        || (m_image != nullptr && other.m_image != nullptr && m_hash == other.m_hash && *m_image == *other.m_image);
  }

private:
  std::shared_ptr<const NotificationImageData> m_image;
  std::size_t m_hash = 0;
};

// Who may replace, close, list or invoke a notification. Host processes share one trust domain (same user);
// a sandboxed app is its app id; a caller the bus cannot name is its connection only. Shell (in-process and the
// portal) is never reachable from the fdo D-Bus API.
struct NotificationOwner {
  enum class Kind : std::uint8_t { Shell, Host, App, Connection };
  Kind kind = Kind::Shell;
  std::string id; // App: the app id; Connection: the unique name

  bool operator==(const NotificationOwner&) const = default;
};

// A ringing alarm (the notification portal's category). The shell's own ones stay in front of other banners and show
// over a fullscreen window, as a critical one does, without its danger look.
inline constexpr std::string_view kAlarmCategory = "alarm.ringing";

// The desktop entry of every notification Link shows for a phone; the phone's app is its appName.
inline constexpr std::string_view kLinkDesktopEntry = "org.andromeda.Link";

struct Notification {
  uint32_t id;
  NotificationOrigin origin;
  NotificationDndPolicy dndPolicy = NotificationDndPolicy::Respect;
  bool transient = false;
  // Opt-in for internal notifications that must survive being missed. External notifications are
  // already kept; internal ones are toast-only unless they set this.
  bool persistInHistory = false;
  bool hideContent = false; // the screen was shared when it arrived: the banner shows no summary, body or image
  bool announced = false;   // its Added event went out; one that is held or muted has had none
  std::string appName;
  std::string summary;
  std::string body;
  std::string link; // the address behind linked words, whose tag the body lost; see notification_link.h
  NotificationOwner owner;
  std::string sender; // D-Bus destination of the notification's signals; empty broadcasts
  int32_t timeout;
  Urgency urgency;
  std::vector<std::string> actions; // pairs: [key, label, key, label, ...]
  std::optional<std::string> icon;
  NotificationImage imageData;
  std::optional<std::string> category;
  std::optional<std::string> desktopEntry;
  // What a tap opens: the shell's own target, or the page of another app's x-andromeda-settings-page hint.
  NoticeTarget target = NoticeTarget::Nothing{};
  // The shell's buttons that open something, by action key; saved with the history, unlike buttons that run code.
  std::vector<std::pair<std::string, NoticeTarget>> buttonTargets = {};
  // x-andromeda-resident hint: an ongoing state; after a normal-length banner it rests in the centre island until closed.
  bool resident = false;
  // The "value" hint, 0..1: how far a download or a copy is. Not kept over a restart, its sender is gone then.
  std::optional<float> progress;
  std::optional<std::string> group;   // hint x-andromeda-group "<source>/<app>"; absent = group by app name
  TimePoint receivedTime;              // add/replace time used for duplicate burst suppression
  std::optional<TimePoint> expiryTime; // absent = never expires
  /// Wall-clock receive time (history UI, persistence). Optional for pre-migration / corrupt rows.
  std::optional<WallTimePoint> receivedWallClock;
  /// Wall-clock expiry when timeout-based; mirrors expiryTime where applicable.
  std::optional<WallTimePoint> expiryWallClock;
};

[[nodiscard]] inline bool isShellAlarm(const Notification& notification) {
  return notification.origin == NotificationOrigin::Internal && notification.category == kAlarmCategory;
}

// Action pairs [key, label, ...]; a trailing key without a label is no action.
[[nodiscard]] inline bool hasAction(const Notification& notification, std::string_view key) {
  for (std::size_t i = 0; i + 1 < notification.actions.size(); i += 2) {
    if (notification.actions[i] == key) {
      return true;
    }
  }
  return false;
}

// A tap on it does something: it has a target, or the sender's "default" action.
[[nodiscard]] inline bool opensOnTap(const Notification& notification) {
  return !notification.target.nothing() || hasAction(notification, "default");
}

// The first `max` actions with a label, without "default" (the click on the notification itself).
[[nodiscard]] inline std::vector<std::pair<std::string, std::string>>
namedActions(const Notification& notification, std::size_t max) {
  std::vector<std::pair<std::string, std::string>> out;
  const auto& actions = notification.actions;
  for (std::size_t i = 0; i + 1 < actions.size() && out.size() < max; i += 2) {
    if (actions[i] != "default" && !actions[i + 1].empty()) {
      out.emplace_back(actions[i], actions[i + 1]);
    }
  }
  return out;
}
