#include "dbus/andromeda/software_update_service.h"

#include "core/log.h"
#include "dbus/andromeda/session_outdated.h"
#include "dbus/andromeda/store_service.h"
#include "dbus/session_bus.h"
#include "dbus/service_notice.h"
#include "i18n/i18n.h"
#include "dbus/system_bus.h"

#include <algorithm>
#include <array>
#include <filesystem>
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

  void markNewsFailed(const sdbus::Error& e) {
    kLog.warn("mark news read: {}", e.what());
    service_notice::actionFailed(i18n::tr("settings.pages.software-update"), i18n::tr("settings.update.news-failed"),
                                 e.getName());
  }

  void scheduleFailed(const sdbus::Error& e) {
    kLog.warn("schedule tonight: {}", e.what());
    service_notice::actionFailed(i18n::tr("settings.pages.software-update"), i18n::tr("settings.update.tonight-failed"),
                                 e.getName());
  }

  // Packages whose new version runs only after a new session or boot.
  bool needsRestart(const std::string& target) {
    static constexpr std::array kPrefixes{"linux", "mesa", "systemd", "glibc", "nvidia", "intel-ucode", "amd-ucode"};
    const std::string name = target.substr(0, target.find(' '));
    return std::ranges::any_of(kPrefixes, [&name](std::string_view prefix) {
      return name == prefix || (name.starts_with(prefix) && name[prefix.size()] == '-');
    });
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
            m_run.stopped(false);
            m_resultMessage = "the update service stopped";
            m_resultFailure = {.name = {}, .message = m_resultMessage};
            notify();
          }
          releaseWaiters();
        }
    );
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
        .call([this](bool ok, const std::string& message, const std::vector<std::string>& targets,
                     const std::vector<std::string>& questions, bool andromeda) {
          // Tonight's run may be refused before any Progress: its Finished still carries the reason.
          if (m_run.state() != RunState::Running && !m_tonight) {
            return;
          }
          m_tonight = false;
          m_resultMessage = message;
          m_resultFailure = {.name = {}, .message = message};
          m_choice = Choice{.questions = questions, .andromeda = andromeda};
          m_lastAndromeda = andromeda;
          m_run.runSeen();
          auto next = m_run.finished(ok, !questions.empty());
          // Debian packages write /run/reboot-required from their maintainer scripts; Arch has no such file.
          if (ok &&
              (std::ranges::any_of(targets, needsRestart) || std::filesystem::exists("/run/reboot-required"))) {
            m_restartNeeded = true;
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
}

SoftwareUpdateService::~SoftwareUpdateService() = default;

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
          notify();
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.warn("update history: {}", e.what());
  }
}

void SoftwareUpdateService::checkFailed(const sdbus::Error& error) {
  kLog.warn("check: {}", error.what());
  m_checking = false;
  m_checkError = service_notice::failureReason(error.getName(), error.getMessage());
  m_checkFailure = {.name = error.getName(), .message = error.getMessage()};
  notify();
}

void SoftwareUpdateService::refresh() {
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
  try {
    m_update->callMethodAsync("GetAll")
        .onInterface(kPropertiesInterface)
        .withArguments(std::string{kUpdateName})
        .uponReplyInvoke([this, alive](std::optional<sdbus::Error> error, const VariantMap& props) {
          if (alive.expired()) {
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
          try {
            const bool outdated = session_outdated::restartNeeded();
            if (outdated && !m_sessionOutdated) {
              kLog.info("system files this session runs on were updated; a restart is needed");
            }
            m_sessionOutdated = outdated;
          } catch (const std::exception& e) {
            kLog.debug("restart check: {}", e.what());
          }
          notify();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("Update1: {}", e.what());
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
  if (m_helper != nullptr && m_run.state() == RunState::NeedsChoice) {
    startHelper(m_run.request(
        {.scope = m_choice.andromeda ? UpdateScope::Andromeda : UpdateScope::All, .accepted = m_choice.questions}
    ));
  }
}

void SoftwareUpdateService::startHelper(std::optional<UpdateRequest> request) {
  if (!request) {
    return;
  }
  m_lastAndromeda = request->scope == UpdateScope::Andromeda;
  m_stage.clear();
  m_stagePackage.clear();
  m_percent = 0;
  m_resultMessage.clear();
  m_choice = {};
  notify();
  const std::weak_ptr<int> alive = m_lifetimeToken;
  const auto stopped = [this](const sdbus::Error& error) {
    const bool cancelled = service_notice::cancelled(error.getName());
    m_run.stopped(cancelled);
    m_resultMessage = cancelled ? std::string() : service_notice::failureReason(error.getName(), error.getMessage());
    m_resultFailure = {.name = error.getName(), .message = error.getMessage()};
    notify();
  };
  try {
    // The reply comes after the polkit prompt; progress and the result follow as signals.
    const bool andromeda = request->scope == UpdateScope::Andromeda;
    const char* method =
        !request->accepted.empty() ? "UpgradeAccepting" : (andromeda ? "UpgradeAndromeda" : "Upgrade");
    auto call = m_helper->callMethodAsync(method);
    call.onInterface(kHelperName);
    if (!request->accepted.empty()) {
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
          if (error.has_value() || !value.get<bool>()) {
            then(false);
            return;
          }
          m_run.runSeen();
          m_updateWaiter = then;
          // A hung transaction must not keep the session from ending forever.
          m_updateWaitCap.start(std::chrono::minutes(60), [this] { releaseWaiters(); });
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
  if (auto waiter = std::exchange(m_updateWaiter, nullptr)) {
    waiter(true);
  }
}

void SoftwareUpdateService::notify() {
  if (m_changeCallback) {
    m_changeCallback();
  }
}
