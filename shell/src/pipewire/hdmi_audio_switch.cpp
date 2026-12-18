#include "pipewire/hdmi_audio_switch.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "pipewire/pipewire_service.h"

#include <algorithm>

namespace {

  constexpr Logger kLog("hdmi-audio");
  constexpr auto kDisplayRouteGrace = std::chrono::seconds(5);
  constexpr auto kRouteWait = std::chrono::seconds(3);
  constexpr auto kBluetoothRouteWait = std::chrono::seconds(5);

  bool isDisplayPort(const AudioNode& sink) { return sink.portType == "hdmi" || sink.portType == "displayport"; }
  bool isBluetooth(const AudioNode& sink) { return sink.name.starts_with("bluez_output."); }

  // ALSA UCM can expose a dedicated speaker sink before supplying port.type on the active route.
  bool isUcmSpeaker(const AudioNode& sink) {
    return (sink.portType.empty() || sink.portType == "unknown") && sink.name.starts_with("alsa_output.") && sink.name.ends_with(".HiFi__Speaker__sink");
  }

  const AudioNode* sinkById(const AudioState& state, std::uint32_t id) {
    const auto it = std::ranges::find(state.sinks, id, &AudioNode::id);
    return it == state.sinks.end() ? nullptr : &*it;
  }

  const AudioNode* physicalSink(const AudioState& state, const AudioNode* current) {
    if (current == nullptr || current->enhances.empty()) {
      return current;
    }
    const auto processed = std::ranges::find(state.sinks, current->enhances, &AudioNode::name);
    return processed == state.sinks.end() ? nullptr : &*processed;
  }

} // namespace

bool HdmiAudioSwitch::Switch::appliesTo(const AudioState& state) const {
  const auto* target = sinkById(state, targetId);
  const auto* current = sinkById(state, state.defaultSinkId);
  if (target == nullptr || target->serial != targetSerial || target->name != targetName || !target->available
      || !current || current->serial != fromSerial || current->name != from) {
    return false;
  }
  const auto* output = physicalSink(state, current);
  if (output == nullptr || output->deviceId == 0) {
    return false;
  }
  const bool analogPort = output->portType == "speaker" || output->portType == "headphones";
  if (isBluetooth(*target)) {
    return analogPort || isUcmSpeaker(*output);
  }
  return analogPort && isDisplayPort(*target) && target->portConnected && output->deviceId == target->deviceId;
}

std::optional<HdmiAudioSwitch::Switch>
HdmiAudioSwitch::observe(const AudioState& state, bool enabled, bool registryReady, Clock::time_point now) {
  if (state.sinks.empty()) {
    m_connected.clear();
    m_hasBaseline = false;
    m_pending.reset();
    return {};
  }
  const bool first = !m_hasBaseline;
  m_hasBaseline = true;
  if (first) {
    m_populatedAt = now;
  }

  const AudioNode* plugged = nullptr;
  decltype(m_connected) connected;
  for (const AudioNode& sink : state.sinks) {
    const bool bluetooth = isBluetooth(sink);
    const bool present = bluetooth || (isDisplayPort(sink) && sink.portConnected);
    const SeenEndpoint endpoint{sink.serial, sink.name};
    if (present) connected.emplace(sink.id, endpoint);
    const auto previous = m_connected.find(sink.id);
    if (present && (previous == m_connected.end() || previous->second != endpoint) && plugged == nullptr
        && (bluetooth || now - m_populatedAt >= kDisplayRouteGrace)) {
      plugged = &sink;
    }
  }
  m_connected = std::move(connected);
  if (first || !enabled) {
    m_pending.reset();
    return {};
  }

  const auto* current = sinkById(state, state.defaultSinkId);
  if (plugged != nullptr) {
    const auto wait = isBluetooth(*plugged) ? kBluetoothRouteWait : kRouteWait;
    m_pending = Switch{plugged->id, plugged->serial, plugged->name, current ? current->name : "",
                       current ? current->serial : 0, now + wait};
  }
  if (!m_pending) {
    return {};
  }
  Switch& request = *m_pending;
  const auto* target = sinkById(state, request.targetId);
  if (now >= request.expires || !target || target->serial != request.targetSerial || target->name != request.targetName
      || (!request.from.empty() && (!current || current->serial != request.fromSerial || current->name != request.from))) {
    m_pending.reset();
    return {};
  }

  // An arrival after the first snapshot can precede the registry sync reply.
  // Remember it only for its original lease; registry readiness does not renew it.
  if (!registryReady) {
    return {};
  }

  // A profile change can publish its output before the default and card routes; retry only on graph changes.
  if (current && request.from.empty()) {
    request.from = current->name;
    request.fromSerial = current->serial;
  }
  const auto* output = physicalSink(state, current);
  if (isBluetooth(*target)
      && (!target->available || !output || output->deviceId == 0
          || (output->portType.empty() && !isUcmSpeaker(*output)))) {
    return {};
  }
  auto result = std::move(request);
  m_pending.reset();
  return result.appliesTo(state) ? std::optional{std::move(result)} : std::nullopt;
}

void HdmiAudioSwitch::onAudioStateChanged(PipeWireService& pipewire, bool enabled) {
  const auto revision = pipewire.outputSelectionRevision();
  if (m_selectionRevision != revision) {
    m_selectionRevision = revision;
    m_pending.reset();
  }
  auto request = observe(pipewire.state(), enabled, pipewire.registryReady(), Clock::now());
  if (!request) {
    return;
  }
  DeferredCall::callLater([&pipewire, revision, request = std::move(*request)] {
    const AudioState& state = pipewire.state();
    if (pipewire.registryReady() && revision == pipewire.outputSelectionRevision()
        && Clock::now() < request.expires && request.appliesTo(state)) {
      kLog.info(
          "'{}' connected, moving the default output off '{}'", audioDeviceLabel(*sinkById(state, request.targetId)),
          audioDeviceLabel(*sinkById(state, state.defaultSinkId))
      );
      pipewire.requestAutomaticSink(request.targetId, revision, request.expires,
        [request](const AudioState& observed) { return request.appliesTo(observed); });
    }
  });
}
