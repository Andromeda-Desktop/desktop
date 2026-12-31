#pragma once

#include "pipewire/audio_glyphs.h"
#include "pipewire/audio_profile_intents.h"
#include "pipewire/away_profiles.h"
#include "pipewire/speaker_auto_mute.h"
#include "core/files/file_watcher.h"
#include "core/latest_request.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <spa/param/param.h>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

struct pw_context;
struct pw_core;
struct pw_core_info;
struct pw_loop;
struct pw_registry;
struct spa_hook;
struct spa_dict;
class IpcService;
class WirePlumberMixer;

struct AudioPort {
  AudioPortId id;
  std::string label;
  std::string type;
  bool active = false;

  bool operator==(const AudioPort&) const = default;
};

struct AudioNode {
  std::uint32_t id = 0;
  std::string name;
  std::string description;
  std::string applicationName;
  std::string applicationId;
  std::string applicationBinary;
  std::string streamTitle;
  std::string iconName;
  std::string mediaClass; // "Audio/Sink", "Audio/Source"
  // Explicit output route of a program stream (metadata "target.object"): routePinned is set while
  // the stream does not follow the default sink; routeSinkId is the resolved sink node id, or 0 when
  // the pinned target no longer exists.
  bool routePinned = false;
  std::uint32_t routeSinkId = 0;
  float volume = 1.0F;
  bool muted = false;
  std::uint32_t channelCount = 0;
  bool isDefault = false;
  bool available = true;      // false for a device whose active route is unavailable (e.g. unplugged HDMI)
  std::uint32_t deviceId = 0; // the card, 0 for nodes without one
  std::string portType;       // SPA route "port.type" of the node's route ("hdmi", "speaker", ...), empty without one
  bool portConnected = false; // that route reports availability yes (a jack or HDMI sink is plugged in)
  std::string enhances;       // node.name of the sink this virtual sink processes (prop andromeda.enhances), else empty

  std::uint32_t processId = 0; // of a program stream; 0 when unknown or in another pid namespace

  std::vector<AudioPort> ports;
  std::uint64_t serial = 0;
  bool operator==(const AudioNode&) const = default;
};

// User-facing label for a sink/source: PipeWire's human-readable node description, falling back to
// the node name.
[[nodiscard]] std::string audioDeviceLabel(const AudioNode& node);

struct AudioState {
  std::vector<AudioNode> sinks;
  std::vector<AudioNode> sources;
  std::vector<AudioNode> programOutputs; // "Stream/Output/Audio" (application playback streams)
  // Card ports that only an inactive card profile offers (UCM puts Speaker and Headphones in separate profiles);
  // id.profile is the profile that picking the port switches to, id.device stays -1 until then.
  std::vector<AudioPort> otherProfileOutputs;
  std::vector<AudioPort> otherProfileInputs;
  std::uint32_t defaultSinkId = 0;
  std::uint32_t defaultSourceId = 0;
  // Processes with a running audio stream (playback or capture), sorted: QoS keeps them out of the hidden tiers.
  std::vector<std::uint32_t> audioPids;
  // Some app's playback stream is running; the spectrum captures the sink monitor only then.
  bool playing = false;

  bool operator==(const AudioState&) const = default;
};

enum class PrivacyCaptureKind : std::uint8_t {
  Microphone,
  Camera,
  Screen,
};

struct PrivacyCapture {
  PrivacyCaptureKind kind = PrivacyCaptureKind::Microphone;
  std::uint32_t nodeId = 0;
  std::string appName;
  std::uint32_t processId = 0;

  bool operator==(const PrivacyCapture&) const = default;
};

struct PrivacyState {
  std::vector<PrivacyCapture> captures;

  bool operator==(const PrivacyState&) const = default;
};

class PipeWireService {
public:
  using ChangeCallback = std::function<void()>;
  using VolumePreviewCallback = std::function<void(bool isInput, std::uint32_t id, float volume, bool muted)>;

  // With `files` it waits for a missing server by watching for its socket, else by trying again and again.
  explicit PipeWireService(FileWatcher* files = nullptr);
  ~PipeWireService();

