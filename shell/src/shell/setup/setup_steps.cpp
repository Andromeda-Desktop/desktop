#include "shell/setup/setup_steps.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/locale/locale_service.h"
#include "dbus/system_bus.h"
#include "dbus/timedate/timedate_service.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "protocols/setup_layer.h"
#include "shell/setup/setup_words.h"

#include <algorithm>
#include <filesystem>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <utility>

namespace setup {
  namespace {

    constexpr Logger kLog("setup");
    // The helper takes this many names in one call.
    constexpr std::size_t kNamesPerRun = 500;
    constexpr std::string_view kNoUpdates = "org.freedesktop.DBus.Error.ServiceUnknown: no update service";

    std::string joined(const std::vector<std::string>& names) {
      std::string out;
      for (const std::string& name : names) {
        out += (out.empty() ? "" : ", ") + name;
      }
      return out;
    }

  } // namespace

  bool hasPacman() { return std::filesystem::exists("/usr/bin/pacman"); }

  Steps::Steps(Host host, NotificationManager& notifications)
      : m_host(std::move(host)), m_notifications(notifications) {}

  Steps::~Steps() = default;

  SoftwareUpdateService* Steps::updates() const { return m_host.updates ? m_host.updates() : nullptr; }

  void Steps::updatesChanged() {
    const Step* step = m_model.current();
    if (step != nullptr && step->id == StepId::Packages) {
      m_host.changed();
    }
  }

  void Steps::copyNames() {
    const Step* step = m_model.current();
    if (step == nullptr || !m_host.copy) {
      return;
    }
    std::string line;
    for (const std::string& name : step->names) {
      line += (line.empty() ? "" : " ") + name;
    }
    m_host.copy(line);
  }

  void Steps::read() {
    // Without a setup in use there is nothing to ask about.
    std::error_code error;
    const std::filesystem::path link = setup_layer::file("shell").parent_path();
    if (link.empty() || !std::filesystem::is_symlink(link, error)) {
      apply(m_model.read(std::nullopt));
      return;
    }
    m_client.list([this](Result<std::vector<Entry>> entries) {
      if (!entries.has_value()) {
        kLog.warn("cannot list the setups: {}", entries.error().message);
        return;
      }
      // A setup that waits to be kept brings its own steps with the answer.
      if (std::ranges::contains(*entries, State::Switched, &Entry::state)) {
        return;
      }
      const Entry* newest = nullptr;
      for (const Entry& entry : *entries) {
        if (entry.pending && (newest == nullptr || entry.number > newest->number)) {
          newest = &entry;
        }
      }
      if (newest == nullptr) {
        apply(m_model.read(std::nullopt));
        return;
      }
      m_client.steps(newest->number, [this](Result<StepList> list) {
        if (!list.has_value()) {
          kLog.warn("cannot list the steps: {}", list.error().message);
          return;
        }
        apply(m_model.read(std::move(*list)));
      });
    });
  }

  void Steps::apply(const RunnerEffect& effect) {
    switch (effect.kind) {
    case RunnerEffect::Kind::None:
      break;
    case RunnerEffect::Kind::Mark:
      m_client.step(m_model.list().number, effect.id, StepPhase::Running, {}, [this](Result<StepList> result) {
        apply(m_model.marked(std::move(result)));
      });
      break;
    case RunnerEffect::Kind::Run:
      run(effect.id);
      break;
    case RunnerEffect::Kind::Answer:
      if (SoftwareUpdateService* service = updates(); service != nullptr) {
        service->acceptInstall();
      }
      break;
    case RunnerEffect::Kind::Record:
      drop(effect.id);
      m_client.step(m_model.list().number, effect.id, effect.to, effect.message, [this](Result<StepList> result) {
        apply(m_model.recorded(std::move(result)));
      });
      break;
    case RunnerEffect::Kind::Read:
      read();
      break;
    case RunnerEffect::Kind::Resync:
      m_client.steps(m_model.list().number, [this](Result<StepList> list) {
        apply(m_model.resynced(std::move(list)));
      });
      break;
    }
    if (m_model.takeStopped() && !m_host.shown()) {
      notify();
    }
    m_host.changed();
  }

  void Steps::run(StepId id) {
    const LatestRequest::Ticket ticket = m_model.ticket();
    const Step* step = m_model.current();
    // The reply comes while its service is still on the stack.
    const auto answered = [this, ticket](const std::string& error) {
      DeferredCall::callLaterIfAlive(m_alive, [this, ticket, error] {
        m_locale.reset();
        m_timedate.reset();
        end(ticket, error);
      });
    };
    const auto later = [this, ticket](std::string error) {
      DeferredCall::callLaterIfAlive(m_alive, [this, ticket, error = std::move(error)] { end(ticket, error); });
    };
    switch (id) {
    case StepId::Language:
      if (m_host.bus == nullptr) {
        later("org.freedesktop.DBus.Error.ServiceUnknown: no system bus");
        return;
      }
      m_locale = std::make_unique<LocaleService>(*m_host.bus);
      m_locale->setLocale(LocaleService::withLanguage(m_locale->locale(), step->now), answered);
      return;
    case StepId::Timezone:
      if (m_host.bus == nullptr) {
        later("org.freedesktop.DBus.Error.ServiceUnknown: no system bus");
        return;
      }
      m_timedate = std::make_unique<TimeDateService>(*m_host.bus);
      m_timedate->setTimezone(step->now, answered);
      return;
    case StepId::Packages:
      m_offset = 0;
      m_notFound.clear();
      installPackages(ticket);
      return;
    case StepId::Flatpak:
      installApps(ticket);
      return;
    case StepId::ByHand:
      return;
    }
  }

