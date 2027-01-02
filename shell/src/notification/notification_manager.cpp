#include "notification_manager.h"

#include "core/log.h"
#include "core/shared_worker.h"
#include "i18n/i18n.h"
#include "notification/notification_filter.h"
#include "notification/notification_history_store.h"
#include "notification/notification_image.h"
#include "notification/notification_kind.h"
#include "pipewire/sound_player.h"
#include "render/core/image_decoder.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <mutex>
#include <filesystem>
#include <ranges>
#include <string_view>

namespace {
  constexpr Logger kLog("notification");
  constexpr auto kImplicitDuplicateWindow = std::chrono::seconds(1);
  // A larger image is shrunk on the worker: 512x512 takes about 2 ms, 1920x1080 about 16.
  constexpr std::size_t kMaxImageBytesOnMainThread = 512UL * 512UL * 4UL;
  constexpr std::string_view urgencyStr(Urgency u) noexcept {
    switch (u) {
    case Urgency::Low:
      return "low";
    case Urgency::Normal:
      return "normal";
    case Urgency::Critical:
      return "critical";
    }
    return "unknown";
  }

  constexpr std::string_view kInlineReplyAction = "inline-reply";

  constexpr std::string_view originStr(NotificationOrigin o) noexcept {
    switch (o) {
    case NotificationOrigin::External:
      return "external";
    case NotificationOrigin::Internal:
      return "internal";
    case NotificationOrigin::Portal:
      return "portal";
    }
    return "unknown";
  }

  std::optional<TimePoint> scheduleExpiry(TimePoint now, int32_t timeoutMs) noexcept {
    if (timeoutMs > 0) {
      return now + std::chrono::milliseconds(timeoutMs);
    }
    return std::nullopt; // 0 = persistent (non-positive after normalizeNotifyExpireTimeout)
  }

  std::optional<WallTimePoint> scheduleExpiryWall(WallTimePoint wallNow, int32_t timeoutMs) noexcept {
    if (timeoutMs > 0) {
      return wallNow + std::chrono::milliseconds(timeoutMs);
    }
    return std::nullopt;
  }

  bool hasSameContent(
      const Notification& notification, NotificationOrigin origin, const std::string& appName,
      const std::string& summary, const std::string& body, const std::string& sender, const NoticeTarget& target
  ) {
    return notification.origin == origin
        && notification.appName == appName
        && notification.summary == summary
        && notification.body == body
        && notification.sender == sender
        && notification.target == target;
  }

  // What the tap ("default") or the button `key` opens; Nothing when it opens nothing that is saved.
  NoticeTarget targetOf(const Notification& notification, std::string_view key) {
    if (key == "default") {
      return notification.target;
    }
    const auto it = std::ranges::find(notification.buttonTargets, key, &std::pair<std::string, NoticeTarget>::first);
    return it != notification.buttonTargets.end() ? it->second : NoticeTarget(NoticeTarget::Nothing{});
  }

  bool shouldTrackHistory(NotificationOrigin origin, Urgency /*urgency*/, bool transient, bool persistInHistory) noexcept {
    // Low urgency is kept (user, 2026-11-07: downloads, updates and some chat apps send low); transient stays out.
    return (origin != NotificationOrigin::Internal || persistInHistory) && !transient;
  }

  bool shouldSaveNotificationToHistory(
      const std::vector<NotificationFilter>& filters, const Notification& notification
  ) {
    if (!shouldTrackHistory(
            notification.origin, notification.urgency, notification.transient, notification.persistInHistory
        )) {
      return false;
    }
    const auto resolved = resolveNotificationFilter(
        filters,
        NotificationFilterFields{
            .appName = notification.appName,
            .category = notification.category.has_value() ? std::optional<std::string_view>{*notification.category}
                                                          : std::nullopt,
            .desktopEntry = notification.desktopEntry.has_value()
                ? std::optional<std::string_view>{*notification.desktopEntry}
                : std::nullopt,
            .summary = notification.summary,
            .body = notification.body,
        }
    );
    return resolved.saveHistory;
  }

  bool shouldRetainHistoryEntry(const NotificationHistoryEntry& entry) noexcept {
    return shouldTrackHistory(
        entry.notification.origin, entry.notification.urgency, entry.notification.transient,
        entry.notification.persistInHistory
    );
  }

  bool notificationHasInvokableActions(const Notification& notification) {
    for (std::size_t i = 0; i + 1 < notification.actions.size(); i += 2) {
      if (!notification.actions[i].empty()) {
        return true;
      }
    }
    return false;
  }

} // namespace

void NotificationManager::rebuildHistoryIndex() {
  m_historyIndex.clear();
  for (size_t i = 0; i < m_history.size(); ++i) {
    m_historyIndex[m_history[i].notification.id] = i;
  }
}

void NotificationManager::cleanupOldHistoryEntries() {
  if (m_historyRetentionHours <= 0 || m_history.empty()) {
    return;
  }

  const auto retention = std::chrono::hours(m_historyRetentionHours);
  const auto cutoff = WallClock::now() - retention;

  const auto isExpired = [&](const NotificationHistoryEntry& entry) {
    return !entry.active
        && entry.notification.receivedWallClock.has_value()
        && *entry.notification.receivedWallClock <= cutoff;
  };

  // Check first: moving into `kept` then bailing on same size leaves emptied husks in m_history.
  if (std::ranges::none_of(m_history, isExpired)) {
    return;
  }

  const bool hadUnreadBefore = computeHasUnreadNotificationHistory();
  std::deque<NotificationHistoryEntry> kept;
  for (auto& entry : m_history) {
    if (isExpired(entry)) {
      emitPendingDBusClose(entry.notification.id, CloseReason::Expired);
    } else {
      kept.push_back(std::move(entry));
    }
  }

  m_history = std::move(kept);
  ++m_changeVersion;
  rebuildHistoryIndex();
  schedulePersistHistory();
  notifyUnreadStateChangedIfNeeded(hadUnreadBefore);
}

void NotificationManager::upsertHistory(const Notification& notification) {
  bool seen = false;
  if (const auto it = m_historyIndex.find(notification.id); it != m_historyIndex.end()) {
    seen = m_history[it->second].seen;
    m_history.erase(m_history.begin() + static_cast<std::ptrdiff_t>(it->second));
  }

  m_history.push_back(
      NotificationHistoryEntry{
          .notification = notification,
          .seen = seen,
          .closeReason = std::nullopt,
          .eventSerial = ++m_changeVersion,
      }
  );

  while (m_history.size() > kNotificationHistoryMaxEntries) {
    const NotificationHistoryEntry evicted = m_history.front();
    emitPendingDBusClose(evicted.notification.id, evicted.closeReason.value_or(CloseReason::Expired));
    m_history.pop_front();
  }

  rebuildHistoryIndex();
  schedulePersistHistory();
}

void NotificationManager::markHistoryClosed(uint32_t id, CloseReason reason) {
  // Closing keeps the entry where it was received; only add/replace moves an entry to the newest slot.
  const auto it = m_historyIndex.find(id);
  if (it == m_historyIndex.end()) {
    return;
  }

  NotificationHistoryEntry& entry = m_history[it->second];
  entry.active = false;
  // The sender withdrew it (e.g. the message was read in the app), so it no longer needs attention.
  if (reason == CloseReason::ClosedByCall) {
    entry.seen = true;
  }
  entry.closeReason = reason;
  entry.eventSerial = ++m_changeVersion;
  schedulePersistHistory();
}

