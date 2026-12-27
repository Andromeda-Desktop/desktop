#include "shell/settings/speaker_tuning.h"

#include "core/deferred_call.h"
#include "core/process/process.h"
#include "i18n/i18n.h"

#include <chrono>
#include <utility>

namespace settings {

  std::optional<SpeakerStatus> SpeakerTuning::shown() const {
    return m_status ? std::optional(m_wish.value(*m_status)) : std::nullopt;
  }

  void SpeakerTuning::open() {
    m_left = false;
    if (m_phase == SpeakerPhase::Unloaded) {
      run({"status"}, SpeakerEvent::Open);
    }
  }

  void SpeakerTuning::forget() {
    if (const auto next = speakerTransition(m_phase, SpeakerEvent::Close)) {
      m_phase = *next;
    }
  }

  void SpeakerTuning::leave() {
    m_left = true;
    forget();
  }

  void SpeakerTuning::read(Read read) {
    m_readers.push_back(std::move(read));
    // A running command is followed by a status read.
    if (!speakerBusy(m_phase)) {
      run({"status"}, SpeakerEvent::Open);
    }
  }

  // The card shows the wanted sound at once. The command takes a second or so; what changes meanwhile goes to one more
  // command after it.
  void SpeakerTuning::change(const std::function<void(SpeakerStatus&)>& edit) {
    const auto before = shown();
    if (!before) {
      return;
    }
    SpeakerStatus wanted = *before;
    edit(wanted);
    if (wanted == *before) {
      return;
    }
    const bool switched = wanted.enabled != before->enabled;
    m_ticket = m_wish.request(std::move(wanted));
    m_unsent = true;
    if (m_phase == SpeakerPhase::Unloaded) {
      run({"status"}, SpeakerEvent::Open);
    } else if (!speakerBusy(m_phase)) {
      apply();
    }
    if (switched) {
      m_changed.emit();
    }
  }

  void SpeakerTuning::importWindows(Imported imported) {
    if (imported) {
      m_importers.push_back(std::move(imported));
    }
    if (m_phase == SpeakerPhase::Importing || m_importWaiting) {
      return;
    }
    if (!speakerBusy(m_phase)) {
      runImport();
      return;
    }
    m_importWaiting = true;
    m_changed.emit();
  }

  void SpeakerTuning::runImport() {
    m_importWaiting = false;
    run({"import-windows"}, SpeakerEvent::Import);
  }

  void SpeakerTuning::apply() {
    m_unsent = false;
    run(speakerArgs(m_wish.value(*m_status)), SpeakerEvent::Apply);
  }

  // One andromeda-sound command at a time: speakerTransition rejects a second one.
  void SpeakerTuning::run(std::vector<std::string> args, SpeakerEvent event) {
    const auto next = speakerTransition(m_phase, event);
    if (!next) {
      return;
    }
    const auto notice = speakerNotice(phase());
    m_phase = *next;
    start(std::move(args));
    if (speakerNotice(phase()) != notice) {
      m_changed.emit();
    }
  }

  void SpeakerTuning::start(std::vector<std::string> args) {
    const bool status = args.front() == "status";
    const bool import = args.front() == "import-windows";
    args.insert(args.begin(), "andromeda-sound");
    auto finish = [this, alive = std::weak_ptr<void>(m_alive), status, import](process::RunResult result) {
      std::optional<SpeakerStatus> parsed = status && result ? parseSpeakerStatus(result.out) : std::nullopt;
      const bool ok = static_cast<bool>(result);
      DeferredCall::callLater([this, alive, status, import, ok, parsed = std::move(parsed),
                               err = std::move(result.err)]() mutable {
        if (!alive.expired()) {
          done(status, import, ok, std::move(parsed), err);
        }
      });
    };
    // Import can wait for the user's password (udisks mount); apply restarts the filter chain.
    const auto timeout = import ? std::chrono::seconds(120) : std::chrono::seconds(15);
    if (!process::runAsync(args, process::RunCallbacks{.onExit = std::move(finish)},
                           process::RunOptions{.timeout = timeout})) {
      done(status, import, false, std::nullopt, {});
    }
  }

  void SpeakerTuning::done(bool status, bool import, bool ok, std::optional<SpeakerStatus> parsed,
                           const std::string& err) {
    using E = SpeakerEvent;
    const auto before = shown();
    const auto notice = speakerNotice(phase());
    const auto readers = status ? std::exchange(m_readers, {}) : std::vector<Read>();
    const auto importers = import ? std::exchange(m_importers, {}) : std::vector<Imported>();
    E event = E::CommandDone;
    if (status) {
      event = parsed ? E::StatusOk : E::StatusFailed;
      if (parsed) {
        m_status = std::move(parsed);
      }
    } else if (!import && !ok) {
      event = E::ApplyFailed;
      m_error = i18n::tr("settings.sound.apply-error");
    } else if (import && !ok) {
      event = E::ImportFailed;
      m_error = i18n::tr(speakerImportErrorKey(err));
    }
    if (const auto after = speakerTransition(m_phase, event)) {
      m_phase = *after;
    }
    // Apply and import end in Loading: read the new state.
    if (m_phase == SpeakerPhase::Loading) {
      start({"status"});
    } else {
      // The sent choice has its answer: read back, or refused. A newer one still gets its own command.
      if (!m_unsent) {
        (void)m_wish.end(m_ticket);
      }
      // A choice goes before a waiting import: applied after it, the old source would undo the imported tuning.
      if (m_wish.open() && speakerTransition(m_phase, E::Apply)) {
        apply();
      } else {
        m_wish.reset();
        if (m_importWaiting) {
          runImport();
        } else if (!m_readers.empty()) {
          run({"status"}, E::Open);
        } else if (m_left) {
          forget();
        }
      }
    }
    if (shown() != before || speakerNotice(phase()) != notice) {
      m_changed.emit();
    }
    for (const auto& read : readers) {
      read(event == E::StatusOk ? m_status : std::nullopt);
    }
    for (const auto& imported : importers) {
      imported(ok, err);
    }
  }

} // namespace settings
