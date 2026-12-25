#pragma once

#include "capture/capture_session.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// What the screen recorder is doing. transition() is pure: the caller feeds it events and carries out the effects that
// it returns. It is apart from capture_session, so a screenshot during a recording touches nothing here.
namespace recording {

  // Counts recordings and exports together.
  using Id = std::uint64_t;
  // CLOCK_MONOTONIC, which is also the pipeline's clock.
  using Time = std::chrono::nanoseconds;

  // A window is named by its ext_foreign_toplevel_handle_v1 identifier: the number in capture_session::WindowTarget
  // lives only as long as its still.
  struct WindowSource {
    std::string identifier;
    // Recorded instead while the window cannot be captured by itself.
    std::string output;
    bool operator==(const WindowSource&) const = default;
  };
  using Source = std::variant<capture_session::AreaTarget, WindowSource, capture_session::ScreenTarget>;

  struct Sound {
    bool microphone = false;
    bool computer = false;
    bool operator==(const Sound&) const = default;
  };

  struct Options {
    Sound sound;
    bool pointer = true;
    // Windows that stay out of the video, by identifier.
    std::vector<std::string> leftOut;
    bool operator==(const Options&) const = default;
  };

  enum class Ending : std::uint8_t {
    Stopped,
    ScreenRemoved,
    WindowClosed,
    Locked,
    DiskFull,
    ShellQuit,
    // The encoder or the source gave up; the file has everything up to then.
    Broke,
  };

  enum class ExportFormat : std::uint8_t { Video, Gif };
  // The part of the recording that is kept.
  struct Range {
    Time from{};
    Time to{};
    bool operator==(const Range&) const = default;
  };

  // Events: what the user or the system does. Times are now.
  struct Start {
    Source source;
    Options options;
  };
  struct Pause {
    Time at;
  };
  struct Resume {
    Time at;
  };
  struct SetSound {
    Sound sound;
  };
  struct Stop {
    Time at;
  };
  struct ScreenLocked {
    Time at;
  };
  // Little room is left on the disk, and enough to end the file.
  struct DiskLow {
    Time at;
  };
  struct ShellQuits {
    Time at;
  };
  struct Export {
    std::string file;
    Range range;
    ExportFormat format;
  };

  // Events: replies, each with what it belongs to.
  // The first picture is in the file.
  struct Started {
    Id id;
    Time at;
  };
  struct StartFailed {
    Id id;
    std::string reason;
  };
  // The recorded screen or window is gone.
  struct SourceGone {
    Id id;
    Ending ending; // ScreenRemoved or WindowClosed
    Time at;
  };
  // The file is complete.
  struct FileEnded {
    Id id;
    std::string file;
    Time at;
  };
  struct PipelineBroke {
    Id id;
    std::string file;
    std::string reason;
    // The file holds at least one part that plays.
    bool plays;
    Time at;
  };
  // The file did not end in time. What it has so far plays.
  struct EndTooLate {
    Id id;
    std::string file;
  };
  // A source of sound cannot be recorded; the recording goes on without it.
  struct SoundLost {
    Id id;
    Sound sound; // which: one or both
    std::string reason;
  };
  struct ExportCancelled {
    Id id;
  };
  struct ExportDone {
    Id id;
    std::string file;
  };
  struct ExportFailed {
    Id id;
    std::string reason;
  };

  using Event = std::variant<
      Start, Pause, Resume, SetSound, Stop, ScreenLocked, DiskLow, ShellQuits, Export, Started, StartFailed, SourceGone,
      FileEnded, PipelineBroke, EndTooLate, SoundLost, ExportCancelled, ExportDone, ExportFailed>;

  // Effects: what the caller does.
  struct StartPipeline {
    Id id;
    Source source;
    Options options;
  };
  // Pictures and sound from `at` on are left out, up to the `at` of ResumePipeline (recording_timeline.h).
  struct PausePipeline {
    Id id;
    Time at;
  };
  struct ResumePipeline {
    Id id;
    Time at;
  };
  struct ApplySound {
    Id id;
    Sound sound;
  };
  // Ends the file properly; FileEnded, PipelineBroke or EndTooLate follows.
  struct EndFile {
    Id id;
  };
  // Tears the pipeline down now. Nothing follows.
  struct DropPipeline {
    Id id;
    bool keepFile;
  };
  // A stopped recording can be shortened and saved again as video or GIF. The whole file is already saved.
  struct OfferTrim {
    Id id;
    std::string file;
    Time length;
  };
  struct StartExport {
    Id id;
    std::string file;
    Range range;
    ExportFormat format;
  };
  // Removes the unfinished file.
  struct StopExport {
    Id id;
  };

  struct Saved {
    Id id;
    std::string file;
    Time length;
    Ending ending;
    // Why the file ends early; only with Ending::Broke.
    std::string reason;
    bool operator==(const Saved&) const = default;
  };
  // There is no file.
  struct Failed {
    Id id;
    std::string reason;
    bool operator==(const Failed&) const = default;
  };
  using Outcome = std::variant<Saved, Failed>;
  struct TellUser {
    Outcome outcome;
  };
  // The switch goes off by itself.
  struct TellSoundLost {
    Id id;
    Sound sound;
    std::string reason;
  };
  struct TellExport {
    Id id;
    std::string file;   // empty: it failed
    std::string reason; // empty: it is saved
  };

  using Effect = std::variant<
      StartPipeline, PausePipeline, ResumePipeline, ApplySound, EndFile, DropPipeline, OfferTrim, StartExport,
      StopExport, TellUser, TellSoundLost, TellExport>;

  // States.
  struct Idle {
    bool operator==(const Idle&) const = default;
  };
  // The pipeline is built; no picture yet.
  struct Starting {
    Id id;
    Options options;
    bool operator==(const Starting&) const = default;
  };
  struct Running {
    Id id;
    Options options;
    // Recorded up to `since`, when it began or went on.
    Time recorded;
    Time since;
    bool operator==(const Running&) const = default;
  };
  struct Paused {
    Id id;
    Options options;
    Time recorded;
    bool operator==(const Paused&) const = default;
  };
  using Phase = std::variant<Idle, Starting, Running, Paused>;

  // Its file is being ended. A new recording can start meanwhile.
  struct Finishing {
    Id id;
    Ending ending;
    Time length;
    bool operator==(const Finishing&) const = default;
  };
  struct Exporting {
    Id id;
    bool operator==(const Exporting&) const = default;
  };

  struct State {
    Phase phase;
    std::vector<Finishing> finishing;
    std::vector<Exporting> exports;
    // How the newest recording that ended did.
    std::optional<Outcome> last;
    Id lastId = 0;
    bool operator==(const State&) const = default;
  };

  struct Transition {
    State state;
    std::vector<Effect> effects;
  };

  // A Start while a recording runs changes nothing.
  [[nodiscard]] Transition transition(State state, const Event& event);

  // The length of the video so far, without the pauses.
  [[nodiscard]] Time recordedLength(const Phase& phase, Time now);

} // namespace recording