bool NotificationManager::updateBody(uint32_t id, std::string body) {
  const auto it = m_idToIndex.find(id);
  if (it == m_idToIndex.end()) {
    return false;
  }
  Notification& n = m_notifications[it->second];
  if (n.body == body) {
    return true;
  }
  n.body = std::move(body);

  if (const auto entry = m_historyIndex.find(id); entry != m_historyIndex.end()) {
    // Patched in place rather than through upsertHistory, which reorders. The serial still moves so
    // the control center picks the new text up; `seen` deliberately does not, because a body that
    // rewrites itself is not a new notification the user has yet to read.
    m_history[entry->second].notification.body = n.body;
    m_history[entry->second].eventSerial = ++m_changeVersion;
    schedulePersistHistory();
  } else {
    ++m_changeVersion;
  }

  for (auto& [token, cb] : m_eventCallbacks) {
    cb(n, NotificationEvent::Updated);
  }
  return true;
}

void NotificationManager::attachImageLater(uint32_t id, std::vector<std::uint8_t> encoded) {
  makeImageLater(id, [encoded = std::move(encoded)]() -> NotificationImage {
    auto decoded = decodeRasterImage(encoded.data(), encoded.size());
    if (!decoded) {
      return {};
    }
    NotificationImageData out;
    out.width = decoded->width;
    out.height = decoded->height;
    out.rowStride = decoded->width * 4;
    out.data = std::move(decoded->pixels);
    return fittedNotificationImage(std::move(out));
  });
}

void NotificationManager::makeImageLater(uint32_t id, std::function<NotificationImage()> make) {
  const std::uint64_t ticket = ++m_nextImageDecodeId;
  m_imageDecodeIds[id] = ticket;
  SharedWorker::instance().post<NotificationImage>(
      m_alive, std::move(make),
      [this, id, ticket](NotificationImage image) {
        const auto it = m_imageDecodeIds.find(id);
        if (it == m_imageDecodeIds.end() || it->second != ticket) {
          return;
        }
        m_imageDecodeIds.erase(it);
        if (image.has_value()) {
          attachImage(id, sharedImage(std::move(image)));
        }
      }
  );
}

NotificationImage NotificationManager::sharedImage(NotificationImage image) const {
  if (!image.has_value()) {
    return image;
  }
  for (const NotificationHistoryEntry& entry : m_history | std::views::reverse) {
    if (entry.notification.imageData == image) {
      return entry.notification.imageData;
    }
  }
  return image;
}

void NotificationManager::attachImage(uint32_t id, const NotificationImage& image) {
  const auto live = m_idToIndex.find(id);
  const auto entry = m_historyIndex.find(id);
  if (live == m_idToIndex.end() && entry == m_historyIndex.end()) {
    return;
  }
  if ((live == m_idToIndex.end() || m_notifications[live->second].imageData == image)
      && (entry == m_historyIndex.end() || m_history[entry->second].notification.imageData == image)) {
    return;
  }
  if (entry != m_historyIndex.end()) {
    m_history[entry->second].notification.imageData = image;
    m_history[entry->second].eventSerial = ++m_changeVersion;
    schedulePersistHistory();
  } else {
    ++m_changeVersion;
  }
  if (live != m_idToIndex.end()) {
    Notification& n = m_notifications[live->second];
    n.imageData = image;
    for (auto& [token, cb] : m_eventCallbacks) {
      cb(n, NotificationEvent::Updated);
    }
  }
}

int NotificationManager::addEventCallback(EventCallback callback) {
  int token = m_nextCallbackToken++;
  m_eventCallbacks.emplace_back(token, std::move(callback));
  return token;
}

void NotificationManager::removeEventCallback(int token) {
  std::erase_if(m_eventCallbacks, [token](const auto& pair) { return pair.first == token; });
}

std::size_t NotificationManager::unreadNotificationCount() const noexcept {
  return static_cast<std::size_t>(std::ranges::count_if(m_history, [](const NotificationHistoryEntry& entry) { return !entry.seen; }));
}

bool NotificationManager::computeHasUnreadNotificationHistory() const noexcept {
  return std::ranges::any_of(m_history, [](const NotificationHistoryEntry& entry) { return !entry.seen; });
}

void NotificationManager::setScreenShared(bool shared) {
  if (std::exchange(m_screenShared, shared) != shared) {
    m_screenSharedChanged.emit();
  }
}

int NotificationManager::addUnreadCountCallback(std::function<void()> callback) {
  const int token = m_nextCallbackToken++;
  m_unreadCountCallbacks.emplace_back(token, std::move(callback));
  return token;
}

void NotificationManager::removeUnreadCountCallback(int token) {
  std::erase_if(m_unreadCountCallbacks, [token](const auto& entry) { return entry.first == token; });
}

void NotificationManager::notifyUnreadStateChangedIfNeeded(bool previousUnreadState) {
  if (const std::size_t count = unreadNotificationCount(); count != m_lastUnreadCount) {
    m_lastUnreadCount = count;
    const auto callbacks = m_unreadCountCallbacks;
    for (const auto& entry : callbacks) {
      entry.second();
    }
  }
  if (m_stateCallback == nullptr) {
    return;
  }
  if (computeHasUnreadNotificationHistory() != previousUnreadState) {
    m_stateCallback();
  }
}

uint32_t NotificationManager::addOrReplace(NotificationRequest request) {
  const NotificationOrigin origin = request.protocol == NotificationProtocol::Portal ? NotificationOrigin::Portal
                                                                                     : NotificationOrigin::External;
  NoticeTarget target = request.settingsPage.has_value()
      ? NoticeTarget(NoticeTarget::SettingsPage{*request.settingsPage})
      : NoticeTarget(NoticeTarget::Nothing{});
  return store(std::move(request), Source{.origin = origin, .target = std::move(target), .opens = {}, .runs = {}});
}

uint32_t NotificationManager::addInternal(ShellNotice notice) {
  Source source{
      .origin = NotificationOrigin::Internal,
      .target = std::move(notice.target),
      .opens = {},
      .runs = {},
      .persistInHistory = notice.persistInHistory,
  };
  std::vector<std::string> actions;
  actions.reserve(notice.buttons.size() * 2);
  for (NoticeButton& button : notice.buttons) {
    actions.push_back(button.key);
    actions.push_back(std::move(button.label));
    if (auto* opens = std::get_if<NoticeTarget>(&button.does)) {
      source.opens.emplace_back(std::move(button.key), std::move(*opens));
    } else {
      source.runs.emplace_back(std::move(button.key), std::move(std::get<NoticeCode>(button.does)));
    }
  }
  return store(
      NotificationRequest{
          .replacesId = notice.replacesId,
          .appName = std::move(notice.appName),
          .summary = std::move(notice.summary),
          .body = std::move(notice.body),
          .urgency = notice.urgency,
          .timeout = notice.timeout,
          .dndPolicy = notice.dndPolicy,
          .transient = notice.transient,
          .suppressSound = notice.suppressSound,
          .actions = std::move(actions),
          .icon = std::move(notice.icon),
          .imageData = std::move(notice.imageData),
          .category = std::move(notice.category),
          .desktopEntry = std::move(notice.desktopEntry),
      },
      std::move(source)
  );
}

ShellNotice savedFileNotice(std::string summary, std::string body, const std::string& file) {
  return ShellNotice{
      .appName = kShellNotificationAppName,
      .summary = std::move(summary),
      .body = std::move(body),
      .target = NoticeTarget::File{file},
      .buttons = {{"reveal", i18n::tr("notifications.actions.show-in-folder"), NoticeTarget(NoticeTarget::InFolder{{file}})}},
      .persistInHistory = true,
  };
}

void NotificationManager::setCodes(uint32_t id, std::vector<std::pair<std::string, NoticeCode>> codes) {
  if (codes.empty()) {
    m_codes.erase(id);
  } else {
    m_codes.insert_or_assign(id, std::move(codes));
  }
}

