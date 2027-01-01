#include "dbus/andromeda/software_update_service.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/andromeda/store_service.h"
#include "dbus/session_bus.h"
#include "dbus/service_notice.h"
#include "i18n/i18n.h"
#include "dbus/system_bus.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <string_view>
#include <utility>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>

namespace {

  constexpr Logger kLog("software-update");
  const sdbus::ServiceName kUpdateService{"org.andromeda.Update1"};
  const sdbus::ObjectPath kUpdatePath{"/org/andromeda/Update1"};
  constexpr auto kUpdateName = "org.andromeda.Update1";
  const sdbus::ServiceName kHelperService{"org.andromeda.UpdateHelper1"};
  const sdbus::ObjectPath kHelperPath{"/org/andromeda/UpdateHelper1"};
  constexpr auto kHelperName = "org.andromeda.UpdateHelper1";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";

  using VariantMap = std::map<std::string, sdbus::Variant>;
  using UpdateRow = sdbus::Struct<std::string, std::string, std::string, std::string, std::uint64_t>;
  using SourceRow = sdbus::Struct<std::string, std::string, std::int64_t, std::string, std::string>;
  using HistoryRow =
      sdbus::Struct<std::int64_t, std::vector<sdbus::Struct<std::string, std::string, std::string>>>;
  using NewsRow = sdbus::Struct<std::string, std::string, std::int64_t>;

  SoftwareUpdateChannel updateChannel(std::string_view value) {
    if (value == "stable") {
      return SoftwareUpdateChannel::Stable;
    }
    if (value == "early") {
      return SoftwareUpdateChannel::Early;
    }
    return SoftwareUpdateChannel::Other;
  }

  void markNewsFailed(const sdbus::Error& e) {
    kLog.warn("mark news read: {}", e.what());
    service_notice::actionFailed(i18n::tr("settings.parts.software-update"), i18n::tr("settings.update.news-failed"),
                                 NoticeTarget::SettingsPage{"software-update"}, e.getName());
  }

  void scheduleFailed(const sdbus::Error& e) {
    kLog.warn("schedule tonight: {}", e.what());
    service_notice::actionFailed(i18n::tr("settings.parts.software-update"), i18n::tr("settings.update.tonight-failed"),
                                 NoticeTarget::SettingsPage{"software-update"}, e.getName());
  }

} // namespace

SoftwareUpdateService::SoftwareUpdateService(SessionBus& session, SystemBus* system)
    : m_session(session), m_system(system) {
  m_update = sdbus::createProxy(m_session.connection(), kUpdateService, kUpdatePath);
  m_update->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](const std::string& iface, const VariantMap& changed, const std::vector<std::string>& invalidated) {
        if (iface != kUpdateName) {
          return;
        }
        if (!changed.empty() || !invalidated.empty()) {
          load();
        }
      });
  m_updateOwner = NameOwnerWatch::changes(
      m_session.connection(), kUpdateName,
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& /*newOwner*/) {
        // Check has answered long ago, so nothing else says that the check ended with its service.
        if (!oldOwner.empty() && m_checking) {
          checkFailed(
              sdbus::Error{sdbus::Error::Name{"org.freedesktop.DBus.Error.NoReply"}, "the update service stopped"}
          );
        }
      }
  );
  if (m_system != nullptr) {
    m_helper = sdbus::createProxy(m_system->connection(), kHelperService, kHelperPath);
    m_helperOwner = NameOwnerWatch::changes(
        m_system->connection(), kHelperName,
        [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& owner) {
          if (!owner.empty()) {
            return;
          }
          // The helper exited (crash, kill) while our upgrade ran: no Finished will come.
          if (m_run.state() == RunState::Running) {
            const bool install = m_run.runningScope() == UpdateScope::Install;
            auto next = m_run.stopped(false);
            m_resultMessage = "the update service stopped";
            m_resultFailure = {.name = {}, .message = m_resultMessage};
            notify();
            if (install) {
              installEvent(SoftwareInstallEvent::Kind::Failed, m_resultFailure);
            }
            startHelper(std::move(next));
          }
          releaseWaiters();
        }
    );
    m_helper->uponSignal("NotFound")
        .onInterface(kHelperName)
        .call([this](const std::vector<std::string>& names) {
          if (m_install && m_run.runningScope() == UpdateScope::Install) {
            m_install->notFound = names;
          }
        });
    m_helper->uponSignal("Progress")
        .onInterface(kHelperName)
        .call([this](const std::string& stage, int percent, const std::string& package) {
          m_run.runSeen();
          m_stage = stage;
          m_percent = std::clamp(percent, 0, 100);
          m_stagePackage = package;
          notify();
        });
    m_helper->uponSignal("Finished")
        .onInterface(kHelperName)
        .call([this](bool ok, const std::string& message, const std::vector<std::string>& /*targets*/,
                     const std::vector<std::string>& questions, bool andromeda) {
          // Tonight's run may be refused before any Progress: its Finished still carries the reason.
          if (m_run.state() != RunState::Running && !m_tonight) {
            return;
          }
          m_tonight = false;
          m_resultMessage = message;
          m_resultFailure = {.name = {}, .message = message};
          m_lastAndromeda = andromeda;
          m_run.runSeen();
          const bool install = m_run.runningScope() == UpdateScope::Install && m_install.has_value();
          m_choice = Choice{.questions = questions, .andromeda = andromeda, .install = install};
          if (install) {
            m_install->questions = questions;
          }
          auto next = m_run.finished(ok, !questions.empty());
          readRestart();
          if (install) {
            installEvent(
                !questions.empty() ? SoftwareInstallEvent::Kind::Asks
                    : ok           ? SoftwareInstallEvent::Kind::Done
                                   : SoftwareInstallEvent::Kind::Failed,
                m_resultFailure
            );
          }
          if (next) {
            startHelper(std::move(next));
            return;
          }
          releaseWaiters();
          notify();
          if (ok) {
            loadHistory();
            check();
          }
        });
  }
  readRestart();
}

