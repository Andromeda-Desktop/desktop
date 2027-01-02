#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct LauncherCategory {
  std::string label;
  std::string glyphName;
};

// A value a result shows at its row's end and changes there: a switch, a level or one of several choices. Progress only
// shows how far something is; Enter lists what can be done about it.
struct LauncherControl {
  enum class Kind : std::uint8_t { Switch, Level, Choice, Progress };
  Kind kind = Kind::Switch;
  bool on = false;
  double value = 0.0;
  double minValue = 0.0;
  double maxValue = 1.0;
  double step = 1.0;
  std::string text;       // a level's value ("48 px"), the label of the choice in use, or how far it is ("62%")
  bool typed = false;     // the query named `value`: Enter sets a switch or a level to it at once
  bool closes = false;    // the change reshapes the launcher itself, so it closes
  bool adjusting = false; // set by LauncherPanel while Left and Right move the level
};

struct LauncherResult {
  std::string id;
  std::string providerId; // Set by LauncherPanel after query; used for activation dispatch and usage tracking
  std::string title;
  // Optional source label for application-origin indicators and tooltips.
  std::string origin;
  std::string originGlyph;
  std::string subtitle;
  std::string glyphName;
  std::string iconName;
  std::string iconPath;
  // The app's name, for a row that stands for an app: without an icon of its own it shows its letter icon.
  std::string appName;
  // A short string drawn in the leading icon slot in place of an icon (e.g. an
  // emoji or a single symbol). When set, it replaces glyphName/iconName/iconPath.
  std::string badge;
  // A person: iconPath as a round picture, or without one this initial, in white on the colour (packed 0xRRGGBBAA).
  std::string avatarInitial;
  std::uint32_t avatarColor = 0;
  // Variants of the badge the user can pick in the preview (emoji skin tones: light .. dark).
  std::vector<std::string> variants;
  // AppProvider source desktop file path; empty for other providers.
  std::string desktopEntryPath;
  // When launching an application via AppProvider, matches DesktopAction::id (primary Exec leaves this empty).
  std::string desktopActionId;
  std::string category;
  std::string presentation;
  std::optional<std::string> query;
  double score = 0.0;
  int recentlyUsedIndex = 0; // Higher is more recent. <=0 means no record or too old.
  bool pinned = false;       // Set by LauncherPanel for launcher-owned pinned applications.
  bool suggested = false;    // Set by LauncherPanel: listed for its past use, which the user can forget.
  std::optional<LauncherControl> control;
  bool preview = false; // the provider's previewText() has something to say: the preview opens on it
};

// A direct key of an action, live while its result is selected. launcher_actions.h maps it to keys and key text.
enum class LauncherActionKey : std::uint8_t { None, Copy, QuickLook, Pin, Delete };

// One thing a result can do. A provider lists the Enter action first (id "open"), then the Ctrl+Enter action. The first
// action of a choice control holds its choices as children.
struct LauncherAction {
  std::string id;
  std::string title;
  std::string glyph;
  LauncherActionKey key = LauncherActionKey::None;
  bool danger = false;
  bool askAgain = false; // cannot be undone: runs on a second pick
  bool checked = false;  // the choice in use: a tick at the row's end
  std::vector<LauncherAction> children;
};

enum class LauncherActionOutcome : std::uint8_t {
  Ignored,  // unknown action, or it could not start
  Close,    // done: the launcher closes
  Paste,    // copied text for auto-paste: the launcher closes and pastes
  Stay,     // the launcher stays as it is, or closes through the activation done callback
  Refresh,  // the launcher stays and asks its providers again
};

[[nodiscard]] inline std::optional<LauncherResult> resultWithId(std::vector<LauncherResult> results, std::string_view id) {
  const auto it = std::ranges::find(results, id, &LauncherResult::id);
  return it == results.end() ? std::nullopt : std::optional(std::move(*it));
}