uint32_t NotificationManager::store(NotificationRequest request, Source source) {
  std::optional<NotificationImageData> large;
  if (request.imageData.has_value() && request.imageData->data.size() > kMaxImageBytesOnMainThread) {
    large = std::exchange(request.imageData, std::nullopt);
    source.imageFollows = true;
  }
  const uint32_t id = storeWithImage(std::move(request), std::move(source));
  if (large.has_value()) {
    makeImageLater(id, [image = std::move(*large)]() mutable -> NotificationImage {
      return fittedNotificationImage(std::move(image));
    });
  }
  return id;
}

uint32_t NotificationManager::storeWithImage(NotificationRequest request, Source source) {
  const uint32_t replacesId = request.replacesId;
  auto& appName = request.appName;
  auto& summary = request.summary;
  auto& body = request.body;
  auto& owner = request.owner;
  auto& sender = request.sender;
  const Urgency urgency = request.urgency;
  // A call rings or runs until its app says otherwise, also where the app gave its notice no time of its own.
  const bool isCall = request.category == "call.incoming" || request.category == "call.ongoing";
  int32_t timeout = isCall && request.timeout == kDefaultNotificationTimeout ? 0 : request.timeout;
  const NotificationOrigin origin = source.origin;
  NotificationDndPolicy dndPolicy = request.dndPolicy;
  bool transient = request.transient;
  bool persistInHistory = source.persistInHistory;
  auto& actions = request.actions;
  auto& icon = request.icon;
  NotificationImage imageData;
  if (request.imageData.has_value()) {
    imageData = sharedImage(fittedNotificationImage(std::move(*request.imageData)));
  }
  auto& category = request.category;
  auto& desktopEntry = request.desktopEntry;
  auto& group = request.group;
  const auto& forcedId = request.forcedId;

  if (actions.size() > kMaxNotificationActions * 2) {
    kLog.warn(
        "notification from \"{}\" supplied {} action pairs, truncating to {}", appName, actions.size() / 2,
        kMaxNotificationActions
    );
    actions.resize(kMaxNotificationActions * 2);
  }

  const auto now = Clock::now();
  const auto wallNow = WallClock::now();

  // Never log summary/body — they may contain sensitive user content (e.g. message previews).
  auto logNotification = [](const Notification& n, std::string_view action) {
    kLog.debug(
        "notification {} #{} origin={} from=\"{}\" urgency={} timeout={}ms", action, n.id, originStr(n.origin),
        n.appName, urgencyStr(n.urgency), n.timeout
    );
  };

  // Link asks for no sound when the phone made none. From any other app the hint only means it plays its own.
  const bool silent = request.suppressSound && desktopEntry == kLinkDesktopEntry;
  ExternalNotificationDispatch dispatch = evaluateExternalDispatch(
      origin, urgency, appName, category, desktopEntry, summary, body, actions, silent, request.resident, transient,
      persistInHistory
  );
  if (dispatch.showToast && replacesId == 0
      && m_oneAlert.told(OneAlert::side(desktopEntry.value_or("")), appName, summary, std::time(nullptr))) {
    dispatch.showToast = false;
    dispatch.playSound = false;
    dispatch.fullySuppress = !dispatch.saveHistory;
  }
  if (dispatch.bypassDnd) {
    dndPolicy = NotificationDndPolicy::Bypass;
  }
  // The Focus decides before Do Not Disturb (docs/focus.md §3): Show breaks through, Hold keeps history only. A rule
  // or caller that bypasses DND also bypasses the Focus.
  bool held = false;
  bool hideContent = m_screenShared;
  if (const focus::Focus* active = m_focus.current(std::time(nullptr)); active != nullptr) {
    const bool portal = origin == NotificationOrigin::Portal;
    const focus::Incoming incoming{
        .app = focus::identity(desktopEntry.value_or(""), "", "", appName),
        .critical = urgency == Urgency::Critical,
        .portalPriority = request.portalPriority,
        .portalCategory = portal ? category.value_or("") : "",
    };
    const focus::Decision decision = focus::decide(active, incoming, m_screenShared);
    hideContent = decision.hideContent;
    if (decision.verdict == focus::Verdict::Show) {
      dndPolicy = NotificationDndPolicy::Bypass;
    } else if (decision.verdict == focus::Verdict::Hold && dndPolicy != NotificationDndPolicy::Bypass) {
      held = true;
    }
  }

  if (dispatch.overrideDuration.has_value()) {
    timeout = normalizeNotifyExpireTimeout(*dispatch.overrideDuration, urgency);
  }

  // A matching filter with allow_permanent = false expires otherwise-permanent (timeout 0) notifications.
  if (timeout == 0 && dispatch.disallowPermanent) {
    timeout = kDefaultNotificationTimeout;
  }

  // Another owner's id is not replaced: the request becomes a new notification.
  if (replacesId != 0 && isOwnedBy(replacesId, owner)) {
    if (m_suppressedIds.contains(replacesId)) {
      if (dispatch.fullySuppress) {
        kLog.debug("notification suppressed #{} from=\"{}\" urgency={}", replacesId, appName, urgencyStr(urgency));
        return replacesId;
      }
      m_suppressedIds.erase(replacesId);
    }

    if (const auto it = m_idToIndex.find(replacesId); it != m_idToIndex.end()) {
      auto& n = m_notifications[it->second];

      if (source.imageFollows) {
        imageData = n.imageData; // the last picture stays until the new one is ready
      }
      const bool movedApp = n.appName != appName || n.desktopEntry != desktopEntry;
      // Check if anything changed to avoid duplicate events
      const bool changed =
          (n.appName != appName
           || n.summary != summary
           || n.body != body
           || n.link != request.link
           || n.sender != sender
           || n.timeout != timeout
           || n.urgency != urgency
           || n.origin != origin
           || n.transient != transient
           || n.dndPolicy != dndPolicy
           || n.actions != actions
           || n.icon != icon
           || n.imageData != imageData
           || n.category != category
           || n.desktopEntry != desktopEntry
           || n.group != group
           || n.resident != request.resident
           || n.progress != request.progress
           || n.target != source.target
           || n.buttonTargets != source.opens);

      // The next step of a task whose entry was cleared does not bring it back; new words do.
      const bool clearedTask = request.progress.has_value()
          && !m_historyIndex.contains(n.id)
          && shouldSaveNotificationToHistory(m_filters, n);

      n.origin = origin;
      n.transient = transient;
      n.persistInHistory = persistInHistory;
      n.hideContent = hideContent;
      n.appName = std::move(appName);
      n.dndPolicy = dndPolicy;
      n.summary = std::move(summary);
      n.body = std::move(body);
      n.link = std::move(request.link);
      if (!sender.empty()) {
        n.sender = std::move(sender);
      }
      n.timeout = timeout;
      n.urgency = urgency;
      n.actions = std::move(actions);
      n.icon = std::move(icon);
      n.imageData = std::move(imageData);
      m_imageDecodeIds.erase(n.id);
      n.category = std::move(category);
      n.desktopEntry = std::move(desktopEntry);
      n.group = std::move(group);
      n.target = std::move(source.target);
      n.buttonTargets = std::move(source.opens);
      setCodes(n.id, std::move(source.runs));
      n.resident = request.resident;
      n.progress = request.progress;
      n.receivedTime = now;
      n.receivedWallClock = wallNow;
      if (m_popupClaims.contains(n.id)) {
        n.expiryTime.reset();
        n.expiryWallClock.reset();
      } else {
        n.expiryTime = scheduleExpiry(now, timeout);
        n.expiryWallClock = scheduleExpiryWall(wallNow, timeout);
      }

      logNotification(n, "updated");
      if (dispatch.saveHistory && !clearedTask) {
        const bool hadUnreadBefore = computeHasUnreadNotificationHistory();
        upsertHistory(n);
        notifyUnreadStateChangedIfNeeded(hadUnreadBefore);
      } else {
        removeHistoryEntry(n.id);
      }

      // Held or muted until now (a battery warning that turns critical): to the banner it is a new notification.
      if (!n.announced && dispatch.showToast && !held) {
        announce(n, dispatch.playSound && !request.suppressSound);
      } else if (changed) {
        for (auto& [token, cb] : m_eventCallbacks) {
          cb(n, NotificationEvent::Updated);
        }
      }

      const uint32_t id = n.id;
      if (movedApp) {
        closeOverLimit(AppMutes::identity(n.desktopEntry.value_or(""), n.appName));
      }
      return id;
    }
  }

  if (dispatch.fullySuppress) {
    // The request took the place of an expired one that waits for its close: its sender hears of that close now.
    if (m_pendingDBusClose.contains(replacesId) && isOwnedBy(replacesId, owner)) {
      (void)close(replacesId, CloseReason::ClosedByCall);
    }
    return suppressExternal(appName, urgency, std::move(owner));
  }

  // A closed id is not used again: the request gets a new one and takes the closed entry's place, so a chat whose
  // banner timed out stays one card.
  if (const auto it = m_historyIndex.find(replacesId); replacesId != 0
      && it != m_historyIndex.end()
      && !m_idToIndex.contains(replacesId)
      && m_history[it->second].notification.owner == owner) {
    removeHistoryEntry(replacesId, CloseReason::ClosedByCall);
  }

  // Suppress immediate duplicate bursts. Later same-content notifications should still be visible. Portal
  // notifications carry their own key: two keys never share an id. One of the shell with buttons (an alarm, a timer)
  // answers for its own thing.
  const bool ownId =
      origin == NotificationOrigin::Portal || (origin == NotificationOrigin::Internal && !actions.empty());
  for (const auto& existing : std::views::reverse(m_notifications)) {
    if (!ownId
        && hasSameContent(existing, origin, appName, summary, body, sender, source.target)
        && now - existing.receivedTime < kImplicitDuplicateWindow) {
      logNotification(existing, "duplicate ignored");
      return existing.id;
    }
  }

  const uint32_t id = forcedId.has_value() ? *forcedId : m_nextId++;
  if (forcedId.has_value() && *forcedId >= m_nextId) {
    m_nextId = *forcedId + 1;
  }
  m_notifications.push_back(
      Notification{
          .id = id,
          .origin = origin,
          .dndPolicy = dndPolicy,
          .transient = transient,
          .persistInHistory = persistInHistory,
          .hideContent = hideContent,
          .appName = std::move(appName),
          .summary = std::move(summary),
          .body = std::move(body),
          .link = std::move(request.link),
          .owner = std::move(owner),
          .sender = std::move(sender),
          .timeout = timeout,
          .urgency = urgency,
          .actions = std::move(actions),
          .icon = std::move(icon),
          .imageData = std::move(imageData),
          .category = std::move(category),
          .desktopEntry = std::move(desktopEntry),
          .target = std::move(source.target),
          .buttonTargets = std::move(source.opens),
          .resident = request.resident,
          .progress = request.progress,
          .group = std::move(group),
          .receivedTime = now,
          .expiryTime = scheduleExpiry(now, timeout),
          .receivedWallClock = wallNow,
          .expiryWallClock = scheduleExpiryWall(wallNow, timeout),
      }
  );
  m_idToIndex.emplace(id, m_notifications.size() - 1);
  setCodes(id, std::move(source.runs));

  auto& n = m_notifications.back();
  logNotification(n, held ? "held" : "added");
  if (held) {
    ++m_held[n.appName];
  }
  if (dispatch.saveHistory) {
    const bool hadUnreadBefore = computeHasUnreadNotificationHistory();
    upsertHistory(n);
    notifyUnreadStateChangedIfNeeded(hadUnreadBefore);
  }

  if (dispatch.showToast && !held) {
    announce(n, dispatch.playSound && !request.suppressSound);
  } else {
    for (auto& [token, cb] : m_eventCallbacks) {
      cb(n, NotificationEvent::Listed);
    }
  }

  closeOverLimit(AppMutes::identity(n.desktopEntry.value_or(""), n.appName));
  return id;
}

