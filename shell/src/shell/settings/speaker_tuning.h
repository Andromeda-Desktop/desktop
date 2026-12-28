#pragma once

#include "core/requested.h"
#include "shell/settings/speaker_sound.h"
#include "core/signal.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace settings {

  // Owns the speaker tuning: what plays, what the user chose, and every andromeda-sound command the shell runs, one at a
  // time. Every view reads it here. Main loop only.
  class SpeakerTuning {
  public:
    using Read = std::function<void(const std::optional<SpeakerStatus>& status)>;
    using Imported = std::function<void(bool ok, const std::string& err)>;

    // A view builds its controls again.
    [[nodiscard]] Signal<>& changed() { return m_changed; }

    // The phase a view shows: an import that waits its turn already counts as importing.
    [[nodiscard]] SpeakerPhase phase() const { return m_importWaiting ? SpeakerPhase::Importing : m_phase; }
    // What a control shows: the newest choice while it is on its way, else what plays. Empty before the first read.
    [[nodiscard]] std::optional<SpeakerStatus> shown() const;
    [[nodiscard]] const std::string& error() const { return m_error; }

    // A view shows the speakers: reads the status when none is loaded.
    void open();
    // The view is gone: the next one reads the status again, after a running command.
    void leave();
    // Hands `read` what the next status command says; empty when it fails.
    void read(Read read);
    void change(const std::function<void(SpeakerStatus&)>& edit);
    // Runs after the command in flight and any newer choice; `imported` hears how it ended.
    void importWindows(Imported imported = {});

  private:
    void forget();
    void apply();
    void runImport();
    void run(std::vector<std::string> args, SpeakerEvent event);
    void start(std::vector<std::string> args);
    void done(bool status, bool import, bool ok, std::optional<SpeakerStatus> parsed, const std::string& err);

    SpeakerPhase m_phase = SpeakerPhase::Unloaded;
    std::optional<SpeakerStatus> m_status;
    std::string m_error;
    Requested<SpeakerStatus> m_wish;
    Requested<SpeakerStatus>::Ticket m_ticket{};
    bool m_unsent = false; // the newest choice still waits for its command
    bool m_importWaiting = false;
    bool m_left = true; // no view shows the speakers
    std::vector<Read> m_readers;
    std::vector<Imported> m_importers;
    Signal<> m_changed;
    std::shared_ptr<void> m_alive = std::make_shared<char>();
  };

} // namespace settings
