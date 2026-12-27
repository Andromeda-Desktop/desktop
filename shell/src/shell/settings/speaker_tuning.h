#pragma once

#include "core/requested.h"
#include "shell/settings/speaker_sound.h"
#include "ui/signal.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace settings {

  // Owns the speaker tuning: what plays, what the user chose, and the andromeda-sound command that runs. Every view
  // reads it here. Main loop only.
  class SpeakerTuning {
  public:
    // A view builds its controls again.
    [[nodiscard]] Signal<>& changed() { return m_changed; }

    [[nodiscard]] SpeakerPhase phase() const { return m_phase; }
    // What a control shows: the newest choice while it is on its way, else what plays. Empty before the first read.
    [[nodiscard]] std::optional<SpeakerStatus> shown() const;
    [[nodiscard]] const std::string& error() const { return m_error; }

    // A view shows the speakers: reads the status when none is loaded.
    void open();
    // The view is gone: the next one reads the status again, after a running command.
    void leave();
    // Something else changed the speaker sound.
    void reload();
    void change(const std::function<void(SpeakerStatus&)>& edit);
    void importWindows();

  private:
    bool forget();
    void apply();
    void run(std::vector<std::string> args, SpeakerEvent event);
    void start(std::vector<std::string> args);
    void done(bool status, bool import, bool ok, std::optional<SpeakerStatus> parsed, const std::string& err);

    SpeakerPhase m_phase = SpeakerPhase::Unloaded;
    std::optional<SpeakerStatus> m_status;
    std::string m_error;
    Requested<SpeakerStatus> m_wish;
    Requested<SpeakerStatus>::Ticket m_ticket{};
    bool m_unsent = false; // the newest choice still waits for its command
    bool m_left = false;
    Signal<> m_changed;
    std::shared_ptr<void> m_alive = std::make_shared<char>();
  };

} // namespace settings
