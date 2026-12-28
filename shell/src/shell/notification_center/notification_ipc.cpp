#include "shell/notification_center/notification_ipc.h"

#include "cli/schema_msg.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "notification/notification.h"
#include "notification/notification_manager.h"
#include "shell/notification_center/notification_icon.h"
#include "system/app_open.h"
#include "util/string_utils.h"

#include <charconv>
#include <cstdint>
#include <ctime>
#include <format>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
  namespace msg = noctalia::cli::msg;

  constexpr IpcService::HandlerOptions kHidden{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden};

  std::optional<bool> parseSwitch(std::string_view value) {
    if (value == "on" || value == "true" || value == "1") {
      return true;
    }
    if (value == "off" || value == "false" || value == "0") {
      return false;
    }
    return std::nullopt;
  }

  std::optional<Urgency> parseUrgency(std::string_view value) {
    if (value == "low") {
      return Urgency::Low;
    }
    if (value == "normal") {
      return Urgency::Normal;
    }
    if (value == "critical") {
      return Urgency::Critical;
    }
    return std::nullopt;
  }

  // The newest notification that offers the action: a toast, else an expired one whose actions the center still offers.
  const Notification* latestWithAction(const NotificationManager& notifications, const std::string& key) {
    for (const auto& notification : std::views::reverse(notifications.all())) {
      if (hasAction(notification, key)) {
        return &notification;
      }
    }
    for (const auto& entry : std::views::reverse(notifications.history())) {
      if ((key == "default" ? opensOnTap(entry.notification) : hasAction(entry.notification, key))
          && notifications.canInvoke(entry.notification.id, key)) {
        return &entry.notification;
      }
    }
    return nullptr;
  }

  std::string show(NotificationManager& notifications, const std::string& args) {
    const std::string input = StringUtils::trim(args);
    if (input.empty()) {
      return "error: notification-show requires <summary> or <json-payload>\n";
    }

    std::string appName = kShellNotificationAppName;
    std::string summary;
    std::string body;
    Urgency urgency = Urgency::Normal;
    std::optional<int32_t> timeoutMs;
    std::optional<std::string> icon;
    std::optional<std::string> category;
    std::optional<std::string> desktopEntry;

    if (input.front() == '{') {
      const nlohmann::json payload = nlohmann::json::parse(input, nullptr, false);
      if (payload.is_discarded() || !payload.is_object()) {
        return "error: notification-show JSON payload must be an object\n";
      }

      std::string wrongField;
      const auto readText = [&payload, &wrongField](const char* field, auto& target) {
        const auto it = payload.find(field);
        if (it == payload.end() || !wrongField.empty()) {
          return;
        }
        if (it->is_string()) {
          target = it->template get<std::string>();
        } else {
          wrongField = field;
        }
      };
      const auto textError = [&wrongField] {
        return std::format("error: notification-show field '{}' must be a string\n", wrongField);
      };
      readText("app_name", appName);
      readText("summary", summary);
      readText("body", body);
      if (!wrongField.empty()) {
        return textError();
      }

      if (const auto it = payload.find("urgency"); it != payload.end()) {
        const auto parsed =
            it->is_string() ? parseUrgency(StringUtils::toLower(it->get<std::string>())) : std::optional<Urgency>{};
        if (!parsed.has_value()) {
          return "error: notification-show field 'urgency' must be low, normal, or critical\n";
        }
        urgency = *parsed;
      }

      if (const auto it = payload.find("timeout_ms"); it != payload.end()) {
        if (!it->is_number_integer()) {
          return "error: notification-show field 'timeout_ms' must be an integer\n";
        }
        const auto timeoutValue = it->get<std::int64_t>();
        if (timeoutValue < 0 || timeoutValue > std::numeric_limits<std::int32_t>::max()) {
          return "error: notification-show field 'timeout_ms' must be between 0 and 2147483647\n";
        }
        timeoutMs = static_cast<std::int32_t>(timeoutValue);
      }

      readText("icon", icon);
      readText("category", category);
      readText("desktop_entry", desktopEntry);
      if (!wrongField.empty()) {
        return textError();
      }
    } else {
      constexpr std::string_view kBodyDelimiter = " -- ";
      const std::size_t delimiterPos = input.find(kBodyDelimiter);
      if (delimiterPos == std::string::npos) {
        summary = input;
      } else {
        summary = input.substr(0, delimiterPos);
        body = StringUtils::trim(input.substr(delimiterPos + kBodyDelimiter.size()));
      }
    }

    summary = StringUtils::trim(summary);
    if (summary.empty()) {
      return "error: notification-show requires a non-empty summary\n";
    }

    // A path, a file: URI and a remote URL all hold a slash or start with "file:"; anything else names a glyph.
    if (icon.has_value()
        && !glyphIconName(*icon).has_value()
        && !icon->contains('/')
        && !icon->starts_with("file:")) {
      icon = "andromeda-glyph:" + *icon;
    }

    // Scripts that name only their app still open it.
    const std::optional<std::string> app = desktopEntry.has_value() ? desktopEntry
        : appName != kShellNotificationAppName                      ? app_open::onlyNamed(appName)
                                                                    : std::nullopt;
    NoticeTarget target = app.has_value() ? NoticeTarget(NoticeTarget::App{*app})
                                          : NoticeTarget(NoticeTarget::Nothing{});
    (void)notifications.addInternal(
        {.appName = std::move(appName),
         .summary = std::move(summary),
         .body = std::move(body),
         .target = std::move(target),
         .urgency = urgency,
         .timeout = timeoutMs.value_or(defaultNotifyTimeout(urgency)),
         .icon = std::move(icon),
         .category = std::move(category),
         .desktopEntry = std::move(desktopEntry)}
    );
    return "ok\n";
  }

  void registerModes(IpcService& ipc, NotificationManager& notifications, const NotificationIpcHooks& hooks) {
    const auto setDnd = [&notifications, hooks](bool enabled) {
      notifications.setDoNotDisturb(enabled);
      hooks.modeChanged();
      hooks.dndFeedback(enabled);
    };

    ipc.bind(msg::notificationDndSet, [&notifications, setDnd](const std::string& args) -> std::string {
      const auto parts = noctalia::ipc::splitWords(args);
      if (parts.size() != 1) {
        return "error: notification-dnd-set requires <on|off|true|false|1|0>\n";
      }
      const auto next = parseSwitch(parts[0]);
      if (!next.has_value()) {
        return "error: invalid value (use on/off, true/false, 1/0)\n";
      }
      if (notifications.doNotDisturb() != *next) {
        setDnd(*next);
      }
      return "ok\n";
    });
    ipc.bind(msg::notificationDndToggle, [&notifications, setDnd](const std::string&) -> std::string {
      setDnd(!notifications.doNotDisturb());
      return "ok\n";
    });
    ipc.bind(
        msg::notificationDndStatus,
        [&notifications](const std::string&) -> std::string { return notifications.doNotDisturb() ? "on\n" : "off\n"; },
        kHidden
    );

    ipc.bind(
        msg::focusStart, [&notifications, changed = hooks.modeChanged](const std::string& args) -> std::string {
          const auto parts = noctalia::ipc::splitWords(args);
          if (parts.empty() || parts.size() > 2) {
            return "error: focus-start requires <focus> [minutes]\n";
          }
          std::optional<std::int64_t> until;
          if (parts.size() == 2) {
            std::int64_t minutes = 0;
            const char* last = parts[1].data() + parts[1].size();
            const auto [end, ec] = std::from_chars(parts[1].data(), last, minutes);
            if (ec != std::errc{} || end != last || minutes <= 0) {
              return "error: minutes must be a positive number\n";
            }
            until = std::time(nullptr) + minutes * 60;
          }
          if (!notifications.startFocus(parts[0], until, "user")) {
            return "error: unknown focus\n";
          }
          changed();
          return "ok\n";
        }
    );
    ipc.bind(msg::focusEnd, [&notifications, changed = hooks.modeChanged](const std::string&) -> std::string {
      notifications.endFocus();
      changed();
      return "ok\n";
    });
    ipc.bind(
        msg::focusStatus,
        [&notifications](const std::string&) -> std::string {
          const auto& active = notifications.focus().active();
          if (!active.has_value()) {
            return "{\"id\":null,\"until\":null,\"held\":0}\n";
          }
          int held = 0;
          for (const auto& [app, count] : notifications.heldByApp()) {
            held += count;
          }
          const std::string until = active->untilEpochSec.has_value() ? std::to_string(*active->untilEpochSec) : "null";
          return std::format("{{\"id\":\"{}\",\"until\":{},\"held\":{}}}\n", active->focusId, until, held);
        },
        kHidden
    );
  }

  void registerLatest(IpcService& ipc, NotificationManager& notifications, const NotificationIpcHooks& hooks) {
    ipc.bind(
        msg::notificationInvokeLatest,
        [&notifications, changed = hooks.activeChanged](const std::string& args) -> std::string {
          // Without an argument this mirrors a left-click on the newest toast: its "default" action raises the source
          // app. With one, the newest notification offering that action key gets it, as if its button were pressed.
          const std::string trimmed = StringUtils::trim(args);
          const std::string key = trimmed.empty() ? "default" : trimmed;
          for (const auto& notification : std::views::reverse(notifications.all())) {
            if (key == "default" ? opensOnTap(notification) : hasAction(notification, key)) {
              if (!notifications.invokeAction(notification.id, key, true)) {
                return "error: invokeAction failed\n";
              }
              changed();
              return "ok\n";
            }
          }
          return trimmed.empty() ? "ok\n" : "error: no active notification offers " + key + "\n";
        }
    );
    ipc.bind(msg::notificationActionLatest, [&notifications](const std::string& args) -> std::string {
      const std::string key = StringUtils::trim(args);
      const Notification* notification = latestWithAction(notifications, key);
      if (notification == nullptr) {
        return "error: no active notification offers " + key + "\n";
      }
      return notifications.invokeAction(notification->id, key, true) ? "ok\n" : "error: invokeAction failed\n";
    });
    ipc.bind(msg::notificationReplyLatest, [&notifications](const std::string& args) -> std::string {
      const Notification* notification = latestWithAction(notifications, "inline-reply");
      if (notification == nullptr) {
        return "error: no active notification takes a reply\n";
      }
      return notifications.invokeInlineReply(notification->id, StringUtils::trim(args), true)
          ? "ok\n"
          : "error: invokeInlineReply failed\n";
    });
    ipc.bind(msg::notificationDismissLatest, [&notifications](const std::string&) -> std::string {
      const auto& active = notifications.all();
      if (active.empty()) {
        return "error: no active notification\n";
      }
      (void)notifications.close(active.back().id, CloseReason::Dismissed);
      return "ok\n";
    });
  }
} // namespace

void registerNotificationIpc(IpcService& ipc, NotificationManager& notifications, NotificationIpcHooks hooks) {
  registerModes(ipc, notifications, hooks);
  registerLatest(ipc, notifications, hooks);

  ipc.bind(
      msg::notificationClearActive, [&notifications, changed = hooks.activeChanged](const std::string&) -> std::string {
        std::vector<std::uint32_t> ids;
        ids.reserve(notifications.all().size());
        for (const auto& notification : notifications.all()) {
          ids.push_back(notification.id);
        }
        for (const std::uint32_t id : ids) {
          (void)notifications.close(id, CloseReason::Dismissed);
        }
        changed();
        return "ok\n";
      }
  );
  ipc.bind(
      msg::notificationClearHistory,
      [&notifications, cleared = std::move(hooks.historyCleared)](const std::string&) -> std::string {
        notifications.clearHistory();
        cleared();
        return "ok\n";
      }
  );
  ipc.bind(msg::notificationShow, [&notifications](const std::string& args) { return show(notifications, args); });
}