SoftwareUpdateService::~SoftwareUpdateService() = default;

std::string SoftwareUpdateService::restartReason() const {
  return i18n::tr(
      m_restart.andromeda && m_restart.system ? "settings.update.restart-both"
          : m_restart.andromeda               ? "settings.update.restart-andromeda"
                                              : "settings.update.restart-system"
  );
}

void SoftwareUpdateService::readRestart() {
  session_outdated::Need need;
  try {
    need = session_outdated::restartNeed();
  } catch (const std::exception& e) {
    kLog.debug("restart check: {}", e.what());
  }
  if (!need.system) {
    // The log names what leaves no file to compare.
    const std::int64_t booted = session_outdated::bootTime();
    need.system = booted > 0 && std::ranges::any_of(m_history, [booted](const SoftwareUpdateHistoryEntry& entry) {
      return entry.time > booted && std::ranges::any_of(entry.packages, [](const SoftwareUpdate& package) {
        return session_outdated::needsBoot(package.name);
      });
    });
  }
  if (need && need != m_restart) {
    kLog.info("installed updates need a restart:{}{}", need.andromeda ? " Andromeda" : "", need.system ? " system" : "");
  }
  m_restart = need;
}

const SoftwareUpdateSource* SoftwareUpdateService::source(std::string_view name) const {
  const auto it = std::ranges::find(m_sources, name, &SoftwareUpdateSource::name);
  return it != m_sources.end() && it->state != "absent" ? &*it : nullptr;
}

void SoftwareUpdateService::loadHistory() {
  const std::weak_ptr<int> alive = m_lifetimeToken;
  try {
    m_update->callMethodAsync("History").onInterface(kUpdateName).uponReplyInvoke(
        [this, alive](std::optional<sdbus::Error> error, const std::vector<HistoryRow>& rows) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.warn("update history: {}", error->what());
            return;
          }
          m_history.clear();
          for (const auto& row : rows) {
            auto& entry = m_history.emplace_back();
            entry.time = row.get<0>();
            for (const auto& package : row.get<1>()) {
              entry.packages.push_back({.group = "system", .name = package.get<0>(), .oldVersion = package.get<1>(),
                                        .newVersion = package.get<2>()});
            }
          }
          readRestart();
          notify();
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.warn("update history: {}", e.what());
  }
}

void SoftwareUpdateService::checkFailed(const sdbus::Error& error) {
  m_checking = false;
  showCheckError(error);
}