  void Steps::installPackages(LatestRequest::Ticket ticket) {
    SoftwareUpdateService* service = updates();
    const Step* step = m_model.current();
    if (service == nullptr || step == nullptr) {
      DeferredCall::callLaterIfAlive(m_alive, [this, ticket] { end(ticket, std::string(kNoUpdates)); });
      return;
    }
    const auto first = step->names.begin() + static_cast<std::ptrdiff_t>(m_offset);
    const auto last =
        step->names.begin() + static_cast<std::ptrdiff_t>(std::min(step->names.size(), m_offset + kNamesPerRun));
    service->install({first, last}, [this, alive = std::weak_ptr<void>(m_alive), ticket](const auto& event) {
      if (!alive.expired()) {
        installed(ticket, event);
      }
    });
  }

  void Steps::installed(LatestRequest::Ticket ticket, const SoftwareInstallEvent& event) {
    switch (event.kind) {
    case SoftwareInstallEvent::Kind::Asks:
      apply(m_model.finished(ticket, {.kind = ActionEnd::Kind::Asks, .message = {}}));
      break;
    case SoftwareInstallEvent::Kind::Resumed:
      m_model.resumed(ticket);
      m_host.changed();
      break;
    case SoftwareInstallEvent::Kind::Failed:
      end(ticket, event.error.name.empty() ? event.error.message : event.error.name + ": " + event.error.message);
      break;
    case SoftwareInstallEvent::Kind::Done: {
      const Step* step = m_model.current();
      if (step == nullptr) {
        break;
      }
      m_notFound.insert(m_notFound.end(), event.notFound.begin(), event.notFound.end());
      m_offset += kNamesPerRun;
      if (m_offset < step->names.size()) {
        installPackages(ticket);
        break;
      }
      end(ticket, m_notFound.empty() ? std::string() : std::string(kNotFoundMessage) + joined(m_notFound));
      break;
    }
    }
  }

  void Steps::installApps(LatestRequest::Ticket ticket) {
    SoftwareUpdateService* service = updates();
    const Step* step = m_model.current();
    if (service == nullptr || step == nullptr) {
      DeferredCall::callLaterIfAlive(m_alive, [this, ticket] { end(ticket, std::string(kNoUpdates)); });
      return;
    }
    m_appsDone = 0;
    const std::weak_ptr<void> alive = m_alive;
    service->installFlatpaks(
        step->names,
        [this, alive](std::size_t index, std::size_t /*total*/) {
          if (!alive.expired()) {
            m_appsDone = index;
            m_host.changed();
          }
        },
        [this, alive, ticket](const SoftwareUpdateService::FlatpakResult& result) {
          if (!alive.expired()) {
            end(ticket,
                !result.error.empty()     ? result.error
                    : !result.notFound.empty() ? std::string(kNotFoundMessage) + joined(result.notFound)
                                               : std::string());
          }
        }
    );
  }

  void Steps::end(LatestRequest::Ticket ticket, const std::string& error) {
    if (error.empty() || m_host.bus == nullptr) {
      record(ticket, error);
      return;
    }
    // A restart stops the services before this shell: a step that fails then stays running and is offered again.
    m_logind = sdbus::createProxy(
        m_host.bus->connection(), sdbus::ServiceName{"org.freedesktop.login1"},
        sdbus::ObjectPath{"/org/freedesktop/login1"}
    );
    m_logind->getPropertyAsync("PreparingForShutdown")
        .onInterface("org.freedesktop.login1.Manager")
        .uponReplyInvoke([this, alive = std::weak_ptr<void>(m_alive), ticket,
                          error](std::optional<sdbus::Error> unread, const sdbus::Variant& shuttingDown) {
          if (!alive.expired() && (unread.has_value() || !shuttingDown.get<bool>())) {
            record(ticket, error);
          }
        });
  }

  void Steps::record(LatestRequest::Ticket ticket, const std::string& error) {
    if (!error.empty()) {
      kLog.warn("a setup step failed: {}", error);
      // The card shows the news that block the install.
      if (SoftwareUpdateService* service = updates(); service != nullptr && stepProblem(error) == StepProblem::News) {
        service->refresh();
      }
    }
    apply(m_model.finished(
        ticket, {.kind = error.empty() ? ActionEnd::Kind::Done : ActionEnd::Kind::Failed, .message = error}
    ));
  }

  void Steps::drop(StepId id) {
    if (id != StepId::Packages && id != StepId::Flatpak) {
      return;
    }
    SoftwareUpdateService* service = updates();
    if (service == nullptr) {
      return;
    }
    if (id == StepId::Packages) {
      service->dropInstall();
    } else {
      service->cancelFlatpaks();
    }
  }

  void Steps::notify() {
    NotificationRequest request;
    request.replacesId = m_notification;
    // Without the desktop entry the name is matched against installed apps.
    request.appName = i18n::tr("settings.window.native-title");
    request.desktopEntry = "dev.andromeda.Settings";
    const StepsText text = stepsText(m_model, hasPacman());
    request.summary = text.title;
    request.body = text.body;
    request.origin = NotificationOrigin::Internal;
    request.persistInHistory = true;
    request.actions = {"default", i18n::tr("notifications.internal.setup-steps-open")};
    request.settingsPage = "your-setup";
    m_notification = m_notifications.addOrReplace(std::move(request));
  }

} // namespace setup
