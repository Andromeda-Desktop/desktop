#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"
#include "notification/app_call.h"
#include "notification/app_mutes.h"
#include "notification/one_alert.h"
#include "notification.h"
#include "notification/focus.h"
#include "notification/notification_settings.h"
#include "security/storage_key_provider.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

inline constexpr const char* kShellNotificationAppName = "Andromeda";

enum class NotificationEvent {
  Added,
  Listed, // new, without a banner or a sound: quiet, muted or held
  Updated,
  Closed,
};

struct NotificationHistoryEntry {
  Notification notification;
  bool active = true;
  bool seen = false;
  std::optional<CloseReason> closeReason;
  std::uint64_t eventSerial = 0;
};

// The server default for a normal notification: one banner on screen, 5 s (docs/design: center island banner).
constexpr int32_t kDefaultNotificationTimeout = 5000;

// Upper bound on action pairs (key + label) kept per notification. Enforced once at ingress
// in addOrReplace(); render sites clamp defensively against the same value.
constexpr std::size_t kMaxNotificationActions = 6;

// Live notifications of one app (AppMutes::identity); past it one of them expires.
constexpr std::size_t kMaxLiveNotificationsPerApp = 100;

// The timeout for a notification that names none. A critical one stays until the user dismisses it (freedesktop
// notification spec, urgency levels: "Critical notifications should not automatically expire").
[[nodiscard]] constexpr int32_t defaultNotifyTimeout(Urgency urgency) noexcept {
  return urgency == Urgency::Critical ? 0 : kDefaultNotificationTimeout;
}

// Freedesktop expire_timeout: 0 = persistent, -1 = server default, positive = milliseconds.
// Normalize once at Notify ingress so manager timers and banner timers stay aligned.
[[nodiscard]] constexpr int32_t normalizeNotifyExpireTimeout(int32_t expireTimeout, Urgency urgency) noexcept {
  return expireTimeout < 0 ? defaultNotifyTimeout(urgency) : expireTimeout;
}

// The protocol another app's notification came over. The shell's own messages are ShellNotice.
enum class NotificationProtocol : uint8_t { Freedesktop, Portal };

struct NotificationRequest {
  uint32_t replacesId = 0;
  std::string appName;
  std::string summary;
  std::string body;
  std::string link = {}; // of linked words in a body with markup
  NotificationOwner owner;
  std::string sender;
  Urgency urgency = Urgency::Normal;
  int32_t timeout = kDefaultNotificationTimeout;
  NotificationProtocol protocol = NotificationProtocol::Freedesktop;
  NotificationDndPolicy dndPolicy = NotificationDndPolicy::Respect;
  bool transient = false;
  bool suppressSound = false;
  std::vector<std::string> actions;
  std::optional<std::string> icon = std::nullopt;
  std::optional<NotificationImageData> imageData = std::nullopt;
  std::optional<std::string> category = std::nullopt;
  std::optional<std::string> desktopEntry = std::nullopt;
  std::optional<std::string> group = std::nullopt;
  std::optional<uint32_t> forcedId = std::nullopt;
  std::optional<std::string> settingsPage = std::nullopt;
  bool resident = false;
  std::optional<float> progress = std::nullopt;
  std::string portalPriority; // Portal origin: low | normal | high | urgent
};

// Code of a button's sender; `notification` is the id the message was posted under.
using NoticeCode = std::function<void(std::uint32_t notification, const std::string& activationToken)>;

// A button of the shell's own message. The key "default" is the tap itself, not drawn; its code runs before the target.
struct NoticeButton {
  std::string key;
  std::string label;
  std::variant<NoticeTarget, NoticeCode> does;
};