void SoftwareUpdateService::showCheckError(const sdbus::Error& error) {
  kLog.warn("Update1: {}", error.what());
  m_checkError = service_notice::failureReason(error.getName(), error.getMessage());
  m_checkFailure = {.name = error.getName(), .message = error.getMessage()};
  notify();
}

void SoftwareUpdateService::refresh() {
  readRestart();
  load();
  loadHistory();
  const std::weak_ptr<int> checkAlive = m_lifetimeToken;
  try {
    m_update->callMethodAsync("CheckIfOld").onInterface(kUpdateName).uponReplyInvoke(
        [this, checkAlive](std::optional<sdbus::Error> error) {
          if (checkAlive.expired() || !error.has_value()) {
            return;
          }
          // The service of an older package still runs until the next login; Check works there too.
          if (error->getName() == "org.freedesktop.DBus.Error.UnknownMethod") {
            kLog.info("the running update service has no CheckIfOld");
            return;
          }
          checkFailed(*error);
        }
    );
  } catch (const sdbus::Error& e) {
    checkFailed(e);
  }
  if (m_helper == nullptr) {
    return;
  }
  const std::weak_ptr<int> alive = m_lifetimeToken;
  try {
    // An upgrade another client (or tonight's timer) started is shown as running; its signals follow.
    m_helper->callMethodAsync("GetAll").onInterface(kPropertiesInterface).withArguments(std::string{kHelperName}).uponReplyInvoke(
        [this, alive](std::optional<sdbus::Error> error, const VariantMap& props) {
          if (alive.expired() || error.has_value()) {
            return;
          }
          const auto prop = [&props](const char* name) {
            const auto it = props.find(name);
            return it != props.end() && it->second.get<bool>();
          };
          const bool running = prop("Running");
          if (const auto it = props.find("Snapshots"); it != props.end()) {
            m_snapshots = it->second.get<std::string>();
          }
          if (prop("Tonight") != m_tonight) {
            m_tonight = !m_tonight;
            notify();
          }
          if (running && m_run.state() != RunState::Running) {
            m_run.runSeen();
            m_stage.clear();
            notify();
          }
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.debug("helper Running: {}", e.what());
  }
}

void SoftwareUpdateService::load() {
  const std::weak_ptr<int> alive = m_lifetimeToken;
  const std::uint64_t revision = ++m_loadRevision;
  try {
    m_update->callMethodAsync("GetAll")
        .onInterface(kPropertiesInterface)
        .withArguments(std::string{kUpdateName})
        .uponReplyInvoke([this, alive, revision](std::optional<sdbus::Error> error, const VariantMap& props) {
          if (alive.expired() || revision != m_loadRevision) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("Update1 not available: {}", error->what());
            m_available = false;
            notify();
            return;
          }
          m_available = true;
          try {
            if (!m_changingChannel) {
              const auto channel = props.find("Channel");
              const auto waiting = props.find("WaitingForStable");
              m_channel = channel == props.end() ? SoftwareUpdateChannel::Other
                                                 : updateChannel(channel->second.get<std::string>());
              m_waitingForStable = waiting != props.end() && waiting->second.get<bool>();
            }
            m_updates.clear();
            for (const auto& row : props.at("Updates").get<std::vector<UpdateRow>>()) {
              m_updates.push_back({row.get<0>(), row.get<1>(), row.get<2>(), row.get<3>(), row.get<4>()});
            }
            m_news.clear();
            for (const auto& row : props.at("News").get<std::vector<NewsRow>>()) {
              m_news.push_back({row.get<0>(), row.get<1>(), row.get<2>()});
            }
            std::ranges::sort(m_news, std::ranges::greater{}, &SoftwareUpdateNews::published);
            m_newsBlocksSystem = props.at("NewsBlocksSystem").get<bool>();
            m_lastCheck = props.at("LastCheck").get<std::int64_t>();
            m_checking = props.at("Checking").get<bool>();
            // An app that got its new version elsewhere, such as in the store, asks no more.
            std::erase_if(m_appsAsking, [this](const SoftwareUpdateAsk& ask) {
              return !m_checking && !ask.allowed && std::ranges::none_of(m_updates, [&ask](const SoftwareUpdate& update) {
                return update.group == "apps" && update.name == ask.id;
              });
            });
            m_sources.clear();
            if (const auto it = props.find("Sources"); it != props.end()) {
              for (const auto& row : it->second.get<std::vector<SourceRow>>()) {
                m_sources.push_back({row.get<0>(), row.get<1>(), row.get<2>(), row.get<3>(), row.get<4>()});
              }
            }
          } catch (const std::exception& e) {
            kLog.warn("Update1 properties: {}", e.what());
          }
          // Update1 reloads after any package database change, so an update run outside Settings lands here too.
          readRestart();
          notify();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("Update1: {}", e.what());
  }
}

void SoftwareUpdateService::setChannel(SoftwareUpdateChannel channel) {
  if (m_helper == nullptr || m_changingChannel || m_channel == SoftwareUpdateChannel::Other || channel == m_channel) {
    return;
  }
  const char* name = nullptr;
  switch (channel) {
  case SoftwareUpdateChannel::Other:
    return;
  case SoftwareUpdateChannel::Stable:
    name = "stable";
    break;
  case SoftwareUpdateChannel::Early:
    name = "early";
    break;
  }
  m_changingChannel = true;
  m_checkError.clear();
  notify();
  const std::weak_ptr<int> alive = m_lifetimeToken;
  const auto finished = [this, alive, channel](std::optional<sdbus::Error> error) {
    if (alive.expired()) {
      return;
    }
    ++m_loadRevision;
    m_changingChannel = false;
    if (error) {
      showCheckError(*error);
      return;
    }
    m_channel = channel;
    m_waitingForStable = false;
    notify();
    load();
  };
  try {
    m_helper->callMethodAsync("SetChannel")
        .onInterface(kHelperName)
        .withArguments(std::string{name})
        .withTimeout(std::chrono::minutes(5))
        .uponReplyInvoke(finished);
  } catch (const sdbus::Error& e) {
    finished(e);
  }
}

void SoftwareUpdateService::check() {
  // The page answers the press at once; the service's own state follows.
  m_checking = true;
  m_checkError.clear();
  notify();
  const std::weak_ptr<int> alive = m_lifetimeToken;
  try {
    m_update->callMethodAsync("Check").onInterface(kUpdateName).uponReplyInvoke(
        [this, alive](std::optional<sdbus::Error> error) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            checkFailed(*error);
            return;
          }
          load();
        }
    );
  } catch (const sdbus::Error& e) {
    checkFailed(e);
  }
}

void SoftwareUpdateService::checkNow() {
  if (m_run.state() == RunState::NeedsChoice || (m_run.state() == RunState::Failed && !needsSystemFirst())) {
    m_run.dismiss();
    m_resultMessage.clear();
    m_choice = {};
    notify();
  }
  check();
}

void SoftwareUpdateService::markNewsRead() {
  if (m_news.empty()) {
    return;
  }
  const std::int64_t until = m_news.front().published;
  const std::weak_ptr<int> alive = m_lifetimeToken;
  try {
    // The helper's token gates Upgrade (root); the session token gates what the page shows. Helper first: if the
    // user cancels the polkit prompt, the page keeps showing the news.
    if (m_helper == nullptr) {
      return;
    }
    m_helper->callMethodAsync("MarkNewsRead")
        .onInterface(kHelperName)
        .withArguments(until)
        .withTimeout(std::chrono::minutes(5))
        .uponReplyInvoke([this, alive, until](std::optional<sdbus::Error> error) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            markNewsFailed(*error);
            return;
          }
          try {
            m_update->callMethodAsync("MarkNewsRead")
                .onInterface(kUpdateName)
                .withArguments(until)
                .uponReplyInvoke([this, alive](std::optional<sdbus::Error> sessionError) {
                  if (alive.expired()) {
                    return;
                  }
                  if (sessionError.has_value()) {
                    markNewsFailed(*sessionError);
                  }
                  load();
                });
          } catch (const sdbus::Error& e) {
            markNewsFailed(e);
          }
        });
  } catch (const sdbus::Error& e) {
    markNewsFailed(e);
  }
}

