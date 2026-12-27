#pragma once

#include "shell/setup/setup_client.h"
#include "shell/setup/setup_steps_model.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class LocaleService;
class LogindService;
class NotificationManager;
class SoftwareUpdateService;
class SystemBus;
class TimeDateService;
struct SoftwareInstallEvent;

namespace setup {

  // Where there is pacman, the names no step installs are of the AUR.
  [[nodiscard]] bool hasPacman();

  // The one runner of a kept setup's steps. It outlives Settings and the first start, which show its state.
  class Steps {
  public:
    struct Host {
      std::function<SoftwareUpdateService*()> updates;
      SystemBus* bus = nullptr;
      std::function<LogindService*()> logind;
      std::function<bool()> shown;   // the steps are on screen now
      std::function<void()> changed; // what progress() or model() say has changed
      std::function<void(const std::string&)> copy; // to the clipboard
      std::function<StepsText(const StepsModel&, bool pacman)> words; // of the notification
    };

    Steps(Host host, NotificationManager& notifications);
    ~Steps();
    Steps(const Steps&) = delete;
    Steps& operator=(const Steps&) = delete;

    // At shell start: what an earlier run left is offered, not started.
    void start() { read(); }
    // A setup was kept: its steps run.
    void kept(StepList list) { apply(m_model.took(std::move(list))); }
    // A setup was undone or restored.
    void reread() { read(); }
    // Around an apply or a restore.
    void hold() { apply(m_model.hold()); }
    void release() { m_model.release(); }

    void resume() { apply(m_model.start()); }
    void skip() { apply(m_model.skip()); }
    void cancel() { apply(m_model.cancel()); }
    void accept() { apply(m_model.accept()); }
    // The names to install by hand, on one line.
    void copyNames();

    // The update service has news of its own.
    void updatesChanged();

    [[nodiscard]] const StepsModel& model() const noexcept { return m_model; }
    [[nodiscard]] bool installing() const { return m_model.installing(); }
    // The service that installs, for its progress, its questions and the news that block it.
    [[nodiscard]] SoftwareUpdateService* updates() const;
    // Of the Flatpak step: the app being installed, counted from 0.
    [[nodiscard]] std::size_t appsDone() const noexcept { return m_appsDone; }

  private:
    void read();
    void apply(const RunnerEffect& effect);
    void run(StepId id);
    void installPackages(LatestRequest::Ticket ticket);
    void installed(LatestRequest::Ticket ticket, const SoftwareInstallEvent& event);
    void installApps(LatestRequest::Ticket ticket);
    void end(LatestRequest::Ticket ticket, const std::string& error);
    void record(LatestRequest::Ticket ticket, const std::string& error);
    void drop(StepId id);
    void notify();

    Host m_host;
    NotificationManager& m_notifications;
    Client m_client;
    StepsModel m_model;
    std::unique_ptr<LocaleService> m_locale;
    std::unique_ptr<TimeDateService> m_timedate;
    std::size_t m_offset = 0; // of the package names, installed in runs of 500
    std::vector<std::string> m_notFound;
    std::size_t m_appsDone = 0;
    std::uint32_t m_notification = 0;
    std::shared_ptr<void> m_alive = std::make_shared<char>();
  };

} // namespace setup