// A message of the shell or an Andromeda service. `target` has no default, so no sender can leave it out.
struct ShellNotice {
  uint32_t replacesId = 0;
  std::string appName;
  std::string summary;
  std::string body = {};
  NoticeTarget target;
  std::vector<NoticeButton> buttons = {};
  Urgency urgency = Urgency::Normal;
  int32_t timeout = kDefaultNotificationTimeout;
  NotificationDndPolicy dndPolicy = NotificationDndPolicy::Respect;
  bool transient = false;
  // Toast-only by default; set for a message whose value is lost if the toast is missed.
  bool persistInHistory = false;
  bool suppressSound = false;
  std::optional<std::string> icon = std::nullopt;
  std::optional<NotificationImageData> imageData = std::nullopt;
  std::optional<std::string> category = std::nullopt;
  std::optional<std::string> desktopEntry = std::nullopt;
};

// "A file was saved": a tap opens it, a button shows it in its folder. It stays in the history.
[[nodiscard]] ShellNotice savedFileNotice(std::string summary, std::string body, const std::string& file);

class NotificationManager {
public:
  NotificationManager() = default;

  using EventCallback = std::function<void(const Notification&, NotificationEvent)>;
  using ActionInvokeCallback =
      std::function<void(uint32_t, const std::string&, const std::string&, const std::string& sender)>;
  using CloseCallback = std::function<void(uint32_t, CloseReason, const std::string& sender)>;
  using StateCallback = std::function<void()>;
  using ReplyCallback =
      std::function<void(uint32_t, const std::string&, const std::string&, const std::string& sender)>;

  // Register a callback for notification events. Returns a token for removal.
  int addEventCallback(EventCallback callback);
  void removeEventCallback(int token);

  // Adds another app's notification or updates an existing one.
  uint32_t addOrReplace(NotificationRequest request);

  // Adopts a notification id assigned by an external server (e.g. KDE Plasma).
  uint32_t adoptExternal(uint32_t id, NotificationRequest request);

  // Adds or replaces the shell's own message in the same store.
  uint32_t addInternal(ShellNotice notice);

  // Rewrites the body text of a live notification in place. Unlike addOrReplace it leaves the expiry,
  // the filter verdict, and the history entry's position and seen flag untouched, so text that is
  // refreshed repeatedly (a calendar reminder counting down to its event) does not keep shoving
  // itself back to the top of the notification list or reset its own age. Returns false once the
  // notification is no longer live, which is how such a caller learns to stop.
  bool updateBody(uint32_t id, std::string body);
  // Decodes `encoded` on the shared worker, then sets it as the image of notification `id` and its history entry.
  // A newer addOrReplace of `id` before the decode ends drops it.
  void attachImageLater(uint32_t id, std::vector<std::uint8_t> encoded);

  void setActionInvokeCallback(ActionInvokeCallback callback);
  // Actions and inline replies on Portal-origin notifications go to the notification portal.
  void setPortalCallbacks(ActionInvokeCallback action, ReplyCallback reply) {
    m_portalActionCallback = std::move(action);
    m_portalReplyCallback = std::move(reply);
  }
  // Carries a target out for a tap or a button. `userInput` is true for a click, false for an action invoked over IPC
  // or D-Bus. The token is empty when the click's own token goes to the sender.
  using TargetOpener = std::function<void(const NoticeTarget&, const std::string& activationToken, bool userInput)>;
  void setTargetOpener(TargetOpener opener) { m_targetOpener = std::move(opener); }
  void setCloseCallback(CloseCallback callback);
  // In-process observers of the moment a notification is gone for the user, with the same reason and timing as
  // the D-Bus NotificationClosed: an expired one with actions in the history reports only once dismissed from it.
  void addCloseObserver(CloseCallback callback);
  // The user copied the login code notification `id` brought, so whatever else offers it lets it go.
  void codeCopied(uint32_t id) const {
    if (m_codeCopiedCallback) {
      m_codeCopiedCallback(id);
    }
  }
  void setCodeCopiedCallback(std::function<void(uint32_t)> callback) { m_codeCopiedCallback = std::move(callback); }
  void setReplyCallback(ReplyCallback callback);
  [[nodiscard]] bool hasPendingDBusClose(uint32_t id) const noexcept;
  // True when `owner` sent `id` and the shell still holds it: active, suppressed, or expired with its app waiting
  // for NotificationClosed.
  [[nodiscard]] bool isOwnedBy(uint32_t id, const NotificationOwner& owner) const;
  // True while the app can still receive an action: the notification is active, or expired with its app waiting.
  [[nodiscard]] bool canInvokeActions(uint32_t id) const { return findInvokable(id) != nullptr; }
  // The action `key` still does something: the app or sender can get it, or its target was saved.
  [[nodiscard]] bool canInvoke(uint32_t id, std::string_view key) const;
  // The live notification, else its history entry; nullptr when neither has it.
  [[nodiscard]] const Notification* findNotification(uint32_t id) const;
  [[nodiscard]] bool invokeAction(uint32_t id, const std::string& actionKey, bool closeAfterInvoke = true);
  [[nodiscard]] bool invokeAction(
      uint32_t id, const std::string& actionKey, const std::string& activationToken, bool closeAfterInvoke = true
  );
  // Passes non-blank reply text and the notification's D-Bus sender to the reply callback.
  [[nodiscard]] bool invokeInlineReply(uint32_t id, const std::string& replyText, bool closeAfterInvoke = true);
  [[nodiscard]] bool invokeInlineReply(
      uint32_t id, const std::string& replyText, const std::string& activationToken, bool closeAfterInvoke = true
  );