void NotificationManager::closeOverLimit(const std::string& app) {
  std::size_t live = 0;
  const Notification* victim = nullptr;
  const auto rank = [](const Notification& n) { return std::pair(n.urgency == Urgency::Critical, n.receivedTime); };
  for (const Notification& n : m_notifications) {
    if (AppMutes::identity(n.desktopEntry.value_or(""), n.appName) != app) {
      continue;
    }
    ++live;
    const bool kept = n.origin == NotificationOrigin::Internal && !n.actions.empty();
    if (!kept && (victim == nullptr || rank(n) < rank(*victim))) {
      victim = &n;
    }
  }
  if (live > kMaxLiveNotificationsPerApp && victim != nullptr) {
    (void)close(victim->id, CloseReason::Expired);
  }
}

void NotificationManager::announce(Notification& notification, bool sound) {
  notification.announced = true;
  for (auto& [token, cb] : m_eventCallbacks) {
    cb(notification, NotificationEvent::Added);
  }
  if (sound && m_soundPlayer != nullptr) {
    m_soundPlayer->play(SoundPlayer::kEventNotification);
  }
}

uint32_t NotificationManager::adoptExternal(uint32_t id, NotificationRequest request) {
  request.protocol = NotificationProtocol::Freedesktop;

  if (id == 0) {
    request.replacesId = 0;
    request.forcedId = std::nullopt;
    return addOrReplace(std::move(request));
  }

  if (m_idToIndex.contains(id)) {
    request.replacesId = id;
    request.forcedId = std::nullopt;
    return addOrReplace(std::move(request));
  }

  if (id >= m_nextId) {
    m_nextId = id + 1;
  }

  request.replacesId = 0;
  request.forcedId = id;
  return addOrReplace(std::move(request));
}

void NotificationManager::setActionInvokeCallback(ActionInvokeCallback callback) {
  m_actionInvokeCallback = std::move(callback);
}

void NotificationManager::setCloseCallback(CloseCallback callback) { m_closeCallback = std::move(callback); }

void NotificationManager::addCloseObserver(CloseCallback callback) { m_closeObservers.push_back(std::move(callback)); }

void NotificationManager::setReplyCallback(ReplyCallback callback) { m_replyCallback = std::move(callback); }

bool NotificationManager::hasPendingDBusClose(uint32_t id) const noexcept { return m_pendingDBusClose.contains(id); }

bool NotificationManager::isOwnedBy(uint32_t id, const NotificationOwner& owner) const {
  if (const auto it = m_suppressedIds.find(id); it != m_suppressedIds.end()) {
    return it->second == owner;
  }
  if (const auto it = m_idToIndex.find(id); it != m_idToIndex.end()) {
    return m_notifications[it->second].owner == owner;
  }
  const auto it = m_pendingDBusClose.find(id);
  return it != m_pendingDBusClose.end() && it->second.owner == owner;
}

bool NotificationManager::invokeAction(uint32_t id, const std::string& actionKey, bool closeAfterInvoke) {
  return invokeAction(id, actionKey, {}, closeAfterInvoke);
}

