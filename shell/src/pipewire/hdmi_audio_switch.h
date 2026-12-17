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
    std::uint64_t targetSerial;
    std::string targetName;
    std::string from;
    std::uint64_t fromSerial;
    Clock::time_point expires;
    [[nodiscard]] bool appliesTo(const AudioState& state) const;
  };

  void onAudioStateChanged(PipeWireService& pipewire, bool enabled);
  [[nodiscard]] std::optional<Switch>
  observe(const AudioState& state, bool enabled, bool registryReady, Clock::time_point now);

private:
  std::optional<Switch> m_pending;
  struct SeenEndpoint {
    std::uint64_t serial;
    std::string name;
    bool operator==(const SeenEndpoint&) const = default;
  };
  std::unordered_map<std::uint32_t, SeenEndpoint> m_connected;
  bool m_hasBaseline = false;
  std::uint64_t m_selectionRevision = 0;
  Clock::time_point m_populatedAt;
};