  // Closes a notification by ID. Returns false if not found.
  bool close(uint32_t id, CloseReason reason = CloseReason::ClosedByCall);

  // Returns IDs of all notifications whose expiry_time has passed.
  [[nodiscard]] std::vector<uint32_t> expiredIds() const;

  // Returns ms until the next expiry, or -1 if none are scheduled.
  [[nodiscard]] int nextExpiryTimeoutMs() const;

  // Closes all expired notifications.
  void processExpired();

  // A popup took the notification: its timeout now runs on the popup (from display, paused while hidden or hovered),
  // and no manager expiry runs, a replace included, until popupEnded or releasePopup.
  void claimPopup(uint32_t id);
  // The popup showed it and ended (timeout, swipe, action): a timed notification closes as Expired and stays in the
  // history; a persistent one stays open. Nothing for an id no popup claims (closed, released or never claimed).
  void popupEnded(uint32_t id);
  // The popup let it go unfinished (covered by a newer one, Do Not Disturb, the center opened): its full timeout
  // runs from now on the manager's clock.
  void releasePopup(uint32_t id);

  // All stored notifications.
  [[nodiscard]] const std::deque<Notification>& all() const noexcept;
  // The calls of apps, the newest first, without a ringing one that a Focus or Do Not Disturb holds back.
  [[nodiscard]] std::vector<AppCall> calls() const;

