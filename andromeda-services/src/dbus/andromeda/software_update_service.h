#pragma once

#include "core/timer_manager.h"
#include "dbus/andromeda/session_outdated.h"
#include "dbus/andromeda/update_run.h"
#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class SessionBus;
class StoreBusService;
class SystemBus;

namespace sdbus {
  class Error;
  class IProxy;
}

struct SoftwareUpdate {
  // system, apps or firmware.
  std::string group;
  std::string name;
  // Empty when the source does not say (Flatpak).
  std::string oldVersion;
  std::string newVersion;
  std::uint64_t sizeBytes = 0;
};

struct SoftwareUpdateNews {
  std::string title;
  std::string link;
  std::int64_t published = 0;
};

// One place updates come from: system, apps, snaps, firmware or news.
struct SoftwareUpdateSource {
  std::string name;
  // checking, ok, absent (not on this system) or failed.
  std::string state;
  std::int64_t finished = 0;
  // Of a failure: network, timeout, tool, busy or other, and the tool's own message.
  std::string reason;
  std::string message;
};

struct SoftwareUpdateHistoryEntry {
  std::int64_t time = 0;
  std::vector<SoftwareUpdate> packages;
};

// A failed call or run as it arrived: the D-Bus error name (empty for what a run reports) and the raw text.
struct SoftwareUpdateError {
  std::string name;
  std::string message;
};

enum class SoftwareUpdateChannel { Other, Stable, Early };

// An app whose newer version wants permissions that the one here does not have: it waits for the user's yes.
struct SoftwareUpdateAsk {
  std::string id;
  std::string name;
  // In the words of StoreOffer::permissions.
  std::vector<std::string> wants;
  // The user said yes, and the new version is on its way.
  bool allowed = false;
};

// How an install() goes. Done and Failed end it.
struct SoftwareInstallEvent {
  enum class Kind { Done, Failed, Asks, Resumed };
  Kind kind = Kind::Done;
  SoftwareUpdateError error;         // Failed
  std::vector<std::string> notFound; // Done: names no source has
};

// Client of org.andromeda.Update1 (session: what is available, Arch news) and org.andromeda.UpdateHelper1 (system:
// the upgrade itself, polkit-gated), and the shell's runner of flatpak. docs/system.md §1.
class SoftwareUpdateService {
public:
  using RunState = UpdateRunState;

  SoftwareUpdateService(SessionBus& session, SystemBus* system);
  ~SoftwareUpdateService();

  void setChangeCallback(std::function<void()> callback) { m_changeCallback = std::move(callback); }

  [[nodiscard]] bool available() const noexcept { return m_available; }
  [[nodiscard]] const std::vector<SoftwareUpdate>& updates() const noexcept { return m_updates; }
  // Unread Arch news, newest first.
  [[nodiscard]] const std::vector<SoftwareUpdateNews>& news() const noexcept { return m_news; }
  [[nodiscard]] bool newsBlocksSystem() const noexcept { return m_newsBlocksSystem; }
  [[nodiscard]] std::int64_t lastCheck() const noexcept { return m_lastCheck; }
  [[nodiscard]] bool checking() const noexcept { return m_checking; }
  [[nodiscard]] SoftwareUpdateChannel channel() const noexcept { return m_channel; }
  [[nodiscard]] bool changingChannel() const noexcept { return m_changingChannel; }
  [[nodiscard]] bool waitingForStable() const noexcept { return m_waitingForStable; }
  void setChannel(SoftwareUpdateChannel channel);
  // Empty until the first check.
  [[nodiscard]] const std::vector<SoftwareUpdateSource>& sources() const noexcept { return m_sources; }
  // Nullptr for a source this system does not have.
  [[nodiscard]] const SoftwareUpdateSource* source(std::string_view name) const;
  // Why the service did not take the last check request; empty when it did.
  [[nodiscard]] const std::string& checkError() const noexcept { return m_checkError; }
  // The error behind checkError(); only meaningful while that is not empty.
  [[nodiscard]] const SoftwareUpdateError& checkFailure() const noexcept { return m_checkFailure; }
  // Installed package updates from the system log, newest first.
  [[nodiscard]] const std::vector<SoftwareUpdateHistoryEntry>& history() const noexcept { return m_history; }