void SoftwareUpdateService::upgradeApps() {
  const bool apps = std::ranges::any_of(m_updates, [](const SoftwareUpdate& u) { return u.group == "apps"; });
  if (!apps || m_appsUpdating) {
    return;
  }
  m_appsUpdating = true;
  m_appsFailure = {};
  std::erase_if(m_appsAsking, [](const SoftwareUpdateAsk& ask) { return !ask.allowed; });
  if (m_store == nullptr) {
    m_store = std::make_unique<StoreBusService>(m_session);
  }
  // The store tells which newer version wants more than the one here; `flatpak update` would take them all.
  m_store->updates([this](std::optional<StoreUpdates> found, std::string reason) {
    if (!found.has_value()) {
      appsEnded(std::move(reason), {});
      return;
    }
    std::vector<StoreBusService::Accepted> plain;
    for (StoreUpdate& update : found->apps) {
      const std::string& id = update.app.id;
      if (update.kept || std::ranges::contains(m_appsAsking, id, &SoftwareUpdateAsk::id)) {
        continue;
      }
      if (update.wants.empty()) {
        plain.emplace_back(id, std::vector<std::string>{});
      } else {
        m_appsAsking.push_back({.id = id, .name = update.app.name.empty() ? id : update.app.name,
                                .wants = std::move(update.wants)});
      }
    }
    m_store->updateAll(plain, found->sharedParts > 0, [this](std::string why, std::string message) {
      appsEnded(std::move(why), std::move(message));
    });
  });
  notify();
}

