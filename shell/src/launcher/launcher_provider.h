#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {
  inline constexpr std::array kBuiltinProviders = {std::string_view("calculator"), std::string_view("emoji"),
                                                   std::string_view("panels"),     std::string_view("session"),
                                                   std::string_view("store"),      std::string_view("wallpaper"),
                                                   std::string_view("windows")};
} // namespace launcher

// Calls `done` once with a token that lets the window it opens take focus; empty when none can be had.
using ActivationTokenRequest = std::function<void(std::function<void(const std::string& token)> done)>;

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

class LauncherProvider {
public:
  virtual ~LauncherProvider() = default;

  [[nodiscard]] virtual std::string_view prefix() const {
    return m_customPrefix.has_value() ? *m_customPrefix : defaultPrefix();
  }
  [[nodiscard]] virtual std::string_view defaultPrefix() const = 0;

  virtual void setCustomPrefix(std::optional<std::string> prefix) { m_customPrefix = std::move(prefix); }
  [[nodiscard]] virtual bool allowCustomPrefix() const { return true; }

  // Stable opaque identity. Keys usage-tracking persistence and activation dispatch,
  // so it must never change or be translated.
  [[nodiscard]] virtual std::string_view id() const = 0;
  // Localizable title shown to the user (e.g. the prefix overview). Defaults to the
  // stable id(); override to return a translated string.
  [[nodiscard]] virtual std::string displayName() const { return std::string(id()); }
  [[nodiscard]] virtual std::string_view defaultGlyphName() const { return "search"; }

  // List-only providers keep their subtitles and text results visible.
  [[nodiscard]] virtual bool supportsGrid() const { return false; }

  // Return true to opt in to usage-based score boosting. The panel will
  // record each activation and surface frequently used entries higher.
  [[nodiscard]] virtual bool trackUsage() const { return false; }

  // Return true when activate() copies text and should honor shell.launcher.auto_paste
  // after the launcher closes (calculator, emoji, copy-mode dmenu, …).
  [[nodiscard]] virtual bool supportsAutoPaste() const { return false; }
  // Whether this result is one of those: a provider of texts may also list a command.
  [[nodiscard]] virtual bool pastes(std::string_view /*resultId*/) const { return supportsAutoPaste(); }

  // Prefixed providers (non-empty prefix()) normally only respond when their prefix is typed.
  // Return true to also contribute results to the general (non-prefixed) search.
  [[nodiscard]] virtual bool includeInGlobalSearch() const {
    return m_customGlobalSearch.has_value() ? *m_customGlobalSearch : defaultIncludeInGlobalSearch();
  }
  [[nodiscard]] virtual bool defaultIncludeInGlobalSearch() const { return false; }
  virtual void setCustomIncludeInGlobalSearch(std::optional<bool> value) { m_customGlobalSearch = value; }

  [[nodiscard]] virtual std::vector<LauncherCategory> categories() const { return {}; }

  // True for providers registered dynamically (plugin-backed). The panel can drop
  // and re-add just these when the enabled plugin set changes.
  [[nodiscard]] virtual bool isDynamic() const { return false; }

  // Async providers (plugin-backed) deliver results after query() returns; the
  // panel installs this callback so the provider can ask for the current query to
  // be re-gathered when fresh results land. Synchronous providers ignore it.
  // Overrides take ownership of the callback.
  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  virtual void setResultsChangedCallback(std::function<void()> /*callback*/) {}

  // A result's control() has a new value by itself (a download goes on); only its row draws again.
  // Overrides take ownership of the callback.
  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  virtual void setControlChangedCallback(std::function<void(const std::string& id)> /*callback*/) {}

  // The query that the results of an async provider answer; nullopt for synchronous providers, whose results always
  // answer the current query. The search broker drops results that answer another query.
  [[nodiscard]] virtual std::optional<std::string> answeredQuery() const { return std::nullopt; }