  [[nodiscard]] RunState runState() const noexcept { return m_run.state(); }
  [[nodiscard]] const std::string& stage() const noexcept { return m_stage; }
  [[nodiscard]] const std::string& stagePackage() const noexcept { return m_stagePackage; }
  // 0-100 within the current stage.
  [[nodiscard]] int percent() const noexcept { return m_percent; }
  [[nodiscard]] const std::string& resultMessage() const noexcept { return m_resultMessage; }
  // The error behind a Failed run; only meaningful in that state.
  [[nodiscard]] const SoftwareUpdateError& resultFailure() const noexcept { return m_resultFailure; }
  [[nodiscard]] const std::vector<std::string>& questions() const noexcept { return m_choice.questions; }
  // What installed updates, from here or from a terminal, need a restart for (session_outdated.h).
  [[nodiscard]] const session_outdated::Need& restart() const noexcept { return m_restart; }
  [[nodiscard]] bool restartNeeded() const noexcept { return static_cast<bool>(m_restart); }
  // What was updated, in one sentence; for restartNeeded().
  [[nodiscard]] std::string restartReason() const;
  // Reads that again, from files alone: no service starts. For a menu that opens long after the last load.
  void readRestart();

  // Reads the session service (D-Bus activates it); the page calls this when it opens.
  void refresh();
  void check();
  // The Check Now button: also leaves a NeedsChoice or Failed result (not the needs-system hint) for Idle.
  void checkNow();
  // False without a system bus: nothing can be installed or marked read from here.
  [[nodiscard]] bool canInstall() const noexcept { return m_helper != nullptr; }
  // Marks news up to the newest unread item as read, in the session service and in the helper (polkit).
  void markNewsRead();
  // System (helper, root) and Apps (the store, as the user) together. While a run goes on, a request waits for it. An app
  // whose newer version wants more than the one here is left out and stands in appsAsking().
  void upgrade();
  // The system alone, for a page that updates apps one by one.
  void upgradeSystem();
  // Only the Andromeda repository packages (helper, root); not gated by the Arch news.
  void upgradeAndromeda();
  // Runs the last update again, full or Andromeda-only.
  void retry() { m_lastAndromeda ? upgradeAndromeda() : upgrade(); }
  // NeedsChoice: runs the update that asked again, in its scope, with "yes" to the questions shown; the helper
  // commits only when every question the new run asks is one of these.
  void acceptAndUpgrade();
  // The full update with `packages` added. One at a time; `listener` hears how it goes, from the main loop.
  void install(std::vector<std::string> packages, std::function<void(const SoftwareInstallEvent&)> listener);
  // "Yes" to what the install asked.
  void acceptInstall();
  // Nobody wants the install any more: a waiting or asking one is dropped, a running transaction ends by itself.
  void dropInstall();

