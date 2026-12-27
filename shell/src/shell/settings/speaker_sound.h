#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace settings {

  // `andromeda-sound status` output.
  struct SpeakerStatus {
    bool enabled = false;
    // "basic" (our curve) or the vendor the tuning came from ("Dolby").
    std::string source = "basic";
    std::string profile = "music";
    double loudnessDb = 4.0;
    double bass = 5.0;
    // IEQ target preset; `ieqs` lists the presets the tuning carries.
    std::string ieq = "warm";
    // Stereo widener, 0..1.
    double width = 0.5;
    std::vector<std::string> profiles;
    std::vector<std::string> ieqs;
    bool windows = false;
    bool speakers = false;

    [[nodiscard]] bool basic() const { return source == "basic"; }
    bool operator==(const SpeakerStatus&) const = default;
  };

  [[nodiscard]] std::optional<SpeakerStatus> parseSpeakerStatus(std::string_view out);

  // The andromeda-sound arguments that make the speakers sound like `wanted`.
  [[nodiscard]] std::vector<std::string> speakerArgs(const SpeakerStatus& wanted);

  // The Speaker Sound card's one mode. At most one andromeda-sound command runs: Apply starts one only from Ready,
  // ImportFailed or ApplyFailed, Import from any phase with none running.
  enum class SpeakerPhase { Unloaded, Loading, Ready, Unavailable, Applying, Importing, ImportFailed, ApplyFailed };
  enum class SpeakerEvent { Open, Close, StatusOk, StatusFailed, Apply, Import, CommandDone, ImportFailed, ApplyFailed };

  // The next phase, or nullopt when the event is not valid in `from`.
  [[nodiscard]] std::optional<SpeakerPhase> speakerTransition(SpeakerPhase from, SpeakerEvent event);

  // What the card says besides the speakers' values: the phase when it shows a message or a spinner, else Ready.
  [[nodiscard]] SpeakerPhase speakerNotice(SpeakerPhase phase);

  // A command runs in this phase.
  [[nodiscard]] bool speakerBusy(SpeakerPhase phase);

  // The i18n key for a failed `import-windows`, from its stderr.
  [[nodiscard]] const char* speakerImportErrorKey(std::string_view err);

} // namespace settings