void SoftwareUpdateService::appsEnded(std::string reason, std::string message) {
  m_appsUpdating = false;
  m_appsFailure = {.name = std::move(reason), .message = std::move(message)};
  check();
}

void SoftwareUpdateService::allowApp(const std::string& id) {
  const auto ask = std::ranges::find(m_appsAsking, id, &SoftwareUpdateAsk::id);
  if (ask == m_appsAsking.end() || ask->allowed) {
    return;
  }
  ask->allowed = true;
  m_appsFailure = {};
  m_store->updateAll({{id, ask->wants}}, false, [this, id](std::string reason, std::string message) {
    // "permissions": a version came meanwhile that wants more than the user saw, so ask again.
    if (reason.empty() || reason == "permissions") {
      std::erase_if(m_appsAsking, [&id](const SoftwareUpdateAsk& row) { return row.id == id; });
      if (!reason.empty()) {
        upgradeApps();
        return;
      }
    } else if (const auto row = std::ranges::find(m_appsAsking, id, &SoftwareUpdateAsk::id); row != m_appsAsking.end()) {
      row->allowed = false;
      m_appsFailure = {.name = std::move(reason), .message = std::move(message)};
    }
    check();
  });
  notify();
}

void SoftwareUpdateService::upgrade() {
  if (m_helper == nullptr) {
    return;
  }
  upgradeApps();
  startHelper(m_run.request({.scope = UpdateScope::All}));
}

void SoftwareUpdateService::upgradeSystem() {
  if (m_helper != nullptr) {
    startHelper(m_run.request({.scope = UpdateScope::All}));
  }
}

void SoftwareUpdateService::upgradeAndromeda() {
  if (m_helper == nullptr) {
    return;
  }
  startHelper(m_run.request({.scope = UpdateScope::Andromeda}));
}

void SoftwareUpdateService::acceptAndUpgrade() {
  if (m_helper == nullptr || m_run.state() != RunState::NeedsChoice) {
    return;
  }
  if (m_choice.install && m_install) {
    acceptInstall();
    return;
  }
  startHelper(m_run.request(
      {.scope = m_choice.andromeda ? UpdateScope::Andromeda : UpdateScope::All, .accepted = m_choice.questions}
  ));
}

void SoftwareUpdateService::install(
    std::vector<std::string> packages, std::function<void(const SoftwareInstallEvent&)> listener
) {
  m_install = Install{.packages = packages, .listener = std::move(listener), .notFound = {}, .questions = {}};
  if (m_helper == nullptr) {
    installEvent(SoftwareInstallEvent::Kind::Failed, {.name = "org.freedesktop.DBus.Error.ServiceUnknown"});
    return;
  }
  startHelper(m_run.request({.scope = UpdateScope::Install, .accepted = {}, .packages = std::move(packages)}));
  notify();
}

void SoftwareUpdateService::acceptInstall() {
  if (m_helper == nullptr || !m_install || m_install->questions.empty()) {
    return;
  }
  UpdateRequest request{
      .scope = UpdateScope::Install,
      .accepted = std::exchange(m_install->questions, {}),
      .packages = m_install->packages,
  };
  installEvent(SoftwareInstallEvent::Kind::Resumed);
  startHelper(m_run.request(std::move(request)));
  notify();
}