  // True while an async provider is still producing results. The launcher uses
  // it to show a loading state instead of "No results found".
  [[nodiscard]] virtual bool isLoading() const { return false; }

  // The result with this id as it is now, whatever is typed; nullopt when it is gone or a later search cannot have it
  // again (an open window, a sum). A result that has one can get a nickname and a key.
  [[nodiscard]] virtual std::optional<LauncherResult> resultById(const std::string& /*id*/) const { return std::nullopt; }

  // True when the text is a place this provider opens by itself (a typed path): then only it answers.
  [[nodiscard]] virtual bool answersPlace(std::string_view /*text*/) const { return false; }

  // A few words under the name in the preview, such as the line of a file that matched. Asked while the result is
  // selected; when they come later, the results changed callback says so.
  [[nodiscard]] virtual std::string previewText(const LauncherResult& /*result*/) const { return {}; }

  // Providers can request that the open launcher input be replaced,
  // e.g. to implement autocomplete.
  // Overrides take ownership of the callback.
  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  virtual void setQueryRequestedCallback(std::function<void(std::string)> /*callback*/) {}

  // Async (plugin-backed) providers defer the launcher close until their activation
  // handler resolves: if it rewrote the query the panel stays open, otherwise the
  // provider invokes this to close it (and record usage). Arguments are the
  // activated result id and whether onActivate copied to the clipboard.
  // Overrides take ownership of the callback.
  // NOLINTNEXTLINE(performance-unnecessary-value-param)
  virtual void setActivationDoneCallback(std::function<void(std::string, bool)> /*callback*/) {}

  virtual void initialize() {}

  // Called each time the launcher panel opens, before the first query.
  virtual void onLauncherOpened() {}

  // The panel opens on this provider's results alone: load now what the first frame needs.
  virtual void loadBeforeFirstResults() {}

  // Called when the launcher panel closes. Async providers should drop any cached
  // result set so a later session doesn't briefly show the previous query's results.
  virtual void reset() {}

  // The text is still too short for the global search to ask this provider; a query may come with the next letter.
  virtual void prepare() const {}

  [[nodiscard]] virtual std::vector<LauncherResult> query(std::string_view text) const = 0;
  // Query after this provider's prefix was explicitly matched.
  [[nodiscard]] virtual std::vector<LauncherResult> queryPrefixed(std::string_view text) const { return query(text); }

  virtual bool activate(const LauncherResult& result) = 0;
  // The selection moved to `result`, of any provider: a provider may get ready to activate its own.
  virtual void selected(const LauncherResult& /*result*/) const {}
  // What `result` can do, read when its actions show. Empty: only the Enter action.
  [[nodiscard]] virtual std::vector<LauncherAction> actions(const LauncherResult& /*result*/) const { return {}; }
  // Runs an action of actions() other than the first, which is activate().
  virtual LauncherActionOutcome runAction(const LauncherResult& /*result*/, std::string_view /*actionId*/) {
    return LauncherActionOutcome::Ignored;
  }
  // `result.control` as it stands now.
  [[nodiscard]] virtual std::optional<LauncherControl> control(const LauncherResult& result) const { return result.control; }
  // Sets a switch (0 or 1) or a level; the launcher stays open. A level may change many times before endControl().
  virtual bool setControl(const LauncherResult& /*result*/, double /*value*/) { return false; }
  // The user is done with a level: keep it, or put back what it was before the first setControl().
  virtual void endControl(const LauncherResult& /*result*/, bool /*keep*/) {}
  // True when activating `result` cannot be undone (restart): the launcher asks for a second pick.
  [[nodiscard]] virtual bool asksAgain(const LauncherResult& /*result*/) const { return false; }
  // False when activating `result` brings an open window forward: the launcher zooms no new window from its icon.
  [[nodiscard]] virtual bool opensWindow(const LauncherResult& result) const { return !result.desktopEntryPath.empty(); }

private:
  std::optional<std::string> m_customPrefix;
  std::optional<bool> m_customGlobalSearch;
};
