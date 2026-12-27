#pragma once

#include "config/override_value.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct Config;

struct NotificationFilter {
  std::string name;
  bool enabled = true;
  /// Case-insensitive token matched against app name (exact/substring), desktop entry, or category.
  std::string match;
  /// Optional regular expression matched against the notification summary or body.
  std::string matchContent;
  bool showToast = true;
  bool saveHistory = true;
  bool playSound = true;
  bool bypassDnd = false;
  bool allowPermanent = true;
  std::optional<std::int32_t> overrideDuration;
  /// Empty = allow low, normal, and critical. Otherwise only listed urgencies pass this filter.
  std::vector<std::string> allowedUrgencies;

  bool operator==(const NotificationFilter&) const = default;
};

[[nodiscard]] OverrideRows overrideRows(const std::vector<NotificationFilter>& filters);

// [notification.focus_trigger.<name>] (docs/focus.md §1): what turns a Focus on without the user. Without `focus` a
// table named after a Focus turns on that one.
struct FocusTrigger {
  std::string name;
  std::string focus;
  std::string kind = "schedule"; // schedule | fullscreen | screencast | output | wifi
  std::vector<std::string> days; // "sun".."sat"; empty: every day
  std::string start;             // "HH:MM", local time
  std::string end;               // "HH:MM"; at or before start: ends the next day
  std::string match;             // fullscreen app id (empty: any), output connector, or Wi-Fi SSID

  bool operator==(const FocusTrigger&) const = default;
};

// [notification.focus.<id>] (docs/focus.md §1 Focus filters): who and what may break through a Focus, and how it
// changes the desktop while it is on. The changes sit on top of the user's settings and never rewrite them.
struct FocusRules {
  std::string name;              // the Focus id
  std::string wallpaper;         // image path; empty: the user's wallpaper
  std::string scheme;            // "light" | "dark"; empty: the user's scheme
  std::vector<std::string> bars; // names of the bars that show; empty: the user's bars
  bool hideBadges = false;       // no dock unread badge for apps the Focus holds
  std::vector<std::string> apps; // desktop ids that break through
  std::string calls;             // phone calls: "everyone" | "contacts" | "nobody"; empty: everyone
  bool repeatedCalls = true;     // the same caller twice in 3 minutes breaks through
  bool timeSensitive = true;     // critical notifications and alarms break through

  bool operator==(const FocusRules&) const = default;
};

// [notification]
struct NotificationSettings {
  bool enableDaemon = true;
  bool showAppName = true;
  bool keepDismissedInHistory = true;
  int historyRetentionHours = 0;

  std::vector<NotificationFilter> filters;
  std::vector<FocusTrigger> focusTriggers;
  std::vector<FocusRules> focusFilters;

  bool operator==(const NotificationSettings&) const = default;
};

// The notification settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const NotificationSettings& notificationSettings(const Config& config);
