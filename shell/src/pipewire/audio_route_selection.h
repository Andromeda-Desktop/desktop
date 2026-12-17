#pragma once

#include "pipewire/pipewire_service.h"

#include <cstdint>
#include <span>
#include <vector>

using AudioDeviceRoutes = std::span<const PipeWireService::DeviceRouteData>;

[[nodiscard]] std::optional<PipeWireService::DeviceRouteData> parseAudioRoute(
    const spa_pod* param, const spa_pod** outProps = nullptr
);
[[nodiscard]] const spa_pod* buildOutputRoute(struct spa_pod_builder& builder, AudioPortId port);
[[nodiscard]] std::optional<PipeWireService::DeviceProfileData> parseAudioProfile(const spa_pod* param);
// An unsaved card profile switch: WirePlumber restores a saved profile on every jack change while it stays available
// (state-profile.lua), which would stop headphones from taking over when plugged in.
[[nodiscard]] const spa_pod* buildProfileRequest(struct spa_pod_builder& builder, std::int32_t profile);

// Appends the card's `direction` ports that only an inactive profile offers, one per port. Each id.profile is the
// available profile holding the port that keeps the most of the card's active routes, then the higher priority, so
// picking Speaker keeps the current microphone. A card without an active route offers none.
void appendOtherProfilePorts(
    std::vector<AudioPort>& out, std::uint32_t card, std::uint32_t direction, AudioDeviceRoutes routes,
    AudioDeviceRoutes ports, std::span<const PipeWireService::DeviceProfileData> profiles
);
// The card route showing `port` active in its target profile, nullptr until the switch lands.
[[nodiscard]] const PipeWireService::DeviceRouteData*
otherProfilePortRoute(AudioPortId port, std::uint32_t direction, AudioDeviceRoutes routes);
[[nodiscard]] std::string audioPortSignature(const AudioNode& node);
[[nodiscard]] std::string otherProfileSignature(const AudioState& state);
void bindOutputPorts(AudioNode& node, std::int32_t device, AudioDeviceRoutes routes, AudioDeviceRoutes ports);

// Passed as profileDevice when a route list is not bound to a card.profile.device.
inline constexpr std::int32_t kAnyProfileDevice = -1;

// Select the best available route for one audio node. A non-negative profileDevice binds the
// selection to that card.profile.device; kAnyProfileDevice selects direction-wide.
[[nodiscard]] const PipeWireService::DeviceRouteData*
activeAudioDeviceRoute(AudioDeviceRoutes routes, std::uint32_t wantDirection, std::int32_t profileDevice);

// Node-local routes are direction-wide. Card routes only affect a node when their device matches
// card.profile.device; an explicitly unavailable matching route hides the node.
[[nodiscard]] bool audioNodeRouteAvailable(
    AudioDeviceRoutes nodeRoutes, AudioDeviceRoutes deviceRoutes, std::uint32_t wantDirection,
    std::int32_t profileDevice
);

// The route describing one audio node, available or not: the best node-local one, else the card route bound to
// profileDevice. nullptr when neither exists.
[[nodiscard]] const PipeWireService::DeviceRouteData* audioNodeRoute(
    AudioDeviceRoutes nodeRoutes, AudioDeviceRoutes deviceRoutes, std::uint32_t wantDirection,
    std::int32_t profileDevice
);

// Headphones came out of the jack: the card's active output route for `now.device` was a headphones or headset port
// and is now another port, or that route became unavailable (jack sense). `before` is the card's routes until now.
// WirePlumber pauses media when a Bluetooth, USB or HDMI sink goes away, never for a jack (docs/system-health.md §12.2).
[[nodiscard]] bool headphonesUnplugged(
    AudioDeviceRoutes before, const PipeWireService::DeviceRouteData& now, AudioDeviceRoutes ports = {}
);

// One output row a user picks from. A virtual sink that enhances another (andromeda.enhances) is not a row: the sink
// it enhances stands for it, and picking that row picks the enhancer (`pickId`). Unavailable ports are dropped unless
// current. A port of another card profile has no node and pickId 0 (AudioState::otherProfileOutputs).
struct SinkChoice {
  const AudioNode* node = nullptr;
  std::uint32_t pickId = 0;
  bool current = false;
  const AudioPort* port = nullptr;

  [[nodiscard]] AudioPortId portId() const { return port ? port->id : AudioPortId{}; }
  [[nodiscard]] bool available() const { return node == nullptr || node->available || (port && !port->active); }
  [[nodiscard]] std::string label() const { return port ? port->label : audioDeviceLabel(*node); }
};
[[nodiscard]] std::vector<SinkChoice> sinkChoices(const AudioState& state);