  PipeWireService(const PipeWireService&) = delete;
  PipeWireService& operator=(const PipeWireService&) = delete;

  void setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }
  void setVolumePreviewCallback(VolumePreviewCallback callback) { m_volumePreviewCallback = std::move(callback); }
  // Runs when headphones leave a card's jack (headphonesUnplugged in audio_route_selection.h).
  // Somebody else is at the screen (switch user): the sound cards close until they are back (AwayProfiles).
  void setAway(bool away);
  void setHeadphonesUnpluggedCallback(ChangeCallback callback) { m_headphonesUnplugged = std::move(callback); }

  // WirePlumber mixer used for device volume/mute (keeps pavucontrol/pulse in sync). Writes made
  // before it finishes connecting are queued and flushed on activation.
  void setWirePlumberMixer(WirePlumberMixer* mixer) { m_wpMixer = mixer; }
  [[nodiscard]] bool serverConnected() const noexcept { return m_core != nullptr && !connectionLost(); }
  // Mono Audio, held by WirePlumber (WirePlumberMixer::monoAudio): empty while it is not there.
  [[nodiscard]] std::optional<bool> monoAudio() const;
  void setMonoAudio(bool mono);

  // Poll integration
  [[nodiscard]] int fd() const noexcept;
  [[nodiscard]] int pollTimeoutMs() const noexcept;
  void dispatch();
  [[nodiscard]] pw_core* coreHandle() const noexcept { return m_core; }
  [[nodiscard]] pw_loop* loop() const noexcept { return m_loop; }
  [[nodiscard]] bool serverSupportsPassiveFollow() const noexcept { return m_serverSupportsPassiveFollow; }
  // True once the first sync with the daemon has completed; stays true across reconnects.
  [[nodiscard]] bool hasConnected() const noexcept { return m_hasConnected; }
  [[nodiscard]] bool registryReady() const noexcept { return std::holds_alternative<Connected>(m_connection); }

  // State
  [[nodiscard]] const AudioState& state() const noexcept { return m_state; }
  [[nodiscard]] const PrivacyState& privacyState() const noexcept { return m_privacyState; }
  [[nodiscard]] const AudioNode* defaultSink() const noexcept;
  [[nodiscard]] const AudioNode* defaultSource() const noexcept;

  // Control
  void setSinkVolume(std::uint32_t id, float volume);
  void setSinkMuted(std::uint32_t id, bool muted);
  [[nodiscard]] std::uint64_t outputSelectionRevision() const { return m_outputSelectionRevision.ticket().id; }
  void requestAutomaticSink(std::uint32_t id, std::uint64_t selectionRevision,
                            std::chrono::steady_clock::time_point expires,
                            std::function<bool(const AudioState&)> stillApplies);
  void setSourceVolume(std::uint32_t id, float volume);
  void setSourceMuted(std::uint32_t id, bool muted);
  void setDefaultSource(std::uint32_t id);
  // Queue the choice without publishing an optimistic default; metadata confirms the switch. id 0 with a port of
  // otherProfileOutputs/Inputs switches the card profile, then makes the port's new node the default.
  [[nodiscard]] bool requestDefaultDevice(std::uint32_t id, AudioPortId port = {});

  // Convenience (operates on default sink/source)
  void setVolume(float volume);
  void setMuted(bool muted);
  void setMicVolume(float volume);
  void setMicMuted(bool muted);
  void emitVolumePreview(bool isInput, std::uint32_t id, float volume) const;

  // Program/application streams (PipeWire "Stream/*/Audio")
  void setProgramOutputVolume(std::uint32_t id, float volume);
  void setProgramOutputMuted(std::uint32_t id, bool muted);
  void moveProgramOutput(std::uint32_t programStreamId, std::uint32_t targetSinkId);
  // Plays every program stream but the reading voice at 30 %, new ones too, until turned off. Their own volumes and
  // mutes stay as they are.
  void setProgramDuck(bool duck);

  // Registers audio-related IPC commands (set/raise/lower-volume, mute, set/raise/lower-mic-volume, mute-mic).
  void registerIpc(IpcService& ipc, std::function<float()> maxVolume);

  [[nodiscard]] std::uint64_t changeSerial() const noexcept { return m_changeVersion; }

  // Called from C callbacks in the .cpp - must be public
  struct DeviceRouteData {
    std::int32_t index = -1;
    std::int32_t device = -1;
    std::uint32_t direction = 0;
    std::int32_t priority = 0;
    std::uint32_t available = SPA_PARAM_AVAILABILITY_unknown;
    bool muted = false;
    std::string portType;
    std::string label;
    std::int32_t profile = -1;
    std::vector<std::int32_t> profiles;
    std::vector<std::int32_t> devices;
  };
  struct DeviceProfileData {
    std::int32_t index = -1;
    std::int32_t priority = 0;
    std::uint32_t available = SPA_PARAM_AVAILABILITY_unknown;
    bool off = false; // the profile named "off": the card stays closed
  };
  struct NodeData {
    PipeWireService* service = nullptr;
    std::uint32_t id = 0;
    std::uint64_t serial = 0;
    std::uint32_t clientId = 0;
    std::string name;
    std::string description;
    std::string applicationName;
    std::string applicationId;
    std::string applicationBinary;
    std::string streamTitle;
    std::string mediaName;
    std::string iconName;
    std::string mediaClass;
    std::string linkGroup;
    std::string targetObject;
    std::uint32_t processId = 0; // application.process.id; 0 when unknown or in another pid namespace (Flatpak)
    bool running = false;
    int speakerCard = -1;
    noctalia::pipewire::SpeakerAutoMute speakerAutoMute;
    bool nodePassive = false;
    bool streamCaptureSink = false;
    bool streamClassificationReady = false;
    bool hasReadablePropsParam = false;
    bool hasReadableRouteParam = false;
    float volume = 1.0F;
    // Software / node-route mute from PipeWire props (SPA_PARAM_Props, node routes). For device nodes
    // swMute mirrors the authoritative mixer-api mute.
    bool swMute = false;
    bool nodeRouteMute = false;
    // Monitor-port mute (SPA_PROP_monitorMute). Route-less virtual sources such as EasyEffects'
    // null-audio-sink capture from monitor ports, which ignore SPA_PROP_mute unless the node sets
    // monitor.channel-volumes.
    bool monitorMute = false;
    // Effective mute for UI (includes device-route mute).
    bool muted = false;
    std::uint32_t channelCount = 0;
    std::uint32_t deviceId = 0;
    // Binds this node to the matching route.device from its card's ParamRoute table.
    std::int32_t profileDevice = -1;
    std::string enhances;
    bool hasRoute = false;
    std::int32_t routeIndex = -1;
    std::int32_t routeDevice = -1;
    std::uint32_t routeDirection = 0;
    std::vector<DeviceRouteData> routes;
    float lastWrittenVolume = -1.0F;
    std::chrono::steady_clock::time_point volumeWriteGuardUntil;
    struct pw_node* proxy = nullptr;
    spa_hook* listener = nullptr;
    // A program stream's gain per channel as the server last told it; ducking scales the soft volume from these.
    std::vector<float> channelGains;
    bool ducked = false;
    // Our own soft volume writes whose Props event is still to come.
    int duckEchoes = 0;
  };
  struct ClientData {
    PipeWireService* service = nullptr;
    std::uint32_t id = 0;
    std::string name;
    std::string appId;
    std::string binary;
    std::string iconName;
    // application.process.id, else the socket peer pid (pipewire.sec.pid); a PulseAudio client's peer is pipewire-pulse.
    std::uint32_t processId = 0;
    struct pw_client* proxy = nullptr;
    spa_hook* listener = nullptr;
  };
  struct DeviceData {
    PipeWireService* service = nullptr;
    std::uint32_t id = 0;
    struct pw_device* proxy = nullptr;
    spa_hook* listener = nullptr;
    std::string name; // device.name
    std::int32_t activeProfile = -1;
    std::vector<DeviceRouteData> routes;
    std::vector<DeviceRouteData> ports;
    std::vector<DeviceProfileData> profiles;
    std::uint32_t enumFlags = 0;
    std::uint32_t profileFlags = 0;
    // A Route re-read in flight: its params collect here until the core sync with this sequence, then replace routes.
    struct RouteRefresh {
      int sequence = 0;
      int activeSeq = -1;
      int portsSeq = -1;
      int profilesSeq = -1;
      int activeProfileSeq = -1;
      std::uint32_t enumFlags = 0;
      std::uint32_t profileFlags = 0;
      std::vector<DeviceRouteData> routes;
      std::vector<DeviceRouteData> ports;
      std::vector<DeviceProfileData> profiles;
    };
    std::optional<RouteRefresh> refresh;
  };
  struct LinkData {
    std::uint32_t id = 0;
    std::uint32_t outputNodeId = 0;
    std::uint32_t inputNodeId = 0;
  };
  void onCoreInfo(const struct pw_core_info* info);
  void onCoreDone(std::uint32_t id, int sequence);
  void onCoreError(std::uint32_t id, int sequence, int result, const char* message);
  void onRegistryGlobal(std::uint32_t id, const char* type, std::uint32_t version, const struct spa_dict* props);
  void onRegistryGlobalRemove(std::uint32_t id);
  void onClientInfo(std::uint32_t id, const struct pw_client_info* info);
  void onDeviceInfo(std::uint32_t id, const struct pw_device_info* info);
  void onDeviceParam(
      std::uint32_t id, int seq, std::uint32_t paramId, const struct spa_pod* param
  );
  void syncAwayProfile(DeviceData& device);
  void commitDeviceRoutes(std::uint32_t id, DeviceData& device, std::vector<DeviceRouteData> routes);
  void onNodeInfo(std::uint32_t id, const struct pw_node_info* info);
  void onNodeParam(
      std::uint32_t id, std::uint32_t paramId, std::uint32_t index, std::uint32_t next, const struct spa_pod* param
  );
  void onEffectiveDefaultMetadata(bool output, std::string name);
  void onConfiguredOutputMetadata() {
    // Initial metadata is a snapshot, not a selection made after a hotplug.
    if (registryReady()) m_outputSelectionRevision.advance();
  }

  // Authoritative device volume/mute from WirePlumber's mixer-api (see setWirePlumberMixer).
  void onMixerVolumeChanged(std::uint32_t id, float volume, bool muted);
  void onTargetObjectMetadata(std::uint32_t subject, const std::string& target);