  struct FlatpakResult {
    std::vector<std::string> notFound;
    std::string error; // empty: everything found is installed
  };
  // Installs from Flathub for this user, one app after the other; `progress` comes before each one.
  void installFlatpaks(
      std::vector<std::string> ids, std::function<void(std::size_t index, std::size_t total)> progress,
      std::function<void(FlatpakResult)> done
  );
  // Ends the install; its callbacks are not called.
  void cancelFlatpaks();
  // The last run was an Andromeda-only update that needs newer system packages first.
  [[nodiscard]] bool needsSystemFirst() const noexcept {
    return m_run.state() == RunState::Failed && m_resultMessage.starts_with("needs a system update first");
  }
  // The last run failed after packages began to change.
  [[nodiscard]] bool partlyUpdated() const noexcept {
    return m_run.state() == RunState::Failed && m_resultMessage.starts_with("some packages may already be updated");
  }
  // Update lock: `then(waited)` runs at once when no system update runs, else after it finishes (at most 60 min; an
  // update that takes longer holds nothing back any more). `waiting` runs when the wait starts. One pending action: a
  // later call replaces it. Does not start the helper.
  void afterSystemUpdate(std::function<void(bool waited)> then, std::function<void()> waiting);
  [[nodiscard]] bool appsUpdating() const noexcept { return m_appsUpdating; }
  // Why apps were not updated: the store's reason (StoreJob::reason) as the name, empty after a success.
  [[nodiscard]] const SoftwareUpdateError& appsFailure() const noexcept { return m_appsFailure; }
  [[nodiscard]] const std::vector<SoftwareUpdateAsk>& appsAsking() const noexcept { return m_appsAsking; }
  // The user's yes to what one of appsAsking() wants: updates that app.
  void allowApp(const std::string& id);
  // Tonight's 02:00 run (on AC, all sessions locked): the user authenticates now; false cancels.
  void scheduleTonight(bool enable);
  [[nodiscard]] bool tonight() const noexcept { return m_tonight; }
  // What snapshots the system before an update: "snap-pac", "snapper-apt", "snapper" or empty.
  [[nodiscard]] const std::string& snapshots() const noexcept { return m_snapshots; }

private:
  void load();
  void loadHistory();
  void checkFailed(const sdbus::Error& error);
  void showCheckError(const sdbus::Error& error);
  void notify();

  SessionBus& m_session;
  SystemBus* m_system = nullptr;
  std::unique_ptr<sdbus::IProxy> m_update;
  std::unique_ptr<sdbus::IProxy> m_helper;
  NameOwnerWatch m_helperOwner;
  NameOwnerWatch m_updateOwner;
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
  std::function<void()> m_changeCallback;

  bool m_available = false;
  std::vector<SoftwareUpdate> m_updates;
  std::vector<SoftwareUpdateNews> m_news;
  bool m_newsBlocksSystem = false;
  std::int64_t m_lastCheck = 0;
  bool m_checking = false;
  SoftwareUpdateChannel m_channel = SoftwareUpdateChannel::Other;
  bool m_changingChannel = false;
  bool m_waitingForStable = false;
  std::uint64_t m_loadRevision = 0;
  std::vector<SoftwareUpdateSource> m_sources;
  std::string m_checkError;
  SoftwareUpdateError m_checkFailure;
  SoftwareUpdateError m_resultFailure;
  std::vector<SoftwareUpdateHistoryEntry> m_history;

  UpdateRun m_run;
  std::string m_stage;
  std::string m_stagePackage;
  int m_percent = 0;
  std::string m_resultMessage;
  // What a NeedsChoice run asked, and its scope (the Andromeda-only update or the full one).
  struct Choice {
    std::vector<std::string> questions;
    bool andromeda = false;
    bool install = false;
  };
  Choice m_choice;
  struct Install {
    std::vector<std::string> packages;
    std::function<void(const SoftwareInstallEvent&)> listener;
    std::vector<std::string> notFound;
    std::vector<std::string> questions;
  };
  std::optional<Install> m_install;
  void installEvent(SoftwareInstallEvent::Kind kind, SoftwareUpdateError error = {});
  struct Flatpaks;
  std::shared_ptr<Flatpaks> m_flatpaks;
  void runFlatpak(std::shared_ptr<Flatpaks> run);
  // Read again each time Update1's properties load, which it changes after any package database change.
  session_outdated::Need m_restart;
  bool m_tonight = false;
  std::string m_snapshots;
  std::function<void(bool)> m_updateWaiter;
  Timer m_updateWaitCap;
  // The running update outlasted a wait.
  bool m_updateHangs = false;
  void releaseWaiters();
  std::unique_ptr<StoreBusService> m_store;
  bool m_appsUpdating = false;
  bool m_lastAndromeda = false;
  SoftwareUpdateError m_appsFailure;
  std::vector<SoftwareUpdateAsk> m_appsAsking;

  void upgradeApps();
  void appsEnded(std::string reason, std::string message);
  void startHelper(std::optional<UpdateRequest> request);
};