const Notification* NotificationManager::findNotification(uint32_t id) const {
  if (const auto it = m_idToIndex.find(id); it != m_idToIndex.end()) {
    return &m_notifications[it->second];
  }
  if (const auto histIt = m_historyIndex.find(id); histIt != m_historyIndex.end()) {
    return &m_history[histIt->second].notification;
  }
  return nullptr;
}

const Notification* NotificationManager::findInvokable(uint32_t id) const {
  if (const auto it = m_idToIndex.find(id); it != m_idToIndex.end()) {
    return &m_notifications[it->second];
  }
  if (const auto histIt = m_historyIndex.find(id); histIt != m_historyIndex.end() && hasPendingDBusClose(id)) {
    return &m_history[histIt->second].notification;
  }
  return nullptr;
}

void NotificationManager::dismissAfterInvoke(uint32_t id) {
  if (m_idToIndex.contains(id)) {
    (void)close(id, CloseReason::Dismissed);
  } else if (const auto histIt = m_historyIndex.find(id); histIt != m_historyIndex.end()) {
    emitPendingDBusClose(id, CloseReason::Dismissed);
    Notification& n = m_history[histIt->second].notification;
    // The sender's buttons end with the close; the ones that open something saved stay.
    std::vector<std::string> saved;
    for (std::size_t i = 0; i + 1 < n.actions.size(); i += 2) {
      if (n.actions[i] != "default" && !targetOf(n, n.actions[i]).nothing()) {
        saved.push_back(n.actions[i]);
        saved.push_back(n.actions[i + 1]);
      }
    }
    n.actions = std::move(saved);
    m_history[histIt->second].active = false;
    ++m_changeVersion;
    schedulePersistHistory();
  }
}

bool NotificationManager::canInvoke(uint32_t id, std::string_view key) const {
  const Notification* notification = findNotification(id);
  return notification != nullptr && (findInvokable(id) != nullptr || !targetOf(*notification, key).nothing());
}

bool NotificationManager::invokeAction(
    uint32_t id, const std::string& actionKey, const std::string& activationToken, bool closeAfterInvoke
) {
  // Inline replies are delivered via invokeInlineReply() and the NotificationReplied signal.
  if (actionKey.empty() || actionKey == kInlineReplyAction) {
    return false;
  }

  const Notification* notification = findNotification(id);
  if (notification == nullptr) {
    return false;
  }
  const bool live = findInvokable(id) != nullptr;
  const bool userInput = !activationToken.empty();
  const NoticeTarget target = targetOf(*notification, actionKey);

  // The shell's own messages have no D-Bus owner: their buttons run their code or open their target.
  if (notification->origin == NotificationOrigin::Internal) {
    NoticeCode code;
    if (const auto codes = m_codes.find(id); live && codes != m_codes.end()) {
      const auto it = std::ranges::find(codes->second, actionKey, &std::pair<std::string, NoticeCode>::first);
      if (it != codes->second.end()) {
        code = it->second; // a copy: the code may replace or close its own message
      }
    }
    if (code) {
      code(id, activationToken);
    } else if (!target.nothing() && m_targetOpener) {
      m_targetOpener(target, activationToken, userInput);
    } else {
      return false;
    }
  } else {
    const bool send = live && hasAction(*notification, actionKey);
    const bool opens = actionKey == "default" && !target.nothing() && m_targetOpener;
    if (!send && !opens) {
      return false;
    }
    const bool portal = notification->origin == NotificationOrigin::Portal;
    const std::string sender = notification->sender;
    if (opens) {
      // The click's token goes to the sender; the opener mints its own.
      m_targetOpener(target, send ? std::string() : activationToken, userInput);
    }
    if (send) {
      const ActionInvokeCallback& callback = portal ? m_portalActionCallback : m_actionInvokeCallback;
      if (callback) {
        callback(id, actionKey, activationToken, sender);
      }
    }
  }

  if (closeAfterInvoke) {
    dismissAfterInvoke(id);
  }
  return true;
}

bool NotificationManager::invokeInlineReply(uint32_t id, const std::string& replyText, bool closeAfterInvoke) {
  return invokeInlineReply(id, replyText, {}, closeAfterInvoke);
}

bool NotificationManager::invokeInlineReply(
    uint32_t id, const std::string& replyText, const std::string& activationToken, bool closeAfterInvoke
) {
  if (StringUtils::isBlank(replyText)) {
    return false;
  }

  const Notification* notification = findInvokable(id);
  if (notification == nullptr || !hasAction(*notification, kInlineReplyAction)) {
    return false;
  }

  if (notification->origin == NotificationOrigin::External && m_replyCallback) {
    m_replyCallback(id, replyText, activationToken, notification->sender);
  } else if (notification->origin == NotificationOrigin::Portal && m_portalReplyCallback) {
    m_portalReplyCallback(id, replyText, activationToken, notification->sender);
  }

  if (closeAfterInvoke) {
    dismissAfterInvoke(id);
  }
  return true;
}

void NotificationManager::emitPendingDBusClose(uint32_t id, CloseReason reason) {
  const auto it = m_pendingDBusClose.find(id);
  if (it == m_pendingDBusClose.end()) {
    return;
  }
  const std::string sender = std::move(it->second.sender);
  m_pendingDBusClose.erase(it);
  m_codes.erase(id);
  if (m_closeCallback) {
    m_closeCallback(id, reason, sender);
  }
  for (const CloseCallback& observer : m_closeObservers) {
    observer(id, reason, sender);
  }
}

bool NotificationManager::close(uint32_t id, CloseReason reason) {
  m_popupClaims.erase(id);
  if (m_suppressedIds.erase(id) > 0) {
    kLog.debug(
        "notification closed #{} reason={}", id,
        (reason == CloseReason::Expired)         ? "expired"
            : (reason == CloseReason::Dismissed) ? "dismissed"
                                                 : "closed"
    );
    return true;
  }

  const auto it = m_idToIndex.find(id);
  if (it == m_idToIndex.end()) {
    if (m_pendingDBusClose.contains(id)) {
      emitPendingDBusClose(id, reason);
      if (reason == CloseReason::Dismissed && !m_keepDismissedInHistory) {
        removeHistoryEntry(id);
      } else {
        const bool hadUnreadBefore = computeHasUnreadNotificationHistory();
        markHistoryClosed(id, reason);
        notifyUnreadStateChangedIfNeeded(hadUnreadBefore);
      }
      return true;
    }
    return false;
  }

  const size_t index = it->second;
  const Notification closed = m_notifications[index];
  const bool hadUnreadBefore = computeHasUnreadNotificationHistory();
  const bool saveHistory = shouldSaveNotificationToHistory(m_filters, closed);
  const bool removeDismissedHistory = reason == CloseReason::Dismissed && !m_keepDismissedInHistory;
  const bool historyHandledUnreadChange = saveHistory && removeDismissedHistory && m_historyIndex.contains(id);
  const char* reasonStr = (reason == CloseReason::Expired) ? "expired"
      : (reason == CloseReason::Dismissed)                 ? "dismissed"
                                                           : "closed";
  kLog.debug("notification {} #{}", reasonStr, id);
  if (saveHistory) {
    // One whose entry was cleared while it was live stays out of the history.
    if (removeDismissedHistory) {
      removeHistoryEntry(id, reason);
    } else {
      markHistoryClosed(id, reason);
    }
  }

  m_notifications.erase(m_notifications.begin() + static_cast<std::ptrdiff_t>(index));
  m_idToIndex.erase(it);

  for (size_t i = index; i < m_notifications.size(); ++i) {
    m_idToIndex[m_notifications[i].id] = i;
  }

  for (auto& [token, cb] : m_eventCallbacks) {
    cb(closed, NotificationEvent::Closed);
  }

  // Only the history entry can still invoke an action; with none, nothing would send a deferred signal.
  const bool deferDBusClose =
      reason == CloseReason::Expired && notificationHasInvokableActions(closed) && m_historyIndex.contains(id);
  if (deferDBusClose) {
    m_pendingDBusClose.emplace(id, PendingClose{.owner = closed.owner, .sender = closed.sender});
  } else {
    m_codes.erase(id);
    if (m_closeCallback) {
      m_closeCallback(id, reason, closed.sender);
    }
    for (const CloseCallback& observer : m_closeObservers) {
      observer(id, reason, closed.sender);
    }
  }

  if (!historyHandledUnreadChange) {
    notifyUnreadStateChangedIfNeeded(hadUnreadBefore);
  }

  return true;
}