private:
  [[nodiscard]] bool connectRemote();
  void disconnectRemote(bool notifyState);
  void awaitServer(std::chrono::milliseconds limit);
  void scheduleReconnect();
  void handleConnectionLoss();
  void announceConnection();

  bool m_pendingDefaultAudioDevicePropsEnum = false;
  void enumDefaultAudioDeviceParams();

  void rebuildState();
  void syncDuck();
  void writeSoftVolume(NodeData& nd, float scale);
  bool m_duck = false;
  AudioProfileIntents m_profileIntents;
  void noteManualDefault(AudioProfileIntents::Direction direction);
  void finishProfileSwitch(AudioProfileIntents::Direction direction, const AudioState& next);
  // Resolves a metadata "target.object" value to a sink node id, or 0 when no sink matches.
  [[nodiscard]] std::uint32_t resolveTargetObjectSink(const std::string& target) const;
  void refreshNodeIdentity(NodeData& nd);
  void applyVolumePropsFromDict(NodeData& nd, const spa_dict* props, bool applyMixerFieldsFromDict = true);
  void recomputeEffectiveMute(NodeData& nd);
  void setNodeVolume(std::uint32_t id, float volume);
  void setNodeMuted(std::uint32_t id, bool muted);

  // Target volume for one relative-adjust event: current + base step for a tap, or a
  // repeat-rate-independent velocity ramp accumulated on a gesture-local target while held.
  // `gesture` identifies the control and direction (e.g. sink-up vs mic-down) so switching gesture
  // restarts the ramp from `current`.
  [[nodiscard]] float
  relativeAdjustTarget(int gesture, float baseStep, float direction, float current, float maxVolume);
  struct RelativeAdjust {
    std::chrono::steady_clock::time_point lastAt;
    float target = 0.0F;
    int gesture = 0;
  };
  RelativeAdjust m_relativeAdjust;
  bool queueDefaultNode(std::uint32_t id, std::chrono::steady_clock::time_point expires,
                        std::function<bool(const AudioState&)> stillApplies = {},
                        std::optional<AudioProfileIntents::Ticket> profileTicket = {});

  // Writes a node's volume directly (device nodes via mixer-api, program streams via SPA props) and
  // optimistically updates local state. Returns true if the local volume changed.
  bool applyNodeVolume(std::uint32_t id, float volume);
  // Records a program-stream write so stale SPA_PARAM_Props echoes can be rejected until the daemon
  // confirms it. Device nodes are authoritative through mixer-api and skip this.
  void noteVolumeWritten(NodeData& nd, float volume);

  std::unordered_map<std::string, float> m_userAppVolumes;

  pw_loop* m_loop = nullptr;
  pw_context* m_context = nullptr;
  pw_core* m_core = nullptr;
  pw_registry* m_registry = nullptr;
  struct pw_metadata* m_defaultMetadata = nullptr;

  // Listener hooks (must outlive the objects they listen to)
  spa_hook* m_coreListener = nullptr;
  spa_hook* m_registryListener = nullptr;

  std::string m_serverVersion;
  bool m_serverSupportsPassiveFollow = false;
  // No core; retryAt is when dispatch() connects again.
  struct Disconnected {
    std::optional<std::chrono::steady_clock::time_point> retryAt;
  };
  // Core connected; waits for the reply to the initial core sync.
  struct Syncing {
    int sequence = -1;
  };
  struct Connected {};
  // The core failed; the next dispatch step disconnects it.
  struct Lost {};
  using Connection = std::variant<Disconnected, Syncing, Connected, Lost>;
  // Disconnected -> Syncing -> Connected; Syncing and Connected can become Lost; every state can disconnect.
  bool setConnection(Connection next);
  [[nodiscard]] bool connectionLost() const noexcept { return std::holds_alternative<Lost>(m_connection); }
  [[nodiscard]] bool syncing() const noexcept { return std::holds_alternative<Syncing>(m_connection); }
  Connection m_connection;
  bool m_hasConnected = false;
  std::chrono::milliseconds m_reconnectDelay{250};
  // True while no socket exists and a watch will tell when one does; the watches stand only for that time.
  bool waitForServerSocket();
  void stopSocketWait();
  void onServerSocket();
  FileWatcher* m_files = nullptr;
  std::vector<std::filesystem::path> m_serverSockets;
  std::vector<FileWatcher::WatchId> m_socketWatches;

  std::unordered_map<std::uint32_t, std::unique_ptr<NodeData>> m_nodes;
  std::unordered_map<std::uint32_t, ClientData> m_clients;
  std::unordered_map<std::uint32_t, DeviceData> m_devices;
  std::unordered_map<std::uint32_t, LinkData> m_links;
  // Explicit stream routes from the "default" metadata, keyed by subject node id. Held here rather
  // than on NodeData: the metadata is authoritative and independent of node registration order,
  // while NodeData::targetObject is the node's own creation-time target property.
  std::unordered_map<std::uint32_t, std::string> m_metadataTargetObjects;
  std::vector<std::function<void()>> m_metadataCleanups;
  std::string m_defaultSinkName;
  std::string m_defaultSourceName;
  AudioState m_state;
  PrivacyState m_privacyState;
  ChangeCallback m_changeCallback;
  VolumePreviewCallback m_volumePreviewCallback;
  ChangeCallback m_headphonesUnplugged;
  AwayProfiles m_awayProfiles;
  WirePlumberMixer* m_wpMixer = nullptr;
  RequestEpoch m_graphGeneration;
  RequestEpoch m_outputSelectionRevision;
  std::shared_ptr<void> m_defaultRequestOwner = std::make_shared<int>(0);
  std::uint64_t m_changeVersion = 0;

  void emitChanged();
};
