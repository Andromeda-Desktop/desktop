#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

class PipeWireService;
struct AudioState;

// On a plug, leave speakers/headphones for Bluetooth or a display on the same card.
// Never move individual streams. WirePlumber owns policy on disconnect and for explicit targets.
class HdmiAudioSwitch {
public:
  using Clock = std::chrono::steady_clock;
  struct Switch {
    std::uint32_t targetId;
    std::string targetName;
    std::string from;
    [[nodiscard]] bool appliesTo(const AudioState& state) const;
  };

  void onAudioStateChanged(PipeWireService& pipewire, bool enabled);
  [[nodiscard]] std::optional<Switch>
  observe(const AudioState& state, bool enabled, bool registryReady, Clock::time_point now);

private:
  struct Arrival {
    Switch request;
    Clock::time_point expires;
  };
  std::optional<Arrival> m_pending;
  std::unordered_map<std::uint32_t, std::string> m_connected;
  bool m_hasBaseline = false;
  Clock::time_point m_populatedAt;
};