void SoftwareUpdateService::dropInstall() {
  m_install.reset();
  m_run.unqueueInstall();
  if (m_choice.install && m_run.state() == RunState::NeedsChoice) {
    m_run.dismiss();
    m_resultMessage.clear();
    m_choice = {};
  }
  notify();
}

void SoftwareUpdateService::installEvent(SoftwareInstallEvent::Kind kind, SoftwareUpdateError error) {
  if (!m_install) {
    return;
  }
  SoftwareInstallEvent event{.kind = kind, .error = std::move(error), .notFound = m_install->notFound};
  auto listener = m_install->listener;
  if (kind == SoftwareInstallEvent::Kind::Done || kind == SoftwareInstallEvent::Kind::Failed) {
    m_install.reset();
  }
  // Deferred: a listener may start the next install.
  DeferredCall::callLater([listener = std::move(listener), event = std::move(event)] { listener(event); });
}

struct SoftwareUpdateService::Flatpaks {
  std::vector<std::string> ids;
  // The next app; empty before the remote is there.
  std::optional<std::size_t> next;
  std::function<void(std::size_t, std::size_t)> progress;
  std::function<void(FlatpakResult)> done;
  FlatpakResult result;
  std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
};

void SoftwareUpdateService::installFlatpaks(
    std::vector<std::string> ids, std::function<void(std::size_t index, std::size_t total)> progress,
    std::function<void(FlatpakResult)> done
) {
  cancelFlatpaks();
  m_flatpaks = std::make_shared<Flatpaks>();
  m_flatpaks->ids = std::move(ids);
  m_flatpaks->progress = std::move(progress);
  m_flatpaks->done = std::move(done);
  runFlatpak(m_flatpaks);
}

void SoftwareUpdateService::cancelFlatpaks() {
  if (auto run = std::exchange(m_flatpaks, nullptr)) {
    run->cancel->store(true);
  }
}

void SoftwareUpdateService::runFlatpak(std::shared_ptr<Flatpaks> run) {
  const std::weak_ptr<int> alive = m_lifetimeToken;
  const auto finish = [this](const std::shared_ptr<Flatpaks>& finished) {
    m_flatpaks.reset();
    finished->done(std::move(finished->result));
    check();
  };
  if (run->next == run->ids.size()) {
    DeferredCall::callLater([this, alive, run, finish] {
      if (!alive.expired() && !run->cancel->load()) {
        finish(run);
      }
    });
    return;
  }
  std::vector<std::string> args{"flatpak"};
  if (!run->next.has_value()) {
    args.insert(
        args.end(),
        {"remote-add", "--user", "--if-not-exists", "flathub", "https://dl.flathub.org/repo/flathub.flatpakrepo"}
    );
  } else {
    // After "--" an app's name is never read as an option.
    args.insert(args.end(), {"install", "--user", "--noninteractive", "-y", "--", "flathub", run->ids[*run->next]});
    if (run->progress) {
      run->progress(*run->next, run->ids.size());
    }
  }
  const bool started = process::runAsync(
      args,
      process::RunCallbacks{
          .onExit =
              [this, alive, run, finish](process::RunResult result) {
                DeferredCall::callLater([this, alive, run, finish, result = std::move(result)] {
                  if (alive.expired() || run->cancel->load()) {
                    return;
                  }
                  std::string_view text = result.err.empty() ? result.out : result.err;
                  if (!result && run->next.has_value() && text.contains("Nothing matches")) {
                    run->result.notFound.push_back(run->ids[*run->next]);
                  } else if (!result) {
                    while (!text.empty() && text.back() == '\n') {
                      text.remove_suffix(1);
                    }
                    run->result.error = result.timedOut || text.empty()
                        ? std::string("flatpak failed")
                        : std::string(text.substr(text.rfind('\n') + 1));
                    finish(run);
                    return;
                  }
                  run->next = run->next.has_value() ? *run->next + 1 : 0;
                  runFlatpak(run);
                });
              },
      },
      process::RunOptions{
          .timeout = std::chrono::minutes(30),
          .maxOutputBytes = 16 * 1024,
          .cancel = run->cancel,
          .env = {{.name = "LC_ALL", .value = "C"}},
      }
  );
  if (!started) {
    run->result.error = "flatpak could not start";
    DeferredCall::callLater([this, alive, run, finish] {
      if (!alive.expired() && !run->cancel->load()) {
        finish(run);
      }
    });
  }
}