  // Recent notification history including closed notifications.
  [[nodiscard]] const std::deque<NotificationHistoryEntry>& history() const noexcept;
  [[nodiscard]] const NotificationHistoryEntry* findHistoryEntry(uint32_t id) const noexcept;
  [[nodiscard]] std::uint64_t changeSerial() const noexcept;
  // Both leave a live notification alone: its banner and its island activity stay until it closes, and neither the
  // close nor the next step of a task (a notification with progress) puts it back.
  void removeHistoryEntry(uint32_t id, std::optional<CloseReason> dbusCloseReason = std::nullopt);
  void clearHistory();
  void setFilters(std::vector<NotificationFilter> filters);
  [[nodiscard]] const std::vector<NotificationFilter>& filters() const noexcept;
  void setKeepDismissedInHistory(bool keep);
  void setHistoryRetentionHours(int hours);
  // Do Not Disturb is the built-in Focus "dnd": on = a Focus is on; true starts "dnd" when none is on, false ends the
  // Focus that is on.
  void setDoNotDisturb(bool enabled, std::string startedBy = "user");
  [[nodiscard]] bool doNotDisturb() const noexcept;
  // Counts every change of the Focus, so a holder of a timed choice can tell it was overridden.
  [[nodiscard]] std::uint64_t doNotDisturbRevision() const noexcept { return m_doNotDisturbRevision; }
  [[nodiscard]] bool toggleDoNotDisturb();
  // Focus modes (docs/focus.md); the application saves focus().active() on each change.
  [[nodiscard]] const focus::FocusService& focus() const noexcept { return m_focus; }
  void configureFocuses(std::vector<focus::Focus> focuses) { m_focus.configure(std::move(focuses)); }
  // Ends the Focus on now first (its summary posts); false for an unknown id. The manager ends it at `untilEpochSec`.
  bool startFocus(std::string_view id, std::optional<std::int64_t> untilEpochSec, std::string startedBy);
  void endFocus();
  // The Focus the user started last ("dnd" before any); the tile and the page switch toggle it.
  [[nodiscard]] const std::string& lastFocusId() const noexcept { return m_lastFocusId; }
  void setLastFocusId(std::string id);
  // Ends the Focus that is on, else starts the last one with no end time; true when a Focus is on after.
  bool toggleFocus();
  // A saved Focus from the last session; one whose end time passed is dropped.
  void restoreFocus(focus::Active active);
  // Notifications a Focus held, per app name, most first; reset when the Focus ends.
  [[nodiscard]] std::vector<std::pair<std::string, int>> heldByApp() const;
  // Runs when a Focus ends with held notifications: the ended Focus and heldByApp() at that moment.
  using FocusEndedCallback = std::function<void(const focus::Focus&, const std::vector<std::pair<std::string, int>>&)>;
  // The end timer runs on steady_clock, which stops in suspend: end a timed Focus that passed its end, or re-arm.
  void onSystemResumed();
  void setFocusEndedCallback(FocusEndedCallback callback) { m_focusEndedCallback = std::move(callback); }
  void setFocusChangedCallback(std::function<void()> callback) { m_focus.setChangedCallback(std::move(callback)); }
  // Runs instead of endFocus when a timed Focus reaches its end (its timer, or found past it on resume), so the owner
  // can hand Do Not Disturb to a hold that still wants it in the same change. Without one the Focus just ends.
  void setFocusExpiredHandler(std::function<void()> handler) { m_focusExpiredHandler = std::move(handler); }
  // Apps the user quieted (app_mutes.h); the application saves storeMutes() on each change.
  void muteApp(AppMute mute);
  void unmuteApp(std::string_view app);
  [[nodiscard]] const AppMute* appMute(std::string_view app) const;
  [[nodiscard]] std::vector<AppMute> mutedApps() const;
  [[nodiscard]] std::string storeMutes() const { return m_mutes.store(); }
  void restoreMutes(std::string_view stored);
  // Apps whose quiet notifications (notification_kind.h) show a banner too; saved with the mutes.
  void setPopupsAllowed(const AppMute& app, bool allowed);
  [[nodiscard]] bool popupsAllowed(std::string_view app) const;
  [[nodiscard]] std::vector<AppMute> popupApps() const;
  [[nodiscard]] std::string storePopupApps() const { return m_popupApps.store(); }
  void restorePopupApps(std::string_view stored);
  // One alert for an app that is here and on the phone (one_alert.h).
  void setOneAlert(bool on) { m_oneAlert.setOn(on); }
  void setMutesChangedCallback(std::function<void()> callback) { m_mutesChangedCallback = std::move(callback); }
  void setScreenShared(bool shared);
  [[nodiscard]] Signal<>& screenSharedChanged() noexcept { return m_screenSharedChanged; }
  [[nodiscard]] bool screenShared() const noexcept { return m_screenShared; }
  // Focus filter hide_badges: no unread badge for an app the Focus on now holds.
  void setHideHeldBadges(bool hide) noexcept { m_hideHeldBadges = hide; }
  [[nodiscard]] bool badgeHidden(std::string_view desktopEntry) const;
  void setStateCallback(StateCallback callback);
  // Runs whenever the unread count changes, not only when the any-unread flag flips.
  int addUnreadCountCallback(std::function<void()> callback);
  void removeUnreadCountCallback(int token);
  void setSoundPlayer(class SoundPlayer* soundPlayer);

  // Bar indicator: true when at least one notification was added since the user last
  // viewed the notification history (control center notifications tab).
  [[nodiscard]] bool hasUnreadNotificationHistory() const noexcept;
  [[nodiscard]] std::size_t unreadNotificationCount() const noexcept;
  void markNotificationHistorySeen();

