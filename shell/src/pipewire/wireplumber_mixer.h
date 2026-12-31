#pragma once

#include "core/poll_source.h"
#include "pipewire/audio_default_requests.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <poll.h>
#include <string_view>
#include <vector>

// Sets volume/mute for device sinks/sources through WirePlumber's mixer-api plugin
// (the same path `wpctl` uses internally), so pipewire-pulse / pavucontrol stay in sync
// without forking an external process or racing writes. Owns a private WpCore on a
// dedicated GMainContext, bridged into the poll loop as a PollSource.
class WirePlumberMixer final : public PollSource {
public:
  // While `serverUp` says no it does not try by itself; connectNow() ends that wait. Without one it always tries.
  explicit WirePlumberMixer(std::function<bool()> serverUp = {});
  ~WirePlumberMixer() override;

  WirePlumberMixer(const WirePlumberMixer&) = delete;
  WirePlumberMixer& operator=(const WirePlumberMixer&) = delete;

  // True once connected and the mixer-api plugin is active. Writes made before this are queued
  // and flushed on activation, so callers need not gate on it.
  [[nodiscard]] bool ready() const noexcept;
  void connectNow();

  // Perceptual volume in [0, 1.5] (cubic scale), applied to a node by global id.
  void setVolume(std::uint32_t id, float volume);
  void setMuted(std::uint32_t id, bool muted);

  // Authoritative read side: fires with a node's current perceptual volume + mute whenever mixer-api
  // reports a change (including our own writes and external changes from pavucontrol/pulse), plus once
  // per device node right after activation. This is the single source of truth for device volume/mute.
  using ChangeCallback = std::function<void(std::uint32_t id, float volume, bool muted)>;
  void setChangeCallback(ChangeCallback callback);

  // Selection changes configure a default; effective output comes from PipeWire metadata.
  using DefaultRequest = AudioDefaultRequests::Request;
  void setDefaultNode(DefaultRequest request);
  void cancelDefaultNode(std::string_view mediaClass);

  // WirePlumber's own mono switch for the sound cards' outputs (setting node.features.audio.mono), which it saves
  // and applies to outputs that appear later. Empty while WirePlumber is not there; a write is dropped then. The
  // callback fires when the value changes, whoever changed it.
  [[nodiscard]] std::optional<bool> monoAudio() const;
  void setMonoAudio(bool mono);
  void setMonoChangeCallback(std::function<void()> callback);

  [[nodiscard]] int pollTimeoutMs() const override;
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