void SoftwareUpdateService::startHelper(std::optional<UpdateRequest> request) {
  if (!request) {
    return;
  }
  const bool install = request->scope == UpdateScope::Install;
  m_lastAndromeda = request->scope == UpdateScope::Andromeda;
  if (install && m_install) {
    m_install->notFound.clear();
  }
  m_stage.clear();
  m_stagePackage.clear();
  m_percent = 0;
  m_resultMessage.clear();
  m_choice = {};
  notify();
  const std::weak_ptr<int> alive = m_lifetimeToken;
  const auto stopped = [this, install](const sdbus::Error& error) {
    const bool cancelled = service_notice::cancelled(error.getName());
    auto next = m_run.stopped(cancelled);
    m_resultMessage = cancelled ? std::string() : service_notice::failureReason(error.getName(), error.getMessage());
    m_resultFailure = {.name = error.getName(), .message = error.getMessage()};
    notify();
    if (install) {
      installEvent(SoftwareInstallEvent::Kind::Failed, m_resultFailure);
    }
    startHelper(std::move(next));
  };
  try {
    // The reply comes after the polkit prompt; progress and the result follow as signals.
    const bool andromeda = request->scope == UpdateScope::Andromeda;
    const char* method = install           ? "Install"
        : !request->accepted.empty() ? "UpgradeAccepting"
        : andromeda                  ? "UpgradeAndromeda"
                                     : "Upgrade";
    auto call = m_helper->callMethodAsync(method);
    call.onInterface(kHelperName);
    if (install) {
      call.withArguments(request->packages, request->accepted);
    } else if (!request->accepted.empty()) {
      call.withArguments(andromeda, request->accepted);
    } else if (!andromeda) {
      call.withArguments(false);
    }
    call.withTimeout(std::chrono::minutes(5))
        .uponReplyInvoke([stopped, alive](std::optional<sdbus::Error> error) {
          if (!alive.expired() && error) {
            stopped(*error);
          }
        });
  } catch (const sdbus::Error& e) {
    stopped(e);
  }
}

void SoftwareUpdateService::scheduleTonight(bool enable) {
  if (m_helper == nullptr) {
    return;
  }
  const std::weak_ptr<int> alive = m_lifetimeToken;
  try {
    m_helper->callMethodAsync("ScheduleTonight")
        .onInterface(kHelperName)
        .withArguments(enable)
        .withTimeout(std::chrono::minutes(5))
        .uponReplyInvoke([this, alive, enable](std::optional<sdbus::Error> error) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            scheduleFailed(*error);
            return;
          }
          m_tonight = enable;
          notify();
        });
  } catch (const sdbus::Error& e) {
    scheduleFailed(e);
  }
}

void SoftwareUpdateService::afterSystemUpdate(std::function<void(bool waited)> then, std::function<void()> waiting) {
  if (m_helper == nullptr || m_system == nullptr || !m_system->nameHasOwner(kHelperName)) {
    then(false);
    return;
  }
  const std::weak_ptr<int> alive = m_lifetimeToken;
  try {
    m_helper->getPropertyAsync("Running").onInterface(kHelperName).uponReplyInvoke(
        [this, alive, then = std::move(then), waiting = std::move(waiting)](
            std::optional<sdbus::Error> error, const sdbus::Variant& value
        ) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value() || !value.get<bool>() || m_updateHangs) {
            then(false);
            return;
          }
          m_run.runSeen();
          m_updateWaiter = then;
          // A hung transaction must not keep the session from ending forever.
          m_updateWaitCap.start(std::chrono::minutes(60), [this] {
            releaseWaiters();
            m_updateHangs = true;
          });
          if (waiting) {
            waiting();
          }
          notify();
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.warn("update lock: {}", e.what());
    then(false);
  }
}

void SoftwareUpdateService::releaseWaiters() {
  m_updateWaitCap.stop();
  m_updateHangs = false;
  if (auto waiter = std::exchange(m_updateWaiter, nullptr)) {
    waiter(true);
  }
}

void SoftwareUpdateService::notify() {
  if (m_changeCallback) {
    m_changeCallback();
  }
}