  // Secure existing files at startup; load history when its encryption key is ready.
  void loadPersistedHistory();
  void syncHistoryPersistence(security::StorageKeyProvider& provider);
  [[nodiscard]] bool hasEncryptedHistory() const;
  [[nodiscard]] bool historyNeedsRecovery() const noexcept { return m_historyStore == HistoryStore::NeedsRecovery; }
  bool clearEncryptedHistoryForRecovery();
  [[nodiscard]] bool historyPersistenceReady() const noexcept { return m_historyStore == HistoryStore::Writable; }
  // Whether a retry asks the user to unlock the keyring.
  [[nodiscard]] bool historyKeyLocked() const noexcept {
    return m_historyKeyProvider != nullptr
        && (m_historyKeyProvider->state() == security::StorageKeyState::DeniedOrLocked
            || m_historyKeyProvider->state() == security::StorageKeyState::Cancelled);
  }
  void retryHistoryPersistence();
  /// Writes pending history to disk immediately (e.g. shutdown).
  void flushPersistedHistory();

private:
  void cleanupOldHistoryEntries();
  // Puts a live notification in the newest slot.
  void upsertHistory(const Notification& notification);
  void markHistoryClosed(uint32_t id, CloseReason reason);
  void rebuildHistoryIndex();
  void schedulePersistHistory();
  void persistHistoryAsync();
  void persistHistoryToDisk();
  void emitPendingDBusClose(uint32_t id, CloseReason reason);
  // Live notification, or an expired one still awaiting its deferred NotificationClosed; nullptr otherwise.
  [[nodiscard]] const Notification* findInvokable(uint32_t id) const;
  // What a stored notification carries beside the request.
  struct Source {
    NotificationOrigin origin;
    NoticeTarget target;
    std::vector<std::pair<std::string, NoticeTarget>> opens;
    std::vector<std::pair<std::string, NoticeCode>> runs;
    bool persistInHistory = false;
    bool imageFollows = false; // the request's image is large: makeImageLater() brings it
  };
  uint32_t store(NotificationRequest request, Source source);
  uint32_t storeWithImage(NotificationRequest request, Source source);
  // Expires the app's least recent notification when it has more than the limit: one that is not critical, if it has
  // one. The shell's own with buttons (an alarm, a timer) stay.
  void closeOverLimit(const std::string& app);
  void setCodes(uint32_t id, std::vector<std::pair<std::string, NoticeCode>> codes);
  // Buttons that run code, by notification id, while the sender can still be reached.
  std::unordered_map<uint32_t, std::vector<std::pair<std::string, NoticeCode>>> m_codes;
  TargetOpener m_targetOpener;
  void dismissAfterInvoke(uint32_t id);
  [[nodiscard]] bool computeHasUnreadNotificationHistory() const noexcept;
  void notifyUnreadStateChangedIfNeeded(bool previousUnreadState);
  struct ExternalNotificationDispatch {
    bool fullySuppress = false;
    bool showToast = true;
    bool saveHistory = true;
    bool playSound = true;
    bool bypassDnd = false;
    bool disallowPermanent = false;
    std::optional<std::int32_t> overrideDuration;
  };
  [[nodiscard]] ExternalNotificationDispatch evaluateExternalDispatch(
      NotificationOrigin origin, Urgency urgency, std::string_view appName, const std::optional<std::string>& category,
      const std::optional<std::string>& desktopEntry, std::string_view summary, std::string_view body,
      std::span<const std::string> actions, bool silent, bool resident, bool& transient, bool& persistInHistory
  ) const;
  // The Added event and the sound of a live notification: when it comes, or when a replace shows one that was held.
  void announce(Notification& notification, bool sound);
  uint32_t suppressExternal(std::string_view appName, Urgency urgency, NotificationOwner owner);

