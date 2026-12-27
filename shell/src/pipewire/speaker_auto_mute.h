#pragma once

#include <string_view>

namespace noctalia::pipewire {

  // Only dedicated HDA UCM speaker nodes have a lifetime separate from the headphone route.
  [[nodiscard]] inline bool isUcmSpeaker(std::string_view mediaClass, bool ucm, std::string_view components,
                                         std::string_view profile) {
    return mediaClass == "Audio/Sink" && ucm && components.find("HDA:") != std::string_view::npos
        && profile.ends_with(": Speaker: sink");
  }

  // The codec can suppress the speaker pin even though UCM has enabled its playback switch.
  // Hold the original card descriptor so a hotplug cannot redirect restoration to another card.
  // A held card has a marker file in the runtime directory, for the shell that starts after a crash.
  class SpeakerAutoMute {
  public:
    SpeakerAutoMute() = default;
    SpeakerAutoMute(const SpeakerAutoMute&) = delete;
    SpeakerAutoMute& operator=(const SpeakerAutoMute&) = delete;
    ~SpeakerAutoMute();

    void update(int runningSpeakerCard);

    // At start: turns Auto-Mute on again for the cards that a shell which crashed still held. A card that this session
    // may not open now (somebody else is at the screen) follows when its speaker plays next.
    static void recover();

  private:
    int m_card = -1;
    int m_fd = -1;
  };

} // namespace noctalia::pipewire
