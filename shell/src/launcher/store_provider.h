#pragma once

#include "app_catalog/desktop_entry.h"
#include "core/timer_manager.h"
#include "dbus/andromeda/store_service.h"
#include "launcher/launcher_provider.h"

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Apps this computer does not have yet, from the app store: Enter installs one, its row shows how far it is, and the
// installed app takes the row's place. A plain search lists only apps whose name was typed, or that do the work of a
// program Linux has no version of; "/store" lists everything the store finds. Until the user says yes, nothing here
// starts the store or reaches Flathub: a row asks once, and Settings keeps the answer.
class StoreProvider final : public LauncherProvider {
public:
  static constexpr std::string_view kId = "Store";
  // A plain search asks from this many letters on, and shows this many apps.
  static constexpr std::size_t kMinQuery = 3;
  static constexpr std::size_t kPlainLimit = 3;
  static constexpr std::uint32_t kStoreLimit = 50;

  struct Hooks {
    // Whether search may ask Flathub: nullopt until the user answered the question, which comes once.
    std::function<std::optional<bool>()> allowed;
    std::function<void(bool)> allow;
    // True when the name of an app in the menu, or a word of it, starts with this folded text.
    std::function<bool(const std::string& text)> starts;
    // True when the menu has this app ("org.gimp.GIMP").
    std::function<bool(const std::string& id)> installed;
    // True when the menu has an app of this name from somewhere else (Firefox from a package).
    std::function<bool(const std::string& name)> named;
    std::function<void(const std::string& id)> open;
    // Opens the app's page in the store's window; without one on this computer there is no such row.
    std::function<bool()> hasWindow;
    std::function<void(const std::string& id)> show;
    // An install that search started ended while the launcher was closed; an empty reason says it worked.
    std::function<void(const StoreApp& app, const std::string& reason)> ended;
    // installing() may say something else now.
    std::function<void()> progress;
  };

  // The installs in line and running, whoever asked for them: a search here, or the store's window.
  struct Installing {
    // The one that runs, else the first in line.
    std::string id;
    std::string name; // empty when no search here found the app
    int count = 0;
    // 0..1 over all of them; nothing while none has started.
    // In whole hundredths, the finest step anything shows.
    std::optional<float> progress;
    // cancel() can stop it: a package of the distribution goes on to its end once it runs.
    bool stops = true;

    bool operator==(const Installing&) const = default;
  };

  StoreProvider(std::unique_ptr<StoreService> store, Hooks hooks);

  [[nodiscard]] std::string_view defaultPrefix() const override { return "store"; }
  [[nodiscard]] std::string_view id() const override { return kId; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "download"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] std::optional<std::string> answeredQuery() const override { return m_answered; }
  void setResultsChangedCallback(std::function<void()> callback) override { m_onResultsChanged = std::move(callback); }
  void setControlChangedCallback(std::function<void(const std::string&)> callback) override {
    m_onControlChanged = std::move(callback);
  }

  void onLauncherOpened() override;
  void reset() override;

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override;
  void selected(const LauncherResult& result) const override;
  [[nodiscard]] std::string previewText(const LauncherResult& result) const override;
  [[nodiscard]] std::optional<LauncherControl> control(const LauncherResult& result) const override;

  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

  [[nodiscard]] std::optional<Installing> installing() const;
  void cancel(const std::string& id);
  // The app's page in the store's window, when this computer has one.
  [[nodiscard]] bool hasWindow() const { return m_hooks.hasWindow && m_hooks.hasWindow(); }
  void show(const std::string& id) const { m_hooks.show(id); }

  // `text` starts the name or one of its words; both folded for search.
  [[nodiscard]] static bool startsWord(std::string_view name, std::string_view text);
  // The app `id` of the store among the menu's entries.
  [[nodiscard]] static const DesktopEntry* entryOf(const std::vector<DesktopEntry>& entries, std::string_view id);

  // The app's own icon: the store's picture, else the name under which the installed app brings one.
  [[nodiscard]] static std::string iconOf(const StoreApp& app) { return app.icon.empty() ? app.id : app.icon; }

  // What the store's reason for a failure means for the user.
  [[nodiscard]] static std::string failureText(std::string_view reason);

private:
  void askOffer(const std::string& id) const;
  [[nodiscard]] bool allowed() const;
  // Starts the store, when that is allowed.
  void begin() const;
  void setCatalogue(const StoreCatalogue& catalogue) const;
  [[nodiscard]] static std::vector<LauncherResult> question(bool plain);
  void ask(std::string_view text) const;
  [[nodiscard]] std::vector<LauncherResult> rows(std::string_view text, bool plain) const;
  [[nodiscard]] LauncherResult row(const StoreApp& app) const;
  // The app's install in line or running.
  [[nodiscard]] const StoreJob* job(const std::string& id) const;
  [[nodiscard]] const StoreApp* find(const std::string& id) const;
  void onJobs();
  void ended(const std::string& id, const std::string& reason);
  // The menu reads the new app a moment after the store is done.
  void waitForMenu();
  void changed() const;

  std::unique_ptr<StoreService> m_store;
  Hooks m_hooks;
  std::function<void()> m_onResultsChanged;
  std::function<void(const std::string&)> m_onControlChanged;
  bool m_open = false;
  mutable bool m_asking = false;
  // The store has no list of apps yet, and why.
  mutable std::optional<std::string> m_missing;
  mutable std::optional<std::string> m_requested;
  mutable std::optional<std::string> m_answered;
  mutable std::vector<StoreApp> m_apps;
  // Installs this launcher asked for, until they end; the apps stay known after the search moved on.
  struct Started {
    StoreApp app;
    // The newest job before this one: an older failure of the same app says nothing about it.
    std::uint32_t after = 0;
  };
  std::unordered_map<std::string, Started> m_started;
  std::optional<Installing> m_told; // what the bar heard last
  // Installed a moment ago and not in the menu yet.
  std::set<std::string> m_fresh;
  // The reason an install failed, while the launcher stays open.
  std::unordered_map<std::string, std::string> m_failed;
  mutable std::unordered_map<std::string, std::optional<StoreOffer>> m_offers;
  mutable Timer m_offerDelay;
  Timer m_menuTimer;
  int m_menuTries = 0;
};