std::vector<AppCall> NotificationManager::calls() const {
  std::vector<AppCall> out;
  for (const Notification& n : m_notifications | std::views::reverse) {
    const bool quiet = !n.announced || (doNotDisturb() && n.dndPolicy == NotificationDndPolicy::Respect);
    if (auto call = appCall(n); call.has_value() && !(call->ringing && quiet)) {
      out.push_back(std::move(*call));
    }
  }
  return out;
}

const std::deque<Notification>& NotificationManager::all() const noexcept { return m_notifications; }

const std::deque<NotificationHistoryEntry>& NotificationManager::history() const noexcept { return m_history; }

const NotificationHistoryEntry* NotificationManager::findHistoryEntry(uint32_t id) const noexcept {
  const auto it = m_historyIndex.find(id);
  return it != m_historyIndex.end() && it->second < m_history.size() ? &m_history[it->second] : nullptr;
}

std::uint64_t NotificationManager::changeSerial() const noexcept { return m_changeVersion; }

void NotificationManager::removeHistoryEntry(uint32_t id, std::optional<CloseReason> dbusCloseReason) {
  const auto it = m_historyIndex.find(id);
  if (it == m_historyIndex.end()) {
    return;
  }

  const bool hadUnreadBefore = computeHasUnreadNotificationHistory();
  const CloseReason reason =
      dbusCloseReason.value_or(m_history[it->second].closeReason.value_or(CloseReason::Dismissed));
  emitPendingDBusClose(id, reason);
  m_history.erase(m_history.begin() + static_cast<std::ptrdiff_t>(it->second));
  ++m_changeVersion;
  rebuildHistoryIndex();
  schedulePersistHistory();
  notifyUnreadStateChangedIfNeeded(hadUnreadBefore);
}

void NotificationManager::clearHistory() {
  m_historyCleared = true;
  if (m_history.empty()) {
    return;
  }

  for (const auto& entry : m_history) {
    emitPendingDBusClose(entry.notification.id, entry.closeReason.value_or(CloseReason::Expired));
  }

  m_history.clear();
  m_historyIndex.clear();
  ++m_changeVersion;
  markNotificationHistorySeen();
  schedulePersistHistory();
}

std::vector<uint32_t> NotificationManager::expiredIds() const {
  const auto now = Clock::now();
  std::vector<uint32_t> ids;
  for (const auto& n : m_notifications) {
    if (n.expiryTime && now >= *n.expiryTime) {
      ids.push_back(n.id);
    }
  }
  return ids;
}

int NotificationManager::nextExpiryTimeoutMs() const {
  int expiryMs = -1;
  const auto now = Clock::now();
  for (const auto& n : m_notifications) {
    if (n.expiryTime) {
      const auto ms = std::chrono::ceil<std::chrono::milliseconds>(*n.expiryTime - now).count();
      const int clamped = static_cast<int>(std::max<long long>(0, ms));
      if (expiryMs < 0 || clamped < expiryMs) {
        expiryMs = clamped;
      }
    }
  }
  return expiryMs;
}

void NotificationManager::processExpired() {
  for (const uint32_t id : expiredIds()) {
    close(id, CloseReason::Expired);
  }
}

void NotificationManager::setKeepDismissedInHistory(bool keep) { m_keepDismissedInHistory = keep; }

void NotificationManager::claimPopup(uint32_t id) {
  const auto it = m_idToIndex.find(id);
  if (it == m_idToIndex.end()) {
    return;
  }
  m_popupClaims.insert(id);
  m_notifications[it->second].expiryTime.reset();
  m_notifications[it->second].expiryWallClock.reset();
}

void NotificationManager::popupEnded(uint32_t id) {
  if (m_popupClaims.erase(id) == 0) {
    return;
  }
  const auto it = m_idToIndex.find(id);
  if (it == m_idToIndex.end() || m_notifications[it->second].timeout == 0) {
    return;
  }
  (void)close(id, CloseReason::Expired);
}

void NotificationManager::releasePopup(uint32_t id) {
  if (m_popupClaims.erase(id) == 0) {
    return;
  }
  const auto it = m_idToIndex.find(id);
  if (it == m_idToIndex.end()) {
    return;
  }
  Notification& n = m_notifications[it->second];
  n.expiryTime = scheduleExpiry(Clock::now(), n.timeout);
  n.expiryWallClock = scheduleExpiryWall(WallClock::now(), n.timeout);
}

void NotificationManager::setHistoryRetentionHours(int hours) {
  m_historyRetentionHours = hours;
  if (hours > 0) {
    m_historyRetentionTimer.startRepeating(std::chrono::seconds(60), [this] { cleanupOldHistoryEntries(); });
  } else {
    m_historyRetentionTimer.stop();
  }
  cleanupOldHistoryEntries();
}

void NotificationManager::setFilters(std::vector<NotificationFilter> filters) {
  m_filters = normalizeNotificationFilters(std::move(filters));
}

const std::vector<NotificationFilter>& NotificationManager::filters() const noexcept { return m_filters; }

void NotificationManager::muteApp(AppMute mute) {
  m_mutes.set(std::move(mute), std::time(nullptr));
  if (m_mutesChangedCallback) {
    m_mutesChangedCallback();
  }
}

void NotificationManager::unmuteApp(std::string_view app) {
  if (m_mutes.remove(app) && m_mutesChangedCallback) {
    m_mutesChangedCallback();
  }
}

const AppMute* NotificationManager::appMute(std::string_view app) const { return m_mutes.find(app, std::time(nullptr)); }

std::vector<AppMute> NotificationManager::mutedApps() const { return m_mutes.active(std::time(nullptr)); }

void NotificationManager::restoreMutes(std::string_view stored) { m_mutes.restore(stored, std::time(nullptr)); }

void NotificationManager::setPopupsAllowed(const AppMute& app, bool allowed) {
  if (allowed) {
    m_popupApps.set({.app = app.app, .name = app.name, .untilEpochSec = {}}, std::time(nullptr));
  } else if (!m_popupApps.remove(app.app)) {
    return;
  }
  if (m_mutesChangedCallback) {
    m_mutesChangedCallback();
  }
}

bool NotificationManager::popupsAllowed(std::string_view app) const { return m_popupApps.find(app, std::time(nullptr)) != nullptr; }

std::vector<AppMute> NotificationManager::popupApps() const { return m_popupApps.active(std::time(nullptr)); }

void NotificationManager::restorePopupApps(std::string_view stored) {
  m_popupApps.restore(stored, std::time(nullptr));
  // One choice for a whole phone exists only as a mute: here it would let every phone app pop up.
  (void)m_popupApps.remove(AppMutes::kWholePhone);
}