  int m_historyRetentionHours = 0;
  bool m_keepDismissedInHistory = true;
  // Locked: no key yet. NeedsRecovery: the saved history cannot be read (key missing or file unreadable) and stays
  // untouched. Writable: the saved history is read and changes are saved.
  enum class HistoryStore : std::uint8_t { Locked, NeedsRecovery, Writable };
  HistoryStore m_historyStore = HistoryStore::Locked;
  bool m_historyLoaded = false;  // the saved entries are merged into m_history (or cleared by a recovery)
  bool m_historyCleared = false; // the user cleared the history this session: saved entries loaded later are dropped
  security::StorageKeyProvider* m_historyKeyProvider = nullptr;
  // Shared with the SharedWorker save.
  std::shared_ptr<const security::SecureKey> m_historyKey;
  // Debounces history saves; each change used to rewrite every entry on the main thread.
  Timer m_persistTimer;
  // Runs `make` on the worker and gives its image to the notification.
  void makeImageLater(uint32_t id, std::function<NotificationImage()> make);
  // The newest pending makeImageLater per notification id.
  std::unordered_map<uint32_t, std::uint64_t> m_imageDecodeIds;
  std::uint64_t m_nextImageDecodeId = 0;
  void attachImage(uint32_t id, const NotificationImage& image);
  // The image, with the pixels of an equal one in the history if there is one (a chat's avatar).
  [[nodiscard]] NotificationImage sharedImage(NotificationImage image) const;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  Timer m_historyRetentionTimer;

  std::deque<Notification> m_notifications;
  std::unordered_map<uint32_t, size_t> m_idToIndex;
  std::unordered_map<uint32_t, NotificationOwner> m_suppressedIds;
  // Active notifications a popup claimed (claimPopup): their expiry is off.
  std::unordered_set<uint32_t> m_popupClaims;
  std::vector<NotificationFilter> m_filters;
  AppMutes m_mutes;
  AppMutes m_popupApps;
  OneAlert m_oneAlert;
  std::function<void()> m_mutesChangedCallback;
  /// Expired notifications with actions and a history entry: NotificationClosed deferred until dismiss, action, or
  /// history removal.
  /// The deferred signal still reaches the notification's sender, and its owner can still close it.
  struct PendingClose {
    NotificationOwner owner;
    std::string sender;
  };
  std::unordered_map<uint32_t, PendingClose> m_pendingDBusClose;
  std::deque<NotificationHistoryEntry> m_history;
  std::unordered_map<uint32_t, size_t> m_historyIndex;
  std::vector<std::pair<int, EventCallback>> m_eventCallbacks;
  std::function<void(uint32_t)> m_codeCopiedCallback;
  ActionInvokeCallback m_actionInvokeCallback;
  ActionInvokeCallback m_portalActionCallback;
  ReplyCallback m_portalReplyCallback;
  CloseCallback m_closeCallback;
  std::vector<CloseCallback> m_closeObservers;
  StateCallback m_stateCallback;
  std::vector<std::pair<int, std::function<void()>>> m_unreadCountCallbacks;
  std::size_t m_lastUnreadCount = 0;
  ReplyCallback m_replyCallback;
  int m_nextCallbackToken{0};
  uint32_t m_nextId{1};
  std::uint64_t m_changeVersion{0};
  void focusChanged();
  struct EndedFocus {
    const focus::Focus* focus = nullptr;
    std::vector<std::pair<std::string, int>> held;
  };
  // Collects what the active Focus held and clears it; the caller ends or replaces the Focus.
  EndedFocus takeActiveFocus();
  void reportEndedFocus(const EndedFocus& ended);

  focus::FocusService m_focus;
  Timer m_focusEndTimer;
  std::function<void()> m_focusExpiredHandler;
  void expireFocus();
  std::string m_lastFocusId = "dnd";
  bool m_screenShared = false;
  Signal<> m_screenSharedChanged;
  bool m_hideHeldBadges = false;
  std::unordered_map<std::string, int> m_held; // by app name, while the Focus is on
  FocusEndedCallback m_focusEndedCallback;
  std::uint64_t m_doNotDisturbRevision = 0;
  class SoundPlayer* m_soundPlayer = nullptr;
};