NotificationManager::ExternalNotificationDispatch NotificationManager::evaluateExternalDispatch(
    NotificationOrigin origin, Urgency urgency, std::string_view appName, const std::optional<std::string>& category,
    const std::optional<std::string>& desktopEntry, std::string_view summary, std::string_view body,
    std::span<const std::string> actions, bool silent, bool resident, bool& transient, bool& persistInHistory
) const {
  ExternalNotificationDispatch dispatch;
  const auto resolved = resolveNotificationFilter(
      m_filters,
      NotificationFilterFields{
          .appName = appName,
          .category = category.has_value() ? std::optional<std::string_view>{*category} : std::nullopt,
          .desktopEntry = desktopEntry.has_value() ? std::optional<std::string_view>{*desktopEntry} : std::nullopt,
          .summary = summary,
          .body = body,
      }
  );
  dispatch.disallowPermanent = resolved.matched && !resolved.allowPermanent;
  if (resolved.matched && !urgencyIsAllowed(resolved.allowedUrgencies, urgency)) {
    dispatch.fullySuppress = true;
    dispatch.showToast = false;
    dispatch.saveHistory = false;
    dispatch.playSound = false;
    return dispatch;
  }
  // A critical notification (an alarm, an empty battery) is worth the interruption the user did not want from chat.
  const std::string app = AppMutes::identity(desktopEntry.value_or(""), appName);
  const bool muted = urgency != Urgency::Critical && appMute(app) != nullptr;
  const NotificationKind kind = notificationKind(NotificationKindFields{
      .origin = origin,
      .urgency = urgency,
      .appName = appName,
      .desktopEntry = desktopEntry.has_value() ? std::string_view(*desktopEntry) : std::string_view{},
      .category = category.has_value() ? std::string_view(*category) : std::string_view{},
      .summary = summary,
      .body = body,
      .actions = actions,
  });
  // A rule in Settings that says "Pop-ups" means it, whatever the app posts.
  const bool interrupts = !silent && (kind != NotificationKind::Quiet || resolved.matched || popupsAllowed(app));
  dispatch.showToast = resolved.showToast && !muted && interrupts;
  // Without a banner the list is the only place left, also for one the sender calls transient or keeps out of it.
  transient = transient && (interrupts || resident);
  persistInHistory = persistInHistory || (origin == NotificationOrigin::Internal && !interrupts);
  // Internal notifications are toast/sound only unless they explicitly opt into history. Filters
  // still apply either way, so a user can silence an opted-in source by app name.
  dispatch.saveHistory = (origin != NotificationOrigin::Internal || persistInHistory)
      && resolved.saveHistory
      && shouldTrackHistory(origin, urgency, transient, persistInHistory);
  dispatch.playSound = resolved.playSound && dispatch.showToast;
  dispatch.bypassDnd = resolved.bypassDnd;
  // A resident one shows in the centre island.
  dispatch.fullySuppress = !dispatch.showToast && !dispatch.saveHistory && !resident;
  dispatch.overrideDuration = resolved.overrideDuration;
  return dispatch;
}

uint32_t NotificationManager::suppressExternal(std::string_view appName, Urgency urgency, NotificationOwner owner) {
  const uint32_t id = m_nextId++;
  m_suppressedIds.emplace(id, std::move(owner));
  kLog.debug("notification suppressed #{} from=\"{}\" urgency={}", id, appName, urgencyStr(urgency));
  return id;
}

void NotificationManager::setDoNotDisturb(bool enabled, std::string startedBy) {
  if (enabled == doNotDisturb()) {
    return;
  }
  if (enabled) {
    (void)startFocus("dnd", std::nullopt, std::move(startedBy));
  } else {
    endFocus();
  }
}

bool NotificationManager::doNotDisturb() const noexcept { return m_focus.current(std::time(nullptr)) != nullptr; }

bool NotificationManager::toggleDoNotDisturb() {
  setDoNotDisturb(!doNotDisturb());
  return doNotDisturb();
}

bool NotificationManager::badgeHidden(std::string_view desktopEntry) const {
  const focus::Focus* active = m_hideHeldBadges ? m_focus.current(std::time(nullptr)) : nullptr;
  return active != nullptr
      && focus::decide(active, {.app = focus::identity(desktopEntry, "", "", "")}, false).verdict == focus::Verdict::Hold;
}

bool NotificationManager::startFocus(
    std::string_view id, std::optional<std::int64_t> untilEpochSec, std::string startedBy
) {
  if (m_focus.find(id) == nullptr) {
    return false;
  }
  // A replacement is one change: readers never see the gap between the old Focus and the new one.
  std::optional<EndedFocus> ended;
  if (m_focus.active().has_value() && m_focus.active()->focusId != id) {
    ended = takeActiveFocus();
  }
  if (startedBy == "user") {
    m_lastFocusId = std::string(id);
  }
  (void)m_focus.start(id, untilEpochSec, std::move(startedBy));
  focusChanged();
  if (ended.has_value()) {
    reportEndedFocus(*ended);
  }
  return true;
}

void NotificationManager::setLastFocusId(std::string id) {
  if (m_focus.find(id) != nullptr) {
    m_lastFocusId = std::move(id);
  }
}

bool NotificationManager::toggleFocus() {
  if (m_focus.active().has_value()) {
    endFocus();
    return false;
  }
  return startFocus(m_lastFocusId, std::nullopt, "user");
}

NotificationManager::EndedFocus NotificationManager::takeActiveFocus() {
  EndedFocus ended{.focus = m_focus.find(m_focus.active()->focusId), .held = heldByApp()};
  m_held.clear();
  return ended;
}

void NotificationManager::reportEndedFocus(const EndedFocus& ended) {
  if (ended.focus != nullptr && !ended.held.empty() && m_focusEndedCallback) {
    m_focusEndedCallback(*ended.focus, ended.held);
  }
}

void NotificationManager::endFocus() {
  if (!m_focus.active().has_value()) {
    return;
  }
  const EndedFocus ended = takeActiveFocus();
  m_focus.end();
  focusChanged();
  reportEndedFocus(ended);
}

void NotificationManager::onSystemResumed() {
  const auto& active = m_focus.active();
  if (!active.has_value() || !active->untilEpochSec.has_value()) {
    return;
  }
  if (m_focus.current(std::time(nullptr)) == nullptr) {
    expireFocus();
  } else {
    focusChanged();
  }
}

void NotificationManager::expireFocus() {
  if (m_focusExpiredHandler) {
    m_focusExpiredHandler();
    return;
  }
  endFocus();
}

void NotificationManager::restoreFocus(focus::Active active) {
  m_focus.restore(std::move(active));
  (void)m_focus.expire(std::time(nullptr));
  focusChanged();
}

std::vector<std::pair<std::string, int>> NotificationManager::heldByApp() const {
  std::vector<std::pair<std::string, int>> out(m_held.begin(), m_held.end());
  std::ranges::sort(out, [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
  return out;
}

void NotificationManager::focusChanged() {
  ++m_doNotDisturbRevision;
  m_focusEndTimer.stop();
  if (const auto& active = m_focus.active(); active.has_value() && active->untilEpochSec.has_value()) {
    const std::int64_t left = std::max<std::int64_t>(*active->untilEpochSec - std::time(nullptr), 0);
    m_focusEndTimer.start(std::chrono::seconds(left), [this] { expireFocus(); });
  }
  if (m_stateCallback) {
    m_stateCallback();
  }
}

void NotificationManager::setStateCallback(StateCallback callback) { m_stateCallback = std::move(callback); }

void NotificationManager::setSoundPlayer(SoundPlayer* soundPlayer) { m_soundPlayer = soundPlayer; }

bool NotificationManager::hasUnreadNotificationHistory() const noexcept {
  return computeHasUnreadNotificationHistory();
}

void NotificationManager::markNotificationHistorySeen() {
  const bool hadUnreadBefore = computeHasUnreadNotificationHistory();
  if (!hadUnreadBefore) {
    return;
  }
  for (auto& entry : m_history) {
    entry.seen = true;
  }
  schedulePersistHistory();
  notifyUnreadStateChangedIfNeeded(hadUnreadBefore);
}

namespace {
  bool writeHistory(
      const std::filesystem::path& path, const std::deque<NotificationHistoryEntry>& entries, std::uint32_t nextId,
      std::uint64_t serial, const security::SecureKey& key, std::uint64_t generation
  );
  std::uint64_t nextHistoryGeneration();
  std::filesystem::path historyPath();
} // namespace

void NotificationManager::schedulePersistHistory() {
  if (m_persistTimer.active()) {
    return;
  }
  m_persistTimer.start(std::chrono::milliseconds(500), [this] { persistHistoryAsync(); });
}

void NotificationManager::persistHistoryAsync() {
  const auto path = historyPath();
  if (path.empty() || m_historyStore != HistoryStore::Writable || !m_historyKey) {
    return;
  }
  SharedWorker::instance().post<bool>(
      m_alive,
      [path, entries = m_history, nextId = m_nextId, serial = m_changeVersion, key = m_historyKey,
       generation = nextHistoryGeneration()] { return writeHistory(path, entries, nextId, serial, *key, generation); },
      [this](bool written) {
        if (written && m_historyKeyProvider != nullptr) {
          m_historyKeyProvider->noteEncryptedDataExists();
        }
      }
  );
}

namespace {
  // The worker save and the in-place save at exit share the file: the newest snapshot always lands last.
  std::mutex gHistoryWriteMutex;
  std::uint64_t gHistoryWritten = 0;
  // One counter for every manager in the process: gHistoryWritten compares snapshots across all of them.
  std::atomic<std::uint64_t> gHistoryGeneration = 0;

  std::uint64_t nextHistoryGeneration() { return ++gHistoryGeneration; }

  bool writeHistory(
      const std::filesystem::path& path, const std::deque<NotificationHistoryEntry>& entries, std::uint32_t nextId,
      std::uint64_t serial, const security::SecureKey& key, std::uint64_t generation
  ) {
    std::scoped_lock lock(gHistoryWriteMutex);
    if (generation <= gHistoryWritten) {
      return false;
    }
    gHistoryWritten = generation;
    return saveNotificationHistoryToFile(path, entries, nextId, serial, key);
  }
} // namespace

namespace {
  std::filesystem::path historyPath() {
    const auto dir = FileUtils::stateDir();
    return dir.empty() ? std::filesystem::path{} : std::filesystem::path(dir) / "notification_history.enc";
  }
} // namespace

bool NotificationManager::hasEncryptedHistory() const {
  const auto path = historyPath();
  std::error_code ec;
  const bool exists = !path.empty() && std::filesystem::exists(path, ec);
  return exists || static_cast<bool>(ec);
}

void NotificationManager::persistHistoryToDisk() {
  const auto path = historyPath();
  if (path.empty() || m_historyStore != HistoryStore::Writable || !m_historyKey) {
    return;
  }
  m_persistTimer.stop();
  if (writeHistory(path, m_history, m_nextId, m_changeVersion, *m_historyKey, nextHistoryGeneration())
      && m_historyKeyProvider != nullptr) {
    m_historyKeyProvider->noteEncryptedDataExists();
  }
}

void NotificationManager::syncHistoryPersistence(security::StorageKeyProvider& provider) {
  m_historyKeyProvider = &provider;
  m_historyKey.reset();
  m_historyStore = provider.state() == security::StorageKeyState::MissingKey ? HistoryStore::NeedsRecovery
                                                                             : HistoryStore::Locked;
  if (provider.state() != security::StorageKeyState::Ready) {
    loadPersistedHistory();
    return;
  }
  if (auto key = provider.deriveKey(security::StorageKeyPurpose::NotificationHistory)) {
    m_historyKey = std::make_shared<const security::SecureKey>(std::move(*key));
  }
  if (!m_historyKey) {
    return;
  }
  loadPersistedHistory();
  if (hasEncryptedHistory()) {
    provider.noteEncryptedDataExists();
  }
  if (m_historyStore == HistoryStore::Writable) {
    persistHistoryAsync();
  }
}

void NotificationManager::loadPersistedHistory() {
  const auto path = historyPath();
  if (path.empty()) {
    return;
  }
  if (!secureNotificationHistory(path)) {
    kLog.warn("could not secure existing notification history");
    return;
  }
  if (!m_historyKey) {
    return;
  }
  std::uint32_t nextId = 1;
  std::uint64_t serial = 0;
  std::deque<NotificationHistoryEntry> loaded;
  if (!loadNotificationHistoryFromFile(path, loaded, nextId, serial, *m_historyKey)) {
    m_historyStore = HistoryStore::NeedsRecovery;
    kLog.warn("notification persistence disabled; saved history was preserved");
    return;
  }
  m_historyStore = HistoryStore::Writable;
  if (!m_historyLoaded) {
    // An alarm of the last run has nothing behind its buttons any more: what rang it shows a new one if it still waits.
    std::erase_if(loaded, [](const NotificationHistoryEntry& entry) {
      return !shouldRetainHistoryEntry(entry) || isShellAlarm(entry.notification);
    });
    if (m_historyCleared) {
      loaded.clear();
    }
    const bool hasSessionNotifications = !m_notifications.empty() || !m_history.empty();
    m_nextId = std::max(m_nextId, nextId);
    m_changeVersion = std::max(m_changeVersion, serial);
    if (hasSessionNotifications) {
      // Restored ids must not collide with notifications received while the keyring was locked.
      for (auto& entry : loaded) {
        entry.notification.id = m_nextId++;
      }
      for (auto& entry : m_history) {
        entry.eventSerial = ++m_changeVersion;
      }
    }
    for (auto& entry : m_history) {
      loaded.push_back(std::move(entry));
    }
    while (loaded.size() > kNotificationHistoryMaxEntries) {
      loaded.pop_front();
    }
    m_history = std::move(loaded);
    m_historyLoaded = true;
    rebuildHistoryIndex();
    cleanupOldHistoryEntries();
    if (m_stateCallback) {
      m_stateCallback();
    }
  }
}

void NotificationManager::retryHistoryPersistence() {
  if (m_historyKeyProvider != nullptr) {
    m_historyKeyProvider->retry();
  }
}

bool NotificationManager::clearEncryptedHistoryForRecovery() {
  m_historyKey.reset();
  if (m_historyStore == HistoryStore::Writable) {
    m_historyStore = HistoryStore::Locked;
  }
  const auto path = historyPath();
  if (path.empty()) {
    return false;
  }
  auto legacyPath = path;
  legacyPath.replace_extension(".json");
  std::error_code ec;
  for (const auto& file : {path, legacyPath, std::filesystem::path(legacyPath.string() + ".tmp")}) {
    std::filesystem::remove(file, ec);
    if (ec) {
      return false;
    }
  }
  std::filesystem::remove_all(path.parent_path() / "notification_history_assets", ec);
  if (ec) {
    return false;
  }
  clearHistory();
  m_historyLoaded = true;
  m_historyStore = HistoryStore::Locked;
  if (m_stateCallback) {
    m_stateCallback();
  }
  return true;
}

void NotificationManager::flushPersistedHistory() {
  std::vector<uint32_t> pending;
  pending.reserve(m_pendingDBusClose.size());
  for (const auto& [id, entry] : m_pendingDBusClose) {
    pending.push_back(id);
  }
  for (const uint32_t id : pending) {
    emitPendingDBusClose(id, CloseReason::Expired);
  }
  persistHistoryToDisk();
}
