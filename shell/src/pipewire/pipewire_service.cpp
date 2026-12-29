#include "pipewire/pipewire_service.h"

#include "core/log.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "pipewire/audio_media_class.h"
#include "pipewire/audio_route_selection.h"
#include "pipewire/pipewire_context.h"
#include "pipewire/pipewire_error.h"
#include "pipewire/privacy_capture_classification.h"
#include "pipewire/sound_player.h"
#include "pipewire/wireplumber_mixer.h"
#include "protocols/async_file_writer.h"
#include "util/string_utils.h"
#include "protocols/xdg_dirs.h"

#include <unistd.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <concepts>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <pipewire/device.h>
#include <pipewire/extensions/metadata.h>
#include <pipewire/keys.h>
#include <pipewire/pipewire.h>
#include <ranges>
#include <spa/param/audio/raw.h>
#include <spa/param/param.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <spa/utils/defs.h>
#include <spa/utils/result.h>
#include <spa/utils/type.h>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace {

  // Volume change thresholds.
  constexpr auto kVolumeStepDefault = 0.05F;
  // 30 % on the volume sliders' cubic scale, as a gain.
  constexpr float kDuckGain = 0.3F * 0.3F * 0.3F;
  // The process whose stream is the reading voice.
  constexpr std::string_view kVoiceBinary = "andromeda-speech";
  constexpr auto kVolumeChangeEpsilon = 0.0001F;
  // As long as the Sound page shows "Switching" before it offers a retry.
  constexpr auto kProfileSwitchTimeout = std::chrono::seconds(6);

  // Held-key relative adjustment: accumulate a gesture-local target so async read-back echoes
  // can't rubber-band the ramp; a gap past the window or a direction change restarts the gesture.
  constexpr auto kVolumeHoldWindow = std::chrono::milliseconds(800);
  constexpr auto kVolumeHoldMinIpcInterval = std::chrono::milliseconds(50);

  // Write guard: keep optimistic local volume briefly and ignore echoes within epsilon.
  constexpr auto kVolumeWriteGuardDuration = std::chrono::milliseconds(400);
  constexpr auto kVolumeWriteGuardEpsilon = 0.02F;
  constexpr auto kReconnectInitialDelay = std::chrono::milliseconds(250);
  constexpr auto kReconnectMaxDelay = std::chrono::seconds(5);
  constexpr auto kClosingWait = std::chrono::milliseconds(500);

  [[nodiscard]] bool pipeWireVersionSupportsPassiveFollow(std::string_view version) {
    const auto majorEnd = version.find('.');
    if (majorEnd == std::string_view::npos) {
      return false;
    }

    std::uint32_t major = 0;
    const auto* const begin = version.data();
    const auto* const majorEndPtr = begin + majorEnd;
    const auto [majorPtr, majorError] = std::from_chars(begin, majorEndPtr, major);
    if (majorError != std::errc{} || majorPtr != majorEndPtr) {
      return false;
    }

    std::uint32_t minor = 0;
    const auto* const minorBegin = majorEndPtr + 1;
    const auto* const end = begin + version.size();
    const auto [minorPtr, minorError] = std::from_chars(minorBegin, end, minor);
    if (minorError != std::errc{} || minorPtr == minorBegin) {
      return false;
    }

    return major > 1 || (major == 1 && minor >= 7);
  }

  void onCoreInfo(void* data, const pw_core_info* info) {
    auto* svc = static_cast<PipeWireService*>(data);
    svc->onCoreInfo(info);
  }
  void onCoreDone(void* data, std::uint32_t id, int sequence) {
    auto* svc = static_cast<PipeWireService*>(data);
    svc->onCoreDone(id, sequence);
  }
  void onCoreError(void* data, std::uint32_t id, int sequence, int result, const char* message) {
    auto* svc = static_cast<PipeWireService*>(data);
    svc->onCoreError(id, sequence, result, message);
  }

  const pw_core_events kCoreEvents = {
      .version = PW_VERSION_CORE_EVENTS,
      .info = onCoreInfo,
      .done = onCoreDone,
      .error = onCoreError,
  };

  // Registry events.
  void onRegistryGlobal(
      void* data, std::uint32_t id, std::uint32_t, const char* type, std::uint32_t version, const spa_dict* props
  ) {
    auto* svc = static_cast<PipeWireService*>(data);
    svc->onRegistryGlobal(id, type, version, props);
  }

  void onRegistryGlobalRemove(void* data, std::uint32_t id) {
    auto* svc = static_cast<PipeWireService*>(data);
    svc->onRegistryGlobalRemove(id);
  }

  const pw_registry_events kRegistryEvents = {
      .version = PW_VERSION_REGISTRY_EVENTS,
      .global = onRegistryGlobal,
      .global_remove = onRegistryGlobalRemove,
  };

  void onClientInfo(void* data, const pw_client_info* info) {
    auto* client = static_cast<PipeWireService::ClientData*>(data);
    client->service->onClientInfo(client->id, info);
  }

  const pw_client_events kClientEvents = {
      .version = PW_VERSION_CLIENT_EVENTS,
      .info = onClientInfo,
      .permissions = nullptr,
  };

  // Device events
  void onDeviceInfo(void* data, const pw_device_info* info) {
    auto* dev = static_cast<PipeWireService::DeviceData*>(data);
    dev->service->onDeviceInfo(dev->id, info);
  }

  void onDeviceParam(void* data, int seq, std::uint32_t id, std::uint32_t, std::uint32_t, const spa_pod* param) {
    auto* dev = static_cast<PipeWireService::DeviceData*>(data);
    dev->service->onDeviceParam(dev->id, seq, id, param);
  }

  const pw_device_events kDeviceEvents = {
      .version = PW_VERSION_DEVICE_EVENTS,
      .info = onDeviceInfo,
      .param = onDeviceParam,
  };

  // Node events.
  void onNodeInfo(void* data, const pw_node_info* info) {
    auto* nd = static_cast<PipeWireService::NodeData*>(data);
    nd->service->onNodeInfo(nd->id, info);
  }

  void onNodeParam(void* data, int, std::uint32_t id, std::uint32_t index, std::uint32_t next, const spa_pod* param) {
    auto* nd = static_cast<PipeWireService::NodeData*>(data);
    nd->service->onNodeParam(nd->id, id, index, next, param);
  }

  const pw_node_events kNodeEvents = {
      .version = PW_VERSION_NODE_EVENTS,
      .info = onNodeInfo,
      .param = onNodeParam,
  };

  // default.audio.{sink,source} values are often JSON {"name":"…"} but may be a plain node.name string.
  std::string extractDefaultMetadataNodeName(std::string_view val) {
    constexpr std::string_view kNameKey = "\"name\"";
    const auto namePos = val.find(kNameKey);
    if (namePos != std::string_view::npos) {
      const auto colonPos = val.find(':', namePos + kNameKey.size());
      if (colonPos != std::string_view::npos) {
        std::size_t i = colonPos + 1;
        while (i < val.size() && (val[i] == ' ' || val[i] == '\t')) {
          ++i;
        }
        if (i < val.size() && val[i] == '"') {
          const std::size_t v0 = i + 1;
          const auto v1 = val.find('"', v0);
          if (v1 != std::string_view::npos && v1 > v0) {
            return std::string(val.substr(v0, v1 - v0));
          }
        }
      }
    }

    std::string_view s = val;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' || s.front() == '\r')) {
      s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r')) {
      s.remove_suffix(1);
    }
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
      s = s.substr(1, s.size() - 2);
      while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
      }
      while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
      }
    }
    if (!s.empty()) {
      const char c = s.front();
      if (c != '{' && c != '[') {
        return std::string(s);
      }
    }
    return {};
  }

  // Default sink/source metadata.
  struct MetadataData {
    PipeWireService* service = nullptr;
    struct pw_metadata* proxy = nullptr;
    spa_hook* listener = nullptr;
  };

  constexpr Logger kLog("pipewire");

  // Deprecated per-stream routing key in the "default" metadata; PipeWire ships no PW_KEY_* for it.
  constexpr auto kMetadataTargetNodeKey = "target.node";

  int onMetadataProperty(void* data, std::uint32_t subject, const char* key, const char*, const char* value) {
    if (key == nullptr) {
      return 0;
    }
    auto* md = static_cast<MetadataData*>(data);

    if (subject == PW_ID_CORE && std::strcmp(key, "default.configured.audio.sink") == 0) {
      md->service->onConfiguredOutputMetadata();
      return 0;
    }

    const bool output = std::strcmp(key, "default.audio.sink") == 0;
    if (subject == PW_ID_CORE && (output || std::strcmp(key, "default.audio.source") == 0)) {
      auto name = value != nullptr ? extractDefaultMetadataNodeName(value) : std::string{};
      if (value == nullptr || !name.empty()) {
        md->service->onEffectiveDefaultMetadata(output, std::move(name));
      }
      return 0;
    }

    if (std::strcmp(key, PW_KEY_TARGET_OBJECT) == 0) {
      // value == nullptr means the property was cleared (route reset to default).
      md->service->onTargetObjectMetadata(subject, value != nullptr ? std::string(value) : std::string{});
      return 0;
    }

    return 0;
  }

  const pw_metadata_events kMetadataEvents = {
      .version = PW_VERSION_METADATA_EVENTS,
      .property = onMetadataProperty,
  };

  std::string dictGet(const spa_dict* dict, const char* key) {
    if (dict == nullptr) {
      return {};
    }
    const char* val = spa_dict_lookup(dict, key);
    return val != nullptr ? std::string(val) : std::string{};
  }

  bool dictHas(const spa_dict* dict, const char* key) {
    return dict != nullptr && spa_dict_lookup(dict, key) != nullptr;
  }

  [[nodiscard]] bool isTruthyPipeWireProp(std::string_view value) { return value == "true" || value == "1"; }

  bool applyStreamFilterPropsFromDict(PipeWireService::NodeData& nd, const spa_dict* props, bool mergeOnly) {
    if (props == nullptr) {
      return false;
    }

    bool changed = false;
    auto updateStringField = [&](std::string& field, const char* key) {
      if (mergeOnly && !dictHas(props, key)) {
        return;
      }
      std::string value = dictGet(props, key);
      if (field != value) {
        field = std::move(value);
        changed = true;
      }
    };

    updateStringField(nd.linkGroup, PW_KEY_NODE_LINK_GROUP);

    const bool hasTargetObject = dictHas(props, PW_KEY_TARGET_OBJECT);
    const bool hasNodeTarget = dictHas(props, "node.target");
    if (!mergeOnly || hasTargetObject || hasNodeTarget) {
      std::string target = dictGet(props, PW_KEY_TARGET_OBJECT);
      if (target.empty()) {
        target = dictGet(props, "node.target");
      }
      if (nd.targetObject != target) {
        nd.targetObject = std::move(target);
        changed = true;
      }
    }

    if (!mergeOnly || dictHas(props, PW_KEY_NODE_PASSIVE)) {
      const bool passive = isTruthyPipeWireProp(dictGet(props, PW_KEY_NODE_PASSIVE));
      if (nd.nodePassive != passive) {
        nd.nodePassive = passive;
        changed = true;
      }
    }

    if (!mergeOnly || dictHas(props, "stream.capture.sink")) {
      const bool captureSink = isTruthyPipeWireProp(dictGet(props, "stream.capture.sink"));
      if (nd.streamCaptureSink != captureSink) {
        nd.streamCaptureSink = captureSink;
        changed = true;
      }
    }
    return changed;
  }

  template <std::integral T> T parseIntegerOr(const std::string& value, T fallback) {
    if (value.empty()) {
      return fallback;
    }
    T out = fallback;
    const auto* begin = value.data();
    const auto* end = value.data() + value.size();
    const auto [ptr, ec] = std::from_chars(begin, end, out);
    if (ec != std::errc{} || ptr != end) {
      return fallback;
    }
    return out;
  }

  std::uint32_t parseUint32Or(const std::string& value, std::uint32_t fallback = 0) {
    return parseIntegerOr(value, fallback);
  }

  std::uint64_t parseUint64Or(const std::string& value, std::uint64_t fallback = 0) {
    return parseIntegerOr(value, fallback);
  }

  std::int32_t parseInt32Or(const std::string& value, std::int32_t fallback = kAnyProfileDevice) {
    return parseIntegerOr(value, fallback);
  }

  std::optional<float> parseFloat(const std::string& value) {
    if (value.empty()) {
      return std::nullopt;
    }
    return StringUtils::parseDotDecimal<float>(value);
  }

  std::optional<bool> parseBool(const std::string& value) {
    if (value.empty()) {
      return std::nullopt;
    }
    if (value == "1" || value == "true" || value == "yes" || value == "on") {
      return true;
    }
    if (value == "0" || value == "false" || value == "no" || value == "off") {
      return false;
    }
    return std::nullopt;
  }

  bool applyClientPropsFromDict(PipeWireService::ClientData& client, const spa_dict* props) {
    if (props == nullptr) {
      return false;
    }

    bool changed = false;
    auto assignIfBetter = [&changed](std::string& field, std::string value) {
      if (!value.empty() && field != value) {
        field = std::move(value);
        changed = true;
      }
    };

    std::string name = dictGet(props, "application.name");
    if (name.empty()) {
      name = dictGet(props, "client.name");
    }
    assignIfBetter(client.name, std::move(name));

    std::string appId = dictGet(props, "application.id");
    if (appId.ends_with(".desktop")) {
      appId.erase(appId.size() - std::string_view(".desktop").size());
    }
    assignIfBetter(client.appId, std::move(appId));

    assignIfBetter(client.binary, dictGet(props, "application.process.binary"));

    std::uint32_t processId = parseUint32Or(dictGet(props, "application.process.id"));
    if (processId == 0) {
      processId = parseUint32Or(dictGet(props, "pipewire.sec.pid"));
    }
    if (processId != 0 && processId != client.processId) {
      client.processId = processId;
      changed = true;
    }

    std::string iconName = dictGet(props, "application.icon-name");
    if (iconName.empty()) {
      iconName = dictGet(props, "node.icon-name");
    }
    assignIfBetter(client.iconName, std::move(iconName));

    return changed;
  }

  void parseVolumeArrayProp(const spa_pod_prop* prop, float& outVolume, std::uint32_t* outChannelCount = nullptr) {
    if (prop == nullptr) {
      return;
    }
    std::uint32_t nVals = 0;
    std::uint32_t choiceType = SPA_CHOICE_None;
    const spa_pod* inner = spa_pod_get_values(&prop->value, &nVals, &choiceType);
    (void)nVals;
    (void)choiceType;
    if (inner == nullptr) {
      return;
    }
    if (spa_pod_is_array(inner)) {
      const auto* arr = reinterpret_cast<const spa_pod_array*>(inner);
      const auto n = static_cast<std::uint32_t>(SPA_POD_ARRAY_N_VALUES(arr));
      const std::uint32_t elemSize = SPA_POD_ARRAY_VALUE_SIZE(arr);
      const std::uint32_t elemType = SPA_POD_ARRAY_VALUE_TYPE(arr);
      if (n > 0 && elemType == SPA_TYPE_Float && elemSize == sizeof(float)) {
        const auto* samples = static_cast<const float*>(SPA_POD_ARRAY_VALUES(arr));
        float maxVol = 0.0F;
        for (std::uint32_t i = 0; i < n; ++i) {
          const float cubic = samples[i];
          const float linear = std::cbrt(std::max(0.0F, cubic));
          maxVol = std::max(linear, maxVol);
        }
        outVolume = maxVol;
        if (outChannelCount != nullptr) {
          *outChannelCount = n;
        }
        return;
      }
    }
    float cubic = 0.0F;
    if (spa_pod_get_float(inner, &cubic) == 0) {
      outVolume = std::cbrt(std::max(0.0F, cubic));
      if (outChannelCount != nullptr) {
        *outChannelCount = 1;
      }
    }
  }

  struct ParsedPropsVolumes {
    float channelVol = 1.0F;
    float scalarVol = 1.0F;
    float softVol = 1.0F;
    std::uint32_t channelCount = 0;
    bool hasChannel = false;
    bool hasScalar = false;
    bool hasSoft = false;
  };

  void parsePropsObjectVolumeFields(const spa_pod* propsPod, ParsedPropsVolumes basis, ParsedPropsVolumes* out) {
    *out = basis;
    out->hasChannel = false;
    out->hasScalar = false;
    out->hasSoft = false;
    if (propsPod == nullptr) {
      return;
    }
    auto* obj = reinterpret_cast<spa_pod_object*>(const_cast<spa_pod*>(propsPod));
    spa_pod_prop* prop = nullptr;
    SPA_POD_OBJECT_FOREACH(obj, prop) {
      if (prop->key == SPA_PROP_channelVolumes) {
        parseVolumeArrayProp(prop, out->channelVol, &out->channelCount);
        out->hasChannel = true;
      } else if (prop->key == SPA_PROP_volume) {
        std::uint32_t nVals = 0;
        std::uint32_t choiceType = SPA_CHOICE_None;
        const spa_pod* inner = spa_pod_get_values(&prop->value, &nVals, &choiceType);
        (void)nVals;
        (void)choiceType;
        float cubic = 0.0F;
        if (inner != nullptr && spa_pod_get_float(inner, &cubic) == 0) {
          out->scalarVol = std::cbrt(std::max(0.0F, cubic));
          out->hasScalar = true;
        }
      } else if (prop->key == SPA_PROP_softVolumes) {
        parseVolumeArrayProp(prop, out->softVol);
        out->hasSoft = true;
      }
    }
  }

  // The soft volume stands at the duck gain under every channel's volume.
  bool softVolumeLowered(const spa_pod* param, const std::vector<float>& gains) {
    const spa_pod_prop* prop = spa_pod_find_prop(param, nullptr, SPA_PROP_softVolumes);
    if (prop == nullptr) {
      return false;
    }
    std::array<float, SPA_AUDIO_MAX_CHANNELS> soft{};
    const std::uint32_t count = spa_pod_copy_array(&prop->value, SPA_TYPE_Float, soft.data(), soft.size());
    return std::ranges::equal(std::span(soft).first(count), gains, [](float lowered, float gain) {
      return std::abs(lowered - gain * kDuckGain) <= gain * kDuckGain * 0.01F;
    });
  }

  void mergeParsedVolumesIntoNode(PipeWireService::NodeData& nd, const ParsedPropsVolumes& p) {
    if (p.hasChannel) {
      nd.volume = p.channelVol;
      nd.channelCount = p.channelCount;
    } else if (p.hasScalar) {
      nd.volume = p.scalarVol;
    } else if (p.hasSoft) {
      nd.volume = p.softVol;
    }
  }

  [[nodiscard]] float resolvedVolume(const ParsedPropsVolumes& p) {
    if (p.hasChannel) {
      return p.channelVol;
    }
    if (p.hasScalar) {
      return p.scalarVol;
    }
    if (p.hasSoft) {
      return p.softVol;
    }
    return -1.0F;
  }

  [[nodiscard]] bool shouldRejectVolumeWrite(const PipeWireService::NodeData& nd, float candidateVol) {
    if (nd.lastWrittenVolume < 0.0F) {
      return false;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= nd.volumeWriteGuardUntil) {
      return false;
    }
    return std::abs(candidateVol - nd.lastWrittenVolume) > kVolumeWriteGuardEpsilon;
  }

  void confirmVolumeWrite(PipeWireService::NodeData& nd, float candidateVol) {
    if (nd.lastWrittenVolume < 0.0F) {
      return;
    }
    if (std::abs(candidateVol - nd.lastWrittenVolume) <= kVolumeWriteGuardEpsilon) {
      nd.volumeWriteGuardUntil = {};
    }
  }

  bool mergeIncomingVolumes(PipeWireService::NodeData& nd, const ParsedPropsVolumes& p) {
    const float candidate = resolvedVolume(p);
    if (candidate >= 0.0F && shouldRejectVolumeWrite(nd, candidate)) {
      return false;
    }
    mergeParsedVolumesIntoNode(nd, p);
    if (candidate >= 0.0F) {
      confirmVolumeWrite(nd, candidate);
    }
    return true;
  }

  // Device ParamRoute updates are per-direction; applying every route's volume to all nodes on the same
  // device.id merges playback and capture on combo hardware (see activeRouteForDirection).
  [[nodiscard]] bool routeVolumeDirectionMatchesNode(std::string_view mediaClass, std::uint32_t routeDirection) {
    if (mediaClass == "Audio/Sink") {
      return routeDirection == SPA_DIRECTION_OUTPUT;
    }
    if (mediaClass == "Audio/Source") {
      return routeDirection == SPA_DIRECTION_INPUT;
    }
    return true;
  }

  // SPA_PARAM_ROUTE_info is a struct of a count followed by that many key/value string pairs.
  void upsertRoute(std::vector<PipeWireService::DeviceRouteData>& routes, PipeWireService::DeviceRouteData route) {
    const std::int32_t lookupIndex = route.index >= 0 ? route.index : -1;
    if (lookupIndex < 0) {
      return;
    }
    const auto existing = std::ranges::find(routes, lookupIndex, &PipeWireService::DeviceRouteData::index);
    if (existing == routes.end()) {
      routes.push_back(route);
      return;
    }
    *existing = route;
  }

  [[nodiscard]] std::uint32_t routeDirectionForMediaClass(std::string_view mediaClass) {
    if (mediaClass == "Audio/Source") {
      return SPA_DIRECTION_INPUT;
    }
    if (mediaClass == "Audio/Sink") {
      return SPA_DIRECTION_OUTPUT;
    }
    return 0;
  }

  constexpr auto kPrivacyAudioNodeClasses = std::to_array<std::string_view>({
      "Stream/Input/Audio",
  });

  constexpr auto kMicrophoneSourceClasses = std::to_array<std::string_view>({
      "Audio/Source",
  });

  constexpr auto kCameraSourceClasses = std::to_array<std::string_view>({
      "Video/Source",
  });

  constexpr auto kVideoCaptureConsumerClasses = std::to_array<std::string_view>({
      "Stream/Input/Video",
  });

  constexpr auto kScreenShareNamePrefixes = std::to_array<std::string_view>({
      "xdpw-stream",
      "xdph-streaming",
      "gsr-default",
      "game capture",
      "screen",
      "desktop",
      "display",
      "cast",
      "webrtc",
  });

  constexpr auto kScreenShareExactNames = std::to_array<std::string_view>({
      "gsr-default_output",
  });

  constexpr auto kScreenShareWeakNamePrefixes = std::to_array<std::string_view>({
      "v4l2",
  });

  constexpr auto kScreenShareNameFragments = std::to_array<std::string_view>({
      "screen-cast",
      "screen-capture",
      "desktop-capture",
      "monitor-capture",
      "window-capture",
      "game-capture",
  });

  bool isProgramStreamClass(std::string_view mediaClass) { return mediaClass == "Stream/Output/Audio"; }

  [[nodiscard]] bool isPrivacyCandidateClass(std::string_view mediaClass) {
    return std::ranges::contains(kPrivacyAudioNodeClasses, mediaClass)
        || (mediaClass.contains("Video") && !mediaClass.contains("Audio"));
  }

  [[nodiscard]] std::string lowercaseAscii(std::string_view value) {
    std::string out(value);
    std::ranges::transform(out, out.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return out;
  }

  [[nodiscard]] bool matchesScreenShareName(std::string_view mediaName, bool includeWeakPrefixes) {
    if (mediaName.empty()) {
      return false;
    }

    const std::string lower = lowercaseAscii(mediaName);
    return std::ranges::any_of(
               kScreenShareNamePrefixes, [&lower](std::string_view prefix) { return lower.starts_with(prefix); }
           )
        || (includeWeakPrefixes
            && std::ranges::any_of(
                kScreenShareWeakNamePrefixes, [&lower](std::string_view prefix) { return lower.starts_with(prefix); }
            ))
        || std::ranges::contains(kScreenShareExactNames, lower)
        || std::ranges::any_of(kScreenShareNameFragments, [&lower](std::string_view fragment) {
             return lower.contains(fragment);
           });
  }

  [[nodiscard]] bool isMicrophoneSource(const PipeWireService::NodeData& nd) {
    return std::ranges::contains(kMicrophoneSourceClasses, nd.mediaClass);
  }

  [[nodiscard]] bool isAudioCaptureConsumer(const PipeWireService::NodeData& nd) {
    return noctalia::pipewire::isPrivacyAudioCaptureConsumer({
        .mediaClass = nd.mediaClass,
        .linkGroup = nd.linkGroup,
        .nodePassive = nd.nodePassive,
        .streamCaptureSink = nd.streamCaptureSink,
    });
  }

  [[nodiscard]] bool isCameraSource(const PipeWireService::NodeData& nd) {
    return std::ranges::contains(kCameraSourceClasses, nd.mediaClass);
  }

  [[nodiscard]] bool isVideoCaptureConsumer(const PipeWireService::NodeData& nd) {
    return std::ranges::contains(kVideoCaptureConsumerClasses, nd.mediaClass);
  }

  [[nodiscard]] bool isScreenSource(const PipeWireService::NodeData& nd) {
    if (!nd.mediaClass.contains("Video") || nd.mediaClass.contains("Audio")) {
      return false;
    }

    if (matchesScreenShareName(nd.mediaName, true) || matchesScreenShareName(nd.streamTitle, false)) {
      return true;
    }

    if (isCameraSource(nd)) {
      return matchesScreenShareName(nd.name, false);
    }
    return matchesScreenShareName(nd.name, true);
  }

  [[nodiscard]] std::string privacyAppName(const PipeWireService::NodeData& nd) {
    if (!nd.applicationName.empty()) {
      return nd.applicationName;
    }
    if (!nd.streamTitle.empty()) {
      return nd.streamTitle;
    }
    if (!nd.description.empty()) {
      return nd.description;
    }
    return nd.name;
  }

  [[nodiscard]] std::optional<PrivacyCaptureKind>
  classifyPrivacyCapture(const PipeWireService::NodeData& source, const PipeWireService::NodeData& consumer) {
    if (isMicrophoneSource(source) && isAudioCaptureConsumer(consumer)) {
      return PrivacyCaptureKind::Microphone;
    }

    if (isScreenSource(source) && isVideoCaptureConsumer(consumer)) {
      return PrivacyCaptureKind::Screen;
    }

    if (isCameraSource(source) && isVideoCaptureConsumer(consumer)) {
      return PrivacyCaptureKind::Camera;
    }

    return std::nullopt;
  }

  // QEMU's libvirt PipeWire backend (node.name "qemu-system-<arch>") is a program stream that needs
  // special handling: it sets target.object and never sets application.name.
  [[nodiscard]] bool isQemuStreamNode(const PipeWireService::NodeData& nd) {
    return isProgramStreamClass(nd.mediaClass) && nd.name.starts_with("qemu-system-");
  }

  [[nodiscard]] bool hasProgramStreamIdentity(const PipeWireService::NodeData& nd) {
    if (isQemuStreamNode(nd)) {
      return true;
    }
    return !nd.applicationName.empty() || !nd.applicationId.empty() || !nd.applicationBinary.empty();
  }

  [[nodiscard]] bool isProgramOutputNode(const PipeWireService::NodeData& nd) {
    // Match the "Streams" pavucontrol shows: Stream/Output/Audio without node.link-group /
    // node.passive (loopback and filter endpoints). Streams that pin a sink via target.object
    // (Telegram/OpenAL, etc.) stay visible when they have client/app identity; anonymous
    // target.object nodes are still treated as filter plumbing.
    if (!isProgramStreamClass(nd.mediaClass) || !nd.streamClassificationReady) {
      return false;
    }
    if (!nd.linkGroup.empty() || nd.nodePassive || nd.name == SoundPlayer::kStreamName) {
      return false;
    }
    if (!nd.targetObject.empty() && !hasProgramStreamIdentity(nd)) {
      return false;
    }
    return true;
  }


  // Kept for a shell that restarts while somebody else is at the screen: it must still open the cards again.
  std::filesystem::path awayProfilesPath() {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path{} : std::filesystem::path(runtime) / "andromeda/away-sound";
  }

  void storeAwayProfiles(const AwayProfiles& profiles) {
    const std::filesystem::path path = awayProfilesPath();
    std::error_code ec;
    if (path.empty()) {
      return;
    }
    if (profiles.empty()) {
      std::filesystem::remove(path, ec);
    } else if (!andromeda::writeFileReplacing(path, profiles.text())) {
      kLog.warn("cannot save the profiles of the closed sound cards");
    }
  }

  // Where libpipewire looks for the server. Empty when the remote is configured as anything but one name or path.
  std::vector<std::filesystem::path> serverSockets(pw_context* context) {
    const char* remote = std::getenv("PIPEWIRE_REMOTE");
    if (remote == nullptr || *remote == '\0') {
      if (pw_properties_get(pw_context_get_properties(context), PW_KEY_REMOTE_NAME) != nullptr) {
        return {};
      }
      remote = PW_DEFAULT_REMOTE;
    }
    const std::filesystem::path name(remote);
    if (name.is_absolute()) {
      return {name};
    }
    if (std::string_view(remote).find_first_of("[]{},\" ") != std::string_view::npos) {
      return {};
    }
    std::vector<std::filesystem::path> sockets;
    for (const char* variable : {"PIPEWIRE_RUNTIME_DIR", "XDG_RUNTIME_DIR", "USERPROFILE"}) {
      if (const char* dir = std::getenv(variable); dir != nullptr) {
        sockets.push_back(std::filesystem::path(dir) / name);
        break;
      }
    }
    sockets.push_back(std::filesystem::path("/run/pipewire") / name);
    return sockets;
  }

  bool socketExists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
  }
} // namespace

PipeWireService::PipeWireService(FileWatcher* files) : m_files(files) {
  pw_init(nullptr, nullptr);

  if (std::ifstream file(awayProfilesPath()); file) {
    m_awayProfiles.read(std::string(std::istreambuf_iterator<char>(file), {}));
    // Until setAway says who is at the screen.
    m_awayProfiles.leave();
  }
  noctalia::pipewire::SpeakerAutoMute::recover();

  m_loop = pw_loop_new(nullptr);
  if (m_loop == nullptr) {
    throw std::runtime_error("pipewire: failed to create loop");
  }

  m_context = pw_context_new(
      m_loop,
      pw_properties_new(noctalia::pipewire::kContextRtModuleKey, noctalia::pipewire::kContextRtModuleDisabled, nullptr),
      0
  );
  if (m_context == nullptr) {
    pw_loop_destroy(m_loop);
    throw std::runtime_error("pipewire: failed to create context");
  }

  m_serverSockets = serverSockets(m_context);
  pw_loop_enter(m_loop);
  if (!connectRemote()) {
    kLog.warn("PipeWire daemon unavailable at startup");
    scheduleReconnect();
  }
}

PipeWireService::~PipeWireService() {
  m_changeCallback = {};
  m_volumePreviewCallback = {};
  m_headphonesUnplugged = {};
  stopSocketWait();
  setProgramDuck(false);
  awaitServer(kClosingWait);
  m_defaultRequestOwner.reset();
  disconnectRemote(false);
  if (m_context != nullptr) {
    pw_context_destroy(m_context);
  }
  if (m_loop != nullptr) {
    pw_loop_leave(m_loop);
    pw_loop_destroy(m_loop);
  }

  pw_deinit();
}

// The server drops what a client wrote when the client hangs up before it is read: leave only once it has answered.
void PipeWireService::awaitServer(std::chrono::milliseconds limit) {
  if (m_core == nullptr || connectionLost()) {
    return;
  }
  struct Answer {
    int sequence = 0;
    bool seen = false;
  } answer;
  static constexpr pw_core_events kEvents = {
      .version = PW_VERSION_CORE_EVENTS,
      .done =
          [](void* data, std::uint32_t id, int sequence) {
            auto* waiting = static_cast<Answer*>(data);
            waiting->seen = waiting->seen || (id == PW_ID_CORE && sequence == waiting->sequence);
          },
  };
  spa_hook listener{};
  pw_core_add_listener(m_core, &listener, &kEvents, &answer);
  answer.sequence = pw_core_sync(m_core, PW_ID_CORE, 0);
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (answer.sequence >= 0 && !answer.seen && !connectionLost()) {
    const auto left =
        std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) {
      kLog.warn("the daemon did not answer before closing");
      break;
    }
    pw_loop_iterate(m_loop, static_cast<int>(left));
  }
  spa_hook_remove(&listener);
}

bool PipeWireService::connectRemote() {
  if (m_core != nullptr || m_context == nullptr || m_loop == nullptr) {
    return m_core != nullptr;
  }

  m_serverVersion.clear();
  m_serverSupportsPassiveFollow = false;

  m_core = pw_context_connect(m_context, nullptr, 0);
  if (m_core == nullptr) {
    return false;
  }

  m_coreListener = new spa_hook{};
  spa_zero(*m_coreListener);
  pw_core_add_listener(m_core, m_coreListener, &kCoreEvents, this);

  m_registry = pw_core_get_registry(m_core, PW_VERSION_REGISTRY, 0);
  if (m_registry == nullptr) {
    disconnectRemote(false);
    return false;
  }

  m_registryListener = new spa_hook{};
  spa_zero(*m_registryListener);
  pw_registry_add_listener(m_registry, m_registryListener, &kRegistryEvents, this);

  const int syncSequence = pw_core_sync(m_core, PW_ID_CORE, 0);
  setConnection(Syncing{.sequence = syncSequence});
  if (syncSequence < 0) {
    setConnection(Lost{});
  }

  if (connectionLost()) {
    disconnectRemote(true);
    return false;
  }

  m_reconnectDelay = kReconnectInitialDelay;

  while (pw_loop_iterate(m_loop, 0) > 0) {
  }
  if (connectionLost()) {
    disconnectRemote(true);
    return false;
  }
  rebuildState();
  return true;
}

void PipeWireService::disconnectRemote(bool notifyState) {
  m_graphGeneration.advance();
  m_outputSelectionRevision.advance();
  m_pendingDefaultAudioDevicePropsEnum = false;
  setConnection(Disconnected{});

  // Destroy node proxies and their listeners.
  for (auto& [id, nd] : m_nodes) {
    (void)id;
    if (nd->listener != nullptr) {
      spa_hook_remove(nd->listener);
      delete nd->listener;
    }
    if (nd->proxy != nullptr) {
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(nd->proxy));
    }
  }
  m_nodes.clear();

  for (auto& [id, client] : m_clients) {
    (void)id;
    if (client.listener != nullptr) {
      spa_hook_remove(client.listener);
      delete client.listener;
    }
    if (client.proxy != nullptr) {
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(client.proxy));
    }
  }
  m_clients.clear();

  for (auto& [id, device] : m_devices) {
    (void)id;
    if (device.listener != nullptr) {
      spa_hook_remove(device.listener);
      delete device.listener;
    }
    if (device.proxy != nullptr) {
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(device.proxy));
    }
  }
  m_devices.clear();
  m_profileIntents.reset();
  m_links.clear();
  m_metadataTargetObjects.clear();

  for (auto& cleanup : m_metadataCleanups) {
    cleanup();
  }
  m_metadataCleanups.clear();
  m_defaultMetadata = nullptr;
  m_defaultSinkName.clear();
  m_defaultSourceName.clear();

  if (notifyState) {
    rebuildState();
  } else {
    m_state = {};
    m_privacyState = {};
  }

  if (m_registryListener != nullptr) {
    spa_hook_remove(m_registryListener);
    delete m_registryListener;
    m_registryListener = nullptr;
  }

  if (m_registry != nullptr) {
    pw_proxy_destroy(reinterpret_cast<pw_proxy*>(m_registry));
    m_registry = nullptr;
  }
  if (m_coreListener != nullptr) {
    spa_hook_remove(m_coreListener);
    delete m_coreListener;
    m_coreListener = nullptr;
  }
  if (m_core != nullptr) {
    pw_core_disconnect(m_core);
    m_core = nullptr;
  }

  m_serverVersion.clear();
  m_serverSupportsPassiveFollow = false;
}

bool PipeWireService::setConnection(Connection next) {
  const bool valid = std::visit(
      []<typename From, typename To>(const From&, const To&) {
        if constexpr (std::is_same_v<To, Disconnected>) {
          return true;
        } else if constexpr (std::is_same_v<To, Syncing>) {
          return std::is_same_v<From, Disconnected>;
        } else if constexpr (std::is_same_v<To, Connected>) {
          return std::is_same_v<From, Syncing>;
        } else {
          return !std::is_same_v<From, Disconnected>;
        }
      },
      m_connection, next
  );
  if (valid) {
    m_connection = std::move(next);
  }
  return valid;
}

void PipeWireService::onCoreInfo(const pw_core_info* info) {
  if (info == nullptr || info->version == nullptr) {
    kLog.warn("received PipeWire core info without a version");
    return;
  }
  m_serverVersion = info->version;
  m_serverSupportsPassiveFollow = pipeWireVersionSupportsPassiveFollow(m_serverVersion);
}

void PipeWireService::onCoreDone(std::uint32_t id, int sequence) {
  const auto* sync = std::get_if<Syncing>(&m_connection);
  if (id == PW_ID_CORE && sync != nullptr && sequence == sync->sequence) {
    setConnection(Connected{});
    enumDefaultAudioDeviceParams();
    announceConnection();
  }
  if (id != PW_ID_CORE) {
    return;
  }
  for (auto& [deviceId, device] : m_devices) {
    if (device.refresh.has_value() && device.refresh->sequence == sequence) {
      std::vector<DeviceRouteData> routes = std::move(device.refresh->routes);
      if (device.refresh->portsSeq >= 0 || device.refresh->enumFlags == 0) {
        device.ports = std::move(device.refresh->ports);
        device.enumFlags = device.refresh->enumFlags;
      }
      if (device.refresh->profilesSeq >= 0 || device.refresh->profileFlags == 0) {
        device.profiles = std::move(device.refresh->profiles);
        device.profileFlags = device.refresh->profileFlags;
      }
      device.refresh.reset();
      syncAwayProfile(device);
      commitDeviceRoutes(deviceId, device, std::move(routes));
      return;
    }
  }
}

void PipeWireService::setAway(bool away) {
  if (away == m_awayProfiles.away()) {
    return;
  }
  kLog.info("{}", away ? "somebody else is at the screen: closing the sound cards" : "back: opening the sound cards");
  away ? m_awayProfiles.leave() : m_awayProfiles.back();
  for (auto& [id, device] : m_devices) {
    syncAwayProfile(device);
  }
}

void PipeWireService::syncAwayProfile(DeviceData& device) {
  const auto off = std::ranges::find(device.profiles, true, &DeviceProfileData::off);
  if (off == device.profiles.end() || device.proxy == nullptr) {
    return;
  }
  const auto profile =
      m_awayProfiles.wanted({.name = device.name, .active = device.activeProfile, .off = off->index});
  if (!profile) {
    return;
  }
  // Not saved: WirePlumber keeps the profile the user chose.
  alignas(8) std::uint8_t buffer[128];
  spa_pod_builder builder;
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));
  const auto* pod = buildProfileRequest(builder, *profile);
  if (pod == nullptr || pw_device_set_param(device.proxy, SPA_PARAM_Profile, 0, pod) < 0) {
    kLog.warn("sound card {}: profile {} not set", device.name, *profile);
  }
  storeAwayProfiles(m_awayProfiles);
}

void PipeWireService::announceConnection() {
  const bool reconnected = m_hasConnected;
  m_hasConnected = true;

  if (m_serverVersion.empty()) {
    kLog.warn("daemon version unavailable; using node.passive=true for the spectrum stream");
  } else if (reconnected) {
    kLog.info("reconnected to daemon {}", m_serverVersion);
  } else {
    kLog.info("connected to daemon {} (client library {})", m_serverVersion, pw_get_library_version());
  }
  // hasConnected() turns true here even when no node changed.
  emitChanged();
}

void PipeWireService::onCoreError(std::uint32_t id, int sequence, int result, const char* message) {
  const char* const detail = message != nullptr ? message : "unknown";
  switch (noctalia::pipewire::classifyError(id, result)) {
  case noctalia::pipewire::ErrorDisposition::Reconnect:
    kLog.warn("core connection error seq={} result={} ({}): {}", sequence, result, spa_strerror(result), detail);
    setConnection(Lost{});
    return;
  case noctalia::pipewire::ErrorDisposition::StaleObject:
    kLog.debug("request target {} seq={} no longer available: {}", id, sequence, detail);
    return;
  case noctalia::pipewire::ErrorDisposition::Report:
    break;
  }

  kLog.warn("PipeWire error id={} seq={} result={} ({}): {}", id, sequence, result, spa_strerror(result), detail);
}

int PipeWireService::fd() const noexcept {
  if (m_loop == nullptr || m_core == nullptr) {
    return -1;
  }
  auto* loop = m_loop;
  return pw_loop_get_fd(loop);
}

int PipeWireService::pollTimeoutMs() const noexcept {
  const auto* disconnected = std::get_if<Disconnected>(&m_connection);
  if (m_core != nullptr || disconnected == nullptr || !disconnected->retryAt.has_value()) {
    return -1;
  }

  const auto remaining =
      std::chrono::ceil<std::chrono::milliseconds>(*disconnected->retryAt - std::chrono::steady_clock::now());
  if (remaining <= std::chrono::milliseconds::zero()) {
    return 0;
  }
  return static_cast<int>(std::min(remaining, std::chrono::milliseconds{INT_MAX}).count());
}

void PipeWireService::dispatch() {
  if (m_loop == nullptr) {
    return;
  }

  if (m_core == nullptr) {
    const auto* disconnected = std::get_if<Disconnected>(&m_connection);
    if (disconnected != nullptr
        && disconnected->retryAt.has_value()
        && std::chrono::steady_clock::now() >= *disconnected->retryAt) {
      stopSocketWait();
      if (!connectRemote()) {
        scheduleReconnect();
      } else if (m_wpMixer != nullptr) {
        m_wpMixer->connectNow();
      }
    }

    return;
  }

  int result = 0;
  do {
    result = pw_loop_iterate(m_loop, 0);
  } while (result > 0 && !connectionLost());
  if (result < 0 && result != -EINTR) {
    kLog.warn("PipeWire dispatch failed: {}", spa_strerror(result));
    setConnection(Lost{});
  }
  if (connectionLost()) {
    handleConnectionLoss();
    return;
  }

  if (m_pendingDefaultAudioDevicePropsEnum) {
    m_pendingDefaultAudioDevicePropsEnum = false;
    enumDefaultAudioDeviceParams();
    do {
      result = pw_loop_iterate(m_loop, 0);
    } while (result > 0 && !connectionLost());
    if (result < 0 && result != -EINTR) {
      kLog.warn("PipeWire parameter dispatch failed: {}", spa_strerror(result));
      setConnection(Lost{});
    }
    if (connectionLost()) {
      handleConnectionLoss();
    }
  }
}

bool PipeWireService::waitForServerSocket() {
  if (m_files == nullptr || m_serverSockets.empty()) {
    return false;
  }
  for (const std::filesystem::path& socket : m_serverSockets) {
    const auto id = m_files->watch(socket, [this] { onServerSocket(); });
    if (id < 0) {
      stopSocketWait();
      return false;
    }
    m_socketWatches.push_back(id);
  }
  // Looked at only now, so a socket made before the watch stood is not missed.
  if (std::ranges::any_of(m_serverSockets, socketExists)) {
    stopSocketWait();
    return false;
  }
  return true;
}

void PipeWireService::stopSocketWait() {
  for (const auto id : std::exchange(m_socketWatches, {})) {
    m_files->unwatch(id);
  }
}

void PipeWireService::onServerSocket() {
  if (m_core == nullptr && std::ranges::any_of(m_serverSockets, socketExists)) {
    m_reconnectDelay = kReconnectInitialDelay;
    setConnection(Disconnected{.retryAt = std::chrono::steady_clock::now()});
  }
}

void PipeWireService::scheduleReconnect() {
  if (waitForServerSocket()) {
    setConnection(Disconnected{});
    kLog.info("no PipeWire socket; waiting for one");
    return;
  }
  setConnection(Disconnected{.retryAt = std::chrono::steady_clock::now() + m_reconnectDelay});
  kLog.info("retrying PipeWire connection in {}ms", m_reconnectDelay.count());
  m_reconnectDelay =
      std::min(m_reconnectDelay * 2, std::chrono::duration_cast<std::chrono::milliseconds>(kReconnectMaxDelay));
}

void PipeWireService::handleConnectionLoss() {
  kLog.warn("PipeWire connection lost; audio devices will be unavailable until reconnection");
  disconnectRemote(true);
  scheduleReconnect();
}

void PipeWireService::enumDefaultAudioDeviceParams() {
  for (auto& [id, nd] : m_nodes) {
    (void)id;
    if (nd == nullptr || nd->proxy == nullptr) {
      continue;
    }
    if (nd->mediaClass != "Audio/Sink" && nd->mediaClass != "Audio/Source") {
      continue;
    }
    if (nd->hasReadablePropsParam) {
      pw_node_enum_params(nd->proxy, 0, SPA_PARAM_Props, 0, UINT32_MAX, nullptr);
    }
    if (nd->hasReadableRouteParam) {
      pw_node_enum_params(nd->proxy, 0, SPA_PARAM_Route, 0, UINT32_MAX, nullptr);
    }
  }
}

const AudioNode* PipeWireService::defaultSink() const noexcept {
  for (const auto& sink : m_state.sinks) {
    if (sink.isDefault) {
      return &sink;
    }
  }
  return nullptr;
}

const AudioNode* PipeWireService::defaultSource() const noexcept {
  for (const auto& source : m_state.sources) {
    if (source.isDefault) {
      return &source;
    }
  }
  return nullptr;
}

std::string audioDeviceLabel(const AudioNode& node) { return !node.description.empty() ? node.description : node.name; }

void PipeWireService::onRegistryGlobal(std::uint32_t id, const char* type, std::uint32_t, const spa_dict* props) {
  if (std::strcmp(type, PW_TYPE_INTERFACE_Client) == 0) {
    ClientData client;
    client.service = this;
    client.id = id;
    applyClientPropsFromDict(client, props);
    auto [it, inserted] = m_clients.insert_or_assign(id, std::move(client));

    auto& stored = it->second;
    if (inserted) {
      auto* proxy = static_cast<pw_client*>(pw_registry_bind(m_registry, id, type, PW_VERSION_CLIENT, sizeof(void*)));
      if (proxy != nullptr) {
        stored.proxy = proxy;
        stored.listener = new spa_hook{};
        spa_zero(*stored.listener);
        pw_client_add_listener(proxy, stored.listener, &kClientEvents, &stored);
      }
    }

    for (auto& [_, node] : m_nodes) {
      if (node != nullptr) {
        refreshNodeIdentity(*node);
      }
    }
    // New client metadata can improve already-known stream node identity.
    rebuildState();
    return;
  }

  if (std::strcmp(type, PW_TYPE_INTERFACE_Device) == 0) {
    DeviceData device;
    device.service = this;
    device.id = id;
    if (const char* name = props != nullptr ? spa_dict_lookup(props, PW_KEY_DEVICE_NAME) : nullptr; name != nullptr) {
      device.name = name;
    }
    auto [it, inserted] = m_devices.insert_or_assign(id, std::move(device));

    auto& stored = it->second;
    if (inserted) {
      auto* proxy = static_cast<pw_device*>(pw_registry_bind(m_registry, id, type, PW_VERSION_DEVICE, sizeof(void*)));
      if (proxy != nullptr) {
        stored.proxy = proxy;
        stored.listener = new spa_hook{};
        spa_zero(*stored.listener);
        pw_device_add_listener(proxy, stored.listener, &kDeviceEvents, &stored);
      }
    }
    return;
  }

  if (std::strcmp(type, PW_TYPE_INTERFACE_Link) == 0) {
    LinkData link;
    link.id = id;
    link.outputNodeId = parseUint32Or(dictGet(props, PW_KEY_LINK_OUTPUT_NODE));
    link.inputNodeId = parseUint32Or(dictGet(props, PW_KEY_LINK_INPUT_NODE));
    if (link.outputNodeId != 0 && link.inputNodeId != 0) {
      m_links.insert_or_assign(id, link);
      rebuildState();
    }
    return;
  }

  // Track audio nodes and privacy-relevant stream nodes.
  if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
    std::string mediaClass = dictGet(props, PW_KEY_MEDIA_CLASS);
    normalizeAudioMediaClass(mediaClass);

    if (!isTrackedNodeClass(mediaClass)) {
      return;
    }

    auto nd = std::make_unique<NodeData>();
    nd->service = this;
    nd->id = id;
    nd->serial = parseUint64Or(dictGet(props, PW_KEY_OBJECT_SERIAL));
    nd->name = dictGet(props, PW_KEY_NODE_NAME);
    nd->description = dictGet(props, PW_KEY_NODE_DESCRIPTION);
    if (nd->description.empty()) {
      nd->description = dictGet(props, PW_KEY_NODE_NICK);
    }
    if (nd->description.empty()) {
      nd->description = nd->name;
    }
    nd->clientId = parseUint32Or(dictGet(props, "client.id"));
    nd->deviceId = parseUint32Or(dictGet(props, "device.id"));
    // A card's node.description repeats the card name ("Core Ultra ... HD Audio Speaker"); its nick is the port.
    if (std::string nick = dictGet(props, PW_KEY_NODE_NICK); nd->deviceId != 0 && !nick.empty()) {
      nd->description = std::move(nick);
    }
    nd->enhances = dictGet(props, "andromeda.enhances");
    nd->profileDevice = parseInt32Or(dictGet(props, "card.profile.device"));
    nd->applicationName = dictGet(props, "application.name");
    if (nd->applicationName.empty()) {
      nd->applicationName = dictGet(props, "client.name");
    }
    nd->applicationId = dictGet(props, "application.id");
    if (nd->applicationId.ends_with(".desktop")) {
      nd->applicationId.erase(nd->applicationId.size() - std::string_view(".desktop").size());
    }
    nd->applicationBinary = dictGet(props, "application.process.binary");
    nd->processId = parseUint32Or(dictGet(props, "application.process.id"));
    if (nd->applicationName.empty()) {
      nd->applicationName = nd->applicationBinary;
    }
    if (nd->applicationName.empty()) {
      nd->applicationName = nd->description;
    }

    nd->streamTitle = dictGet(props, "media.title");
    nd->mediaName = dictGet(props, "media.name");
    if (nd->streamTitle.empty()) {
      nd->streamTitle = nd->mediaName;
    }
    if (nd->streamTitle.empty()) {
      nd->streamTitle = dictGet(props, "node.nick");
    }
    if (nd->streamTitle.empty()) {
      nd->streamTitle = dictGet(props, PW_KEY_NODE_DESCRIPTION);
    }

    nd->iconName = dictGet(props, "application.icon-name");
    if (nd->iconName.empty()) {
      nd->iconName = dictGet(props, "node.icon-name");
    }
    if (nd->iconName.empty()) {
      nd->iconName = nd->applicationBinary;
    }
    nd->mediaClass = mediaClass;
    applyStreamFilterPropsFromDict(*nd, props, false);
    const bool audioDeviceNode = mediaClass == "Audio/Sink" || mediaClass == "Audio/Source";
    applyVolumePropsFromDict(*nd, props, !audioDeviceNode);
    refreshNodeIdentity(*nd);

    // Bind to the node to receive param updates
    auto* proxy = static_cast<pw_node*>(pw_registry_bind(m_registry, id, type, PW_VERSION_NODE, sizeof(void*)));
    if (proxy != nullptr) {
      nd->proxy = proxy;
      nd->listener = new spa_hook{};
      spa_zero(*nd->listener);
      pw_node_add_listener(proxy, nd->listener, &kNodeEvents, nd.get());

      // Subscribe to Props param changes
      std::uint32_t params[] = {SPA_PARAM_Props, SPA_PARAM_Route};
      pw_node_subscribe_params(proxy, params, 2);
    }

    m_nodes[id] = std::move(nd);
    NodeData& stored = *m_nodes[id];
    if (stored.mediaClass == "Audio/Sink" || stored.mediaClass == "Audio/Source") {
      m_pendingDefaultAudioDevicePropsEnum = true;
      rebuildState();
    } else if (stored.mediaClass != "Stream/Output/Audio") {
      rebuildState();
    }
    // Stream/Output/Audio nodes wait for pw_node_info before appearing in Application Volumes.
  }

  // Track metadata for default sink/source names
  if (std::strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
    std::string name = dictGet(props, PW_KEY_METADATA_NAME);
    if (name == "default") {
      auto* proxy =
          static_cast<pw_metadata*>(pw_registry_bind(m_registry, id, type, PW_VERSION_METADATA, sizeof(void*)));
      if (proxy != nullptr) {
        m_defaultMetadata = proxy;
        auto* md = new MetadataData{this, proxy, new spa_hook{}};
        spa_zero(*md->listener);
        pw_metadata_add_listener(proxy, md->listener, &kMetadataEvents, md);
        pw_core_sync(md->service->coreHandle(), PW_ID_CORE, 0);
        m_metadataCleanups.emplace_back([md] {
          if (md->listener != nullptr) {
            spa_hook_remove(md->listener);
            delete md->listener;
          }
          if (md->proxy != nullptr) {
            pw_proxy_destroy(reinterpret_cast<pw_proxy*>(md->proxy));
          }
          if (md->service != nullptr && md->service->m_defaultMetadata == md->proxy) {
            md->service->m_defaultMetadata = nullptr;
          }
          delete md;
        });
      }
    }
  }
}

void PipeWireService::onRegistryGlobalRemove(std::uint32_t id) {
  if (auto it = m_clients.find(id); it != m_clients.end()) {
    if (it->second.listener != nullptr) {
      spa_hook_remove(it->second.listener);
      delete it->second.listener;
    }
    if (it->second.proxy != nullptr) {
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(it->second.proxy));
    }
    m_clients.erase(it);
    for (auto& [_, node] : m_nodes) {
      if (node != nullptr) {
        refreshNodeIdentity(*node);
      }
    }
    rebuildState();
    return;
  }

  if (auto it = m_devices.find(id); it != m_devices.end()) {
    if (it->second.listener != nullptr) {
      spa_hook_remove(it->second.listener);
      delete it->second.listener;
    }
    if (it->second.proxy != nullptr) {
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(it->second.proxy));
    }
    m_profileIntents.removeCard(id);
    m_devices.erase(it);
    for (auto& [nid, node] : m_nodes) {
      if (node != nullptr && node->deviceId == id) {
        recomputeEffectiveMute(*node);
      }
    }
    rebuildState();
    return;
  }

  if (auto it = m_links.find(id); it != m_links.end()) {
    m_links.erase(it);
    rebuildState();
    return;
  }

  auto it = m_nodes.find(id);
  if (it == m_nodes.end()) {
    return;
  }

  auto& nd = it->second;
  if (nd->listener != nullptr) {
    spa_hook_remove(nd->listener);
    delete nd->listener;
  }
  if (nd->proxy != nullptr) {
    pw_proxy_destroy(reinterpret_cast<pw_proxy*>(nd->proxy));
  }
  m_nodes.erase(it);
  // Node ids are recycled, so a route left in the metadata must not carry over to the next node.
  m_metadataTargetObjects.erase(id);
  rebuildState();
}

void PipeWireService::onNodeInfo(std::uint32_t id, const pw_node_info* info) {
  if (info == nullptr) {
    return;
  }

  auto it = m_nodes.find(id);
  if (it == m_nodes.end()) {
    return;
  }

  // Update name/description from props if available
  auto& nd = *it->second;
  const bool wasProgramStream = isProgramStreamClass(nd.mediaClass);
  const bool wasPrivacyCandidate = isPrivacyCandidateClass(nd.mediaClass);
  bool filterPropsChanged = false;
  bool profileDeviceChanged = false;

  if (info->props != nullptr) {
    std::string mediaClass = dictGet(info->props, PW_KEY_MEDIA_CLASS);
    if (!mediaClass.empty()) {
      normalizeAudioMediaClass(mediaClass);
      nd.mediaClass = std::move(mediaClass);
    }
    std::string desc = dictGet(info->props, PW_KEY_NODE_DESCRIPTION);
    if (std::string nick = dictGet(info->props, PW_KEY_NODE_NICK); nd.deviceId != 0 && !nick.empty()) {
      desc = std::move(nick);
    }
    if (!desc.empty()) {
      nd.description = desc;
    }
    std::string name = dictGet(info->props, PW_KEY_NODE_NAME);
    if (!name.empty()) {
      nd.name = name;
    }
    std::string appName = dictGet(info->props, "application.name");
    if (appName.empty()) {
      appName = dictGet(info->props, "client.name");
    }
    if (!appName.empty()) {
      nd.applicationName = appName;
    }
    if (const std::uint32_t processId = parseUint32Or(dictGet(info->props, "application.process.id")); processId != 0) {
      nd.processId = processId;
    }
    std::string appId = dictGet(info->props, "application.id");
    if (appId.ends_with(".desktop")) {
      appId.erase(appId.size() - std::string_view(".desktop").size());
    }
    if (!appId.empty()) {
      nd.applicationId = appId;
    }
    const std::uint32_t clientId = parseUint32Or(dictGet(info->props, "client.id"), nd.clientId);
    if (clientId != 0) {
      nd.clientId = clientId;
    }
    const std::uint32_t deviceId = parseUint32Or(dictGet(info->props, "device.id"), nd.deviceId);
    if (deviceId != 0) {
      nd.deviceId = deviceId;
    }
    // card.profile.device is absent from the registry-global props and only arrives here, after the
    // card already published its routes. It selects which card route drives this node, so a change
    // must re-derive the cached effective mute.
    const std::int32_t profileDevice = parseInt32Or(dictGet(info->props, "card.profile.device"), nd.profileDevice);
    profileDeviceChanged = profileDevice != nd.profileDevice;
    nd.profileDevice = profileDevice;
    std::string appBinary = dictGet(info->props, "application.process.binary");
    if (!appBinary.empty()) {
      nd.applicationBinary = appBinary;
      if (nd.applicationName.empty()) {
        nd.applicationName = appBinary;
      }
    }
    std::string mediaName = dictGet(info->props, "media.title");
    std::string rawMediaName = dictGet(info->props, "media.name");
    if (!rawMediaName.empty()) {
      nd.mediaName = rawMediaName;
    }
    if (mediaName.empty()) {
      mediaName = rawMediaName;
    }
    if (!mediaName.empty()) {
      nd.streamTitle = mediaName;
    }
    std::string iconName = dictGet(info->props, "application.icon-name");
    if (iconName.empty()) {
      iconName = dictGet(info->props, "node.icon-name");
    }
    if (!iconName.empty()) {
      nd.iconName = iconName;
    }
    filterPropsChanged = applyStreamFilterPropsFromDict(nd, info->props, true);
    const bool audioDevice = nd.mediaClass == "Audio/Sink" || nd.mediaClass == "Audio/Source";
    if (dictHas(info->props, "device.profile.name")) {
      const bool speaker = noctalia::pipewire::isUcmSpeaker(
          nd.mediaClass, isTruthyPipeWireProp(dictGet(info->props, "api.alsa.open.ucm")),
          dictGet(info->props, "alsa.components"), dictGet(info->props, "device.profile.name")
      );
      nd.speakerCard = speaker ? parseInt32Or(dictGet(info->props, "alsa.card")) : -1;
    }
    applyVolumePropsFromDict(nd, info->props, !audioDevice);
    refreshNodeIdentity(nd);
  }

  const bool isStream = isProgramStreamClass(nd.mediaClass);
  const bool isPrivacyCandidate = isPrivacyCandidateClass(nd.mediaClass);
  const bool wasStreamReady = nd.streamClassificationReady;
  if (isStream) {
    nd.streamClassificationReady = true;
  }
  if (profileDeviceChanged) {
    recomputeEffectiveMute(nd);
  }
  bool runningChanged = false;
  if ((info->change_mask & PW_NODE_CHANGE_MASK_STATE) != 0) {
    const bool running = info->state == PW_NODE_STATE_RUNNING;
    runningChanged = running != std::exchange(nd.running, running);
  }
  if (runningChanged && nd.speakerCard >= 0) {
    recomputeEffectiveMute(nd);
  }
  if (profileDeviceChanged
      || (runningChanged && nd.mediaClass.starts_with("Stream/"))
      || (isStream && (!wasStreamReady || filterPropsChanged))
      || wasProgramStream != isStream
      || wasPrivacyCandidate
      || isPrivacyCandidate) {
    rebuildState();
  }

  // Refresh readable parameters when their info changes.
  if ((info->change_mask & PW_NODE_CHANGE_MASK_PARAMS) != 0) {
    // Route parameters enumerate the current assignments, including port switches and removals.
    if (!nd.routes.empty()) {
      nd.routes.clear();
      recomputeEffectiveMute(nd);
      rebuildState();
    }
    nd.hasReadablePropsParam = false;
    nd.hasReadableRouteParam = false;
    for (std::uint32_t i = 0; i < info->n_params; ++i) {
      const bool readable = (info->params[i].flags & SPA_PARAM_INFO_READ) != 0;
      if (info->params[i].id == SPA_PARAM_Props && readable) {
        nd.hasReadablePropsParam = true;
        pw_node_enum_params(it->second->proxy, 0, SPA_PARAM_Props, 0, UINT32_MAX, nullptr);
      } else if (info->params[i].id == SPA_PARAM_Route && readable) {
        nd.hasReadableRouteParam = true;
        pw_node_enum_params(it->second->proxy, 0, SPA_PARAM_Route, 0, UINT32_MAX, nullptr);
      }
    }
  }
}

void PipeWireService::onNodeParam(
    std::uint32_t id, std::uint32_t paramId, std::uint32_t, std::uint32_t, const spa_pod* param
) {
  if ((paramId != SPA_PARAM_Props && paramId != SPA_PARAM_Route) || param == nullptr) {
    return;
  }

  auto it = m_nodes.find(id);
  if (it == m_nodes.end()) {
    return;
  }

  auto& nd = *it->second;
  // Device nodes get their volume/mute authoritatively from mixer-api (onMixerVolumeChanged); their
  // SPA_PARAM_Props volume/mute echoes are ignored. Route availability and mute are still tracked
  // for device selection and effective mute.
  const bool isDeviceNode = nd.mediaClass == "Audio/Sink" || nd.mediaClass == "Audio/Source";
  if (paramId == SPA_PARAM_Route) {
    const spa_pod* routeProps = nullptr;
    if (auto route = parseAudioRoute(param, &routeProps)) {
      upsertRoute(nd.routes, *route);
      if (!isDeviceNode
          && route->available != SPA_PARAM_AVAILABILITY_no
          && routeProps != nullptr
          && routeVolumeDirectionMatchesNode(nd.mediaClass, route->direction)) {
        ParsedPropsVolumes basis{};
        basis.channelVol = nd.volume;
        basis.scalarVol = nd.volume;
        basis.softVol = nd.volume;
        basis.channelCount = nd.channelCount;
        ParsedPropsVolumes fromRoute{};
        parsePropsObjectVolumeFields(routeProps, basis, &fromRoute);
        mergeIncomingVolumes(nd, fromRoute);
      }
      recomputeEffectiveMute(nd);
      rebuildState();
    }
    return;
  }

  // Props volume/mute is authoritative only for program streams; device nodes use mixer-api. Route-less
  // virtual sources still report their monitor-port mute here, which mixer-api does not track.
  if (isDeviceNode) {
    if (nd.mediaClass == "Audio/Source" && !nd.hasRoute) {
      if (const spa_pod_prop* prop = spa_pod_find_prop(param, nullptr, SPA_PROP_monitorMute); prop != nullptr) {
        bool monitorMuted = false;
        if (spa_pod_get_bool(&prop->value, &monitorMuted) == 0 && monitorMuted != nd.monitorMute) {
          nd.monitorMute = monitorMuted;
          recomputeEffectiveMute(nd);
          rebuildState();
        }
      }
    }
    return;
  }

  ParsedPropsVolumes basis{};
  basis.channelVol = nd.volume;
  basis.scalarVol = nd.volume;
  basis.softVol = nd.volume;
  basis.channelCount = nd.channelCount;
  ParsedPropsVolumes parsed{};
  parsePropsObjectVolumeFields(param, basis, &parsed);

  auto* obj = reinterpret_cast<spa_pod_object*>(const_cast<spa_pod*>(param));
  spa_pod_prop* prop = nullptr;
  SPA_POD_OBJECT_FOREACH(obj, prop) {
    if (prop->key == SPA_PROP_mute) {
      bool swMuted = false;
      if (spa_pod_get_bool(&prop->value, &swMuted) == 0) {
        nd.swMute = swMuted;
      }
    }
  }

  if (const spa_pod_prop* gains = spa_pod_find_prop(param, nullptr, SPA_PROP_channelVolumes); gains != nullptr) {
    std::array<float, SPA_AUDIO_MAX_CHANNELS> values{};
    const std::uint32_t count = spa_pod_copy_array(&gains->value, SPA_TYPE_Float, values.data(), values.size());
    const bool first = nd.channelGains.empty();
    nd.channelGains.assign(values.begin(), values.begin() + count);
    // A volume or mute write that is not ours lifts the soft volume, so it is lowered again.
    if (nd.duckEchoes > 0) {
      --nd.duckEchoes;
    } else {
      // A stream first seen lowered was left so by a shell that died while reading: syncDuck lifts it.
      nd.ducked = first && isProgramStreamClass(nd.mediaClass) && softVolumeLowered(param, nd.channelGains);
    }
  }

  float candidateVol = resolvedVolume(parsed);
  if (candidateVol >= 0.0F) {
    mergeIncomingVolumes(nd, parsed);
  }

  recomputeEffectiveMute(nd);

  rebuildState();
}

void PipeWireService::onClientInfo(std::uint32_t id, const pw_client_info* info) {
  if (info == nullptr || info->props == nullptr) {
    return;
  }

  auto it = m_clients.find(id);
  if (it == m_clients.end()) {
    return;
  }

  if (!applyClientPropsFromDict(it->second, info->props)) {
    return;
  }

  for (auto& [_, node] : m_nodes) {
    if (node != nullptr) {
      refreshNodeIdentity(*node);
    }
  }
  rebuildState();
}

void PipeWireService::onDeviceInfo(std::uint32_t id, const pw_device_info* info) {
  if (info == nullptr) {
    return;
  }
  auto it = m_devices.find(id);
  if (it == m_devices.end() || it->second.proxy == nullptr) {
    return;
  }

  if ((info->change_mask & PW_DEVICE_CHANGE_MASK_PARAMS) == 0) {
    return;
  }
  auto& device = it->second;
  DeviceData::RouteRefresh refresh;
  for (std::uint32_t i = 0; i < info->n_params; ++i) {
    const auto& p = info->params[i];
    if ((p.flags & SPA_PARAM_INFO_READ) == 0) {
      continue;
    }
    if (p.id == SPA_PARAM_Route) {
      refresh.activeSeq = pw_device_enum_params(device.proxy, 0, p.id, 0, UINT32_MAX, nullptr);
    } else if (p.id == SPA_PARAM_EnumRoute) {
      refresh.enumFlags = p.flags;
      // The EnumRoute serial stays put on volume changes.
      if (p.flags != device.enumFlags || (device.refresh && device.refresh->portsSeq >= 0)) {
        refresh.portsSeq = pw_device_enum_params(device.proxy, 0, p.id, 0, UINT32_MAX, nullptr);
      }
    } else if (p.id == SPA_PARAM_EnumProfile) {
      refresh.profileFlags = p.flags;
      if (p.flags != device.profileFlags || (device.refresh && device.refresh->profilesSeq >= 0)) {
        refresh.profilesSeq = pw_device_enum_params(device.proxy, 0, p.id, 0, UINT32_MAX, nullptr);
      }
    } else if (p.id == SPA_PARAM_Profile) {
      refresh.activeProfileSeq = pw_device_enum_params(device.proxy, 0, p.id, 0, 1, nullptr);
    }
  }
  if (refresh.activeSeq < 0 && refresh.portsSeq < 0 && refresh.profilesSeq < 0 && refresh.activeProfileSeq < 0
      && device.ports.empty()
      && device.routes.empty() && !device.refresh) {
    return;
  }
  refresh.sequence = pw_core_sync(m_core, PW_ID_CORE, 0);
  device.refresh = std::move(refresh);
}

void PipeWireService::commitDeviceRoutes(std::uint32_t id, DeviceData& device, std::vector<DeviceRouteData> routes) {
  const bool unplugged = std::ranges::any_of(routes, [&device](const DeviceRouteData& route) {
    return headphonesUnplugged(device.routes, route, device.ports);
  });
  device.routes = std::move(routes);
  // Device volume is authoritative through mixer-api; only route mute feeds effective mute here.
  for (auto& [nid, node] : m_nodes) {
    if (node != nullptr && node->deviceId == id) {
      recomputeEffectiveMute(*node);
    }
  }
  rebuildState();
  if (unplugged && m_headphonesUnplugged) {
    m_headphonesUnplugged();
  }
}

void PipeWireService::onDeviceParam(
    std::uint32_t id, int seq, std::uint32_t paramId, const spa_pod* param
) {
  const auto it = m_devices.find(id);
  if (it == m_devices.end() || !it->second.refresh) {
    return;
  }
  auto& refresh = *it->second.refresh;
  if (paramId == SPA_PARAM_Profile) {
    if (seq == refresh.activeProfileSeq) {
      if (const auto profile = parseAudioProfile(param)) {
        it->second.activeProfile = profile->index;
      }
    }
    return;
  }
  if (paramId == SPA_PARAM_EnumProfile) {
    if (seq == refresh.profilesSeq) {
      if (auto profile = parseAudioProfile(param)) {
        refresh.profiles.push_back(*profile);
      }
    }
    return;
  }
  const bool ports = paramId == SPA_PARAM_EnumRoute && seq == refresh.portsSeq;
  if (!ports && (paramId != SPA_PARAM_Route || seq != refresh.activeSeq)) {
    return;
  }
  if (auto route = parseAudioRoute(param)) {
    upsertRoute(ports ? refresh.ports : refresh.routes, std::move(*route));
  }
}

void PipeWireService::onEffectiveDefaultMetadata(bool output, std::string name) {
  auto& current = output ? m_defaultSinkName : m_defaultSourceName;
  if (current != name) {
    current = std::move(name);
    m_pendingDefaultAudioDevicePropsEnum = true;
    rebuildState();
  }
}

void PipeWireService::onMixerVolumeChanged(std::uint32_t id, float volume, bool muted) {
  const auto it = m_nodes.find(id);
  if (it == m_nodes.end()) {
    return;
  }
  auto& nd = *it->second;
  if (nd.mediaClass != "Audio/Sink" && nd.mediaClass != "Audio/Source") {
    return;
  }

  const float clamped = std::clamp(volume, 0.0F, 1.5F);
  bool changed = false;
  if (std::abs(nd.volume - clamped) >= kVolumeChangeEpsilon) {
    nd.volume = clamped;
    changed = true;
  }
  if (nd.swMute != muted) {
    nd.swMute = muted;
    changed = true;
  }
  const bool before = nd.muted;
  recomputeEffectiveMute(nd);
  if (changed || before != nd.muted) {
    rebuildState();
  }
}

void PipeWireService::onTargetObjectMetadata(std::uint32_t subject, const std::string& target) {
  if (target.empty()) {
    if (m_metadataTargetObjects.erase(subject) == 0) {
      return;
    }
  } else {
    const auto it = m_metadataTargetObjects.find(subject);
    if (it != m_metadataTargetObjects.end() && it->second == target) {
      return;
    }
    m_metadataTargetObjects.insert_or_assign(subject, target);
  }
  rebuildState();
}

void PipeWireService::refreshNodeIdentity(NodeData& nd) {
  const auto it = m_clients.find(nd.clientId);
  if (it == m_clients.end()) {
    return;
  }
  const ClientData& client = it->second;
  if ((nd.applicationName.empty()
       || nd.applicationName == "audio-src"
       || nd.applicationName == "audio-sink"
       || nd.applicationName == "audio-source")
      && !client.name.empty()) {
    nd.applicationName = client.name;
  }
  if ((nd.applicationId.empty() || nd.applicationId == "audio-src") && !client.appId.empty()) {
    nd.applicationId = client.appId;
  }
  if ((nd.applicationBinary.empty() || nd.applicationBinary == "audio-src") && !client.binary.empty()) {
    nd.applicationBinary = client.binary;
  }
  if (nd.iconName.empty() && !client.iconName.empty()) {
    nd.iconName = client.iconName;
  }
  // Native PipeWire streams carry no application.process.id on the node, only on their client.
  if (nd.processId == 0) {
    nd.processId = client.processId;
  }

  // QEMU sets target.object (the libvirt VM name) but never application.name. Surface that name as
  // the identity. Runs unconditionally, not gated on applicationName: onClientInfo fires before
  // target.object is populated and would otherwise pin applicationName to "QEMU" for the stream's
  // lifetime; onNodeInfo fills target.object in later.
  if (isQemuStreamNode(nd)) {
    const std::string renameTo = nd.targetObject.empty() ? std::string{"QEMU"} : nd.targetObject;
    nd.applicationName = renameTo;
    // Slugify the free-form VM name into a lowercase-hyphenated reverse-DNS suffix.
    std::string idSuffix;
    idSuffix.reserve(renameTo.size());
    bool prevDash = false;
    for (const char ch : renameTo) {
      const auto u = static_cast<unsigned char>(ch);
      const bool alphanumeric = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9');
      if (alphanumeric) {
        idSuffix.push_back(static_cast<char>(std::tolower(u)));
        prevDash = false;
      } else if (!prevDash) {
        idSuffix.push_back('-');
        prevDash = true;
      }
    }
    while (!idSuffix.empty() && idSuffix.back() == '-') {
      idSuffix.pop_back();
    }
    if (idSuffix.empty()) {
      idSuffix = "qemu";
    }
    nd.applicationId = "org.qemu.vm." + idSuffix;
  }
}

void PipeWireService::setProgramDuck(bool duck) {
  m_duck = duck;
  syncDuck();
}

void PipeWireService::syncDuck() {
  for (auto& [id, node] : m_nodes) {
    if (node == nullptr || node->proxy == nullptr || node->channelGains.empty()) {
      continue;
    }
    const bool lower = m_duck && node->applicationBinary != kVoiceBinary && isProgramOutputNode(*node);
    if (lower != node->ducked) {
      writeSoftVolume(*node, lower ? kDuckGain : 1.0F);
      node->ducked = lower;
    }
  }
}

// softVolumes changes what plays and not channelVolumes, which apps see and WirePlumber restores.
void PipeWireService::writeSoftVolume(NodeData& nd, float scale) {
  std::vector<float> gains = nd.channelGains;
  for (float& gain : gains) {
    gain *= scale;
  }
  std::uint8_t buffer[1024];
  spa_pod_builder builder;
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));
  spa_pod_frame frame;
  spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
  spa_pod_builder_prop(&builder, SPA_PROP_softVolumes, 0);
  spa_pod_builder_array(
      &builder, sizeof(float), SPA_TYPE_Float, static_cast<std::uint32_t>(gains.size()), gains.data()
  );
  // Without it a soft volume write unmutes.
  spa_pod_builder_prop(&builder, SPA_PROP_softMute, 0);
  spa_pod_builder_bool(&builder, nd.swMute);
  auto* pod = static_cast<spa_pod*>(spa_pod_builder_pop(&builder, &frame));
  pw_node_set_param(nd.proxy, SPA_PARAM_Props, 0, pod);
  ++nd.duckEchoes;
}

void PipeWireService::rebuildState() {
  syncDuck();
  AudioState next;
  PrivacyState nextPrivacy;

  auto findNode = [this](std::uint32_t nodeId) -> const NodeData* {
    const auto it = m_nodes.find(nodeId);
    if (it == m_nodes.end() || it->second == nullptr) {
      return nullptr;
    }
    return it->second.get();
  };

  auto addCapture = [&nextPrivacy](PrivacyCaptureKind kind, const NodeData& node) {
    std::string appName = privacyAppName(node);
    if (appName.empty()) {
      return false;
    }
    const auto duplicate = std::ranges::find_if(nextPrivacy.captures, [&](const PrivacyCapture& capture) {
      return capture.kind == kind && capture.appName == appName;
    });
    if (duplicate != nextPrivacy.captures.end()) {
      return false;
    }
    nextPrivacy.captures.push_back(
        PrivacyCapture{
            .kind = kind,
            .nodeId = node.id,
            .appName = std::move(appName),
            .processId = node.processId,
        }
    );
    return true;
  };

  auto addLinkedAudioCapture = [&addCapture](const NodeData* node) {
    if (node == nullptr || !isAudioCaptureConsumer(*node)) {
      return false;
    }
    return addCapture(PrivacyCaptureKind::Microphone, *node);
  };

  for (const auto& [id, nd] : m_nodes) {
    AudioNode node;
    node.id = id;
    node.serial = nd->serial;
    node.name = nd->name;
    node.description = nd->description;
    node.applicationName = nd->applicationName;
    node.applicationId = nd->applicationId;
    node.applicationBinary = nd->applicationBinary;
    node.processId = nd->processId;
    node.streamTitle = nd->streamTitle;
    node.iconName = nd->iconName;
    node.mediaClass = nd->mediaClass;
    node.volume = nd->volume;
    node.muted = nd->muted;
    node.channelCount = nd->channelCount;

    // Availability from the active output/input route: a device with a matching route that is
    // explicitly unavailable and no available alternative is hidden. Cards that report "unknown"
    // (many HDA/HiFi setups) stay visible.
    const std::uint32_t wantDir = routeDirectionForMediaClass(nd->mediaClass);
    // SPA_DIRECTION_INPUT == 0, so `wantDir != 0` would wrongly exclude every Audio/Source; guard on the
    // media class being a device node instead (matches the isDeviceNode check used during route parsing).
    const bool isDeviceNode = nd->mediaClass == "Audio/Sink" || nd->mediaClass == "Audio/Source";
    const DeviceData* device = nullptr;
    if (nd->deviceId != 0) {
      if (const auto devIt = m_devices.find(nd->deviceId); devIt != m_devices.end()) {
        device = &devIt->second;
      }
    }
    const AudioDeviceRoutes deviceRoutes = device != nullptr ? AudioDeviceRoutes{device->routes} : AudioDeviceRoutes{};
    node.available = !isDeviceNode || audioNodeRouteAvailable(nd->routes, deviceRoutes, wantDir, nd->profileDevice);
    node.deviceId = nd->deviceId;
    node.enhances = nd->enhances;
    if (const DeviceRouteData* route =
            isDeviceNode ? audioNodeRoute(nd->routes, deviceRoutes, wantDir, nd->profileDevice) : nullptr) {
      node.portType = route->portType;
      node.portConnected = route->available == SPA_PARAM_AVAILABILITY_yes;
    }

    if (nd->mediaClass == "Audio/Sink") {
      if (device) {
        bindOutputPorts(node, nd->profileDevice, deviceRoutes, device->ports);
      }
      node.isDefault = (nd->name == m_defaultSinkName);
      if (node.isDefault) {
        next.defaultSinkId = id;
      }
      next.sinks.push_back(std::move(node));
    } else if (nd->mediaClass == "Audio/Source") {
      node.isDefault = (nd->name == m_defaultSourceName);
      if (node.isDefault) {
        next.defaultSourceId = id;
      }
      next.sources.push_back(std::move(node));
    } else if (isProgramOutputNode(*nd)) {
      next.programOutputs.push_back(std::move(node));
    }
  }

  // A stream whose target.object metadata is set does not follow the default sink. The value is
  // either an object.serial (what we write) or a node.name, per PipeWire's target.object contract;
  // "-1" is its "no target" sentinel.
  for (AudioNode& stream : next.programOutputs) {
    const auto targetIt = m_metadataTargetObjects.find(stream.id);
    if (targetIt == m_metadataTargetObjects.end() || targetIt->second == "-1") {
      continue;
    }
    stream.routePinned = true;
    stream.routeSinkId = resolveTargetObjectSink(targetIt->second);
  }

  for (const LinkData& link : std::views::values(m_links)) {
    const NodeData* source = findNode(link.outputNodeId);
    const NodeData* consumer = findNode(link.inputNodeId);
    addLinkedAudioCapture(source);
    addLinkedAudioCapture(consumer);

    if (source == nullptr || consumer == nullptr) {
      continue;
    }

    const std::optional<PrivacyCaptureKind> kind = classifyPrivacyCapture(*source, *consumer);
    if (!kind.has_value()) {
      continue;
    }

    addCapture(*kind, *consumer);
  }

  for (const auto& [nodeId, node] : m_nodes) {
    // The shell's own streams (the spectrum capture) are not app activity.
    if (node != nullptr && node->running && node->processId != 0 && node->processId != static_cast<std::uint32_t>(getpid())
        && node->mediaClass.starts_with("Stream/") && node->mediaClass.ends_with("/Audio")) {
      next.audioPids.push_back(node->processId);
      next.playing = next.playing || node->mediaClass == "Stream/Output/Audio";
    }
  }
  std::ranges::sort(next.audioPids);
  next.audioPids.erase(std::ranges::unique(next.audioPids).begin(), next.audioPids.end());

  for (const auto& [deviceId, device] : m_devices) {
    appendOtherProfilePorts(next.otherProfileOutputs, deviceId, SPA_DIRECTION_OUTPUT, device.routes, device.ports, device.profiles);
    appendOtherProfilePorts(next.otherProfileInputs, deviceId, SPA_DIRECTION_INPUT, device.routes, device.ports, device.profiles);
  }
  const auto byPort = [](const AudioPort& p) { return std::tie(p.id.card, p.id.index); };
  std::ranges::sort(next.otherProfileOutputs, {}, byPort);
  std::ranges::sort(next.otherProfileInputs, {}, byPort);
  finishProfileSwitch(AudioProfileIntents::Direction::Output, next);
  finishProfileSwitch(AudioProfileIntents::Direction::Input, next);

  // Sort by id for stable ordering
  std::ranges::sort(next.sinks, {}, &AudioNode::id);
  std::ranges::sort(next.sources, {}, &AudioNode::id);
  std::ranges::sort(next.programOutputs, {}, &AudioNode::id);
  std::ranges::sort(nextPrivacy.captures, {}, [](const PrivacyCapture& capture) {
    return std::tie(capture.kind, capture.appName, capture.nodeId);
  });

  if (next == m_state && nextPrivacy == m_privacyState) {
    return;
  }

  m_state = std::move(next);
  m_privacyState = std::move(nextPrivacy);
  ++m_changeVersion;
  emitChanged();
}

std::uint32_t PipeWireService::resolveTargetObjectSink(const std::string& target) const {
  // Numeric values are object.serial, anything else is a node.name.
  const std::uint64_t serial = parseUint64Or(target);
  for (const auto& [id, nd] : m_nodes) {
    if (nd->mediaClass != "Audio/Sink") {
      continue;
    }
    if (serial != 0 ? nd->serial == serial : nd->name == target) {
      return id;
    }
  }
  return 0;
}

void PipeWireService::recomputeEffectiveMute(NodeData& nd) {
  const std::uint32_t wantDir = routeDirectionForMediaClass(nd.mediaClass);
  // SPA_DIRECTION_INPUT == 0, so guard on the media class rather than `wantDir != 0` (which would skip sources).
  const bool isDeviceNode = nd.mediaClass == "Audio/Sink" || nd.mediaClass == "Audio/Source";
  const DeviceRouteData* nodeRoute =
      isDeviceNode ? activeAudioDeviceRoute(nd.routes, wantDir, kAnyProfileDevice) : nullptr;
  const DeviceRouteData* deviceRoute = nullptr;
  if (nd.deviceId != 0 && isDeviceNode) {
    const auto it = m_devices.find(nd.deviceId);
    if (it != m_devices.end()) {
      deviceRoute = activeAudioDeviceRoute(it->second.routes, wantDir, nd.profileDevice);
    }
  }

  bool routeMuted = false;
  if (nodeRoute != nullptr) {
    nd.hasRoute = true;
    nd.routeIndex = nodeRoute->index;
    nd.routeDevice = nodeRoute->device;
    nd.routeDirection = nodeRoute->direction;
    nd.nodeRouteMute = nodeRoute->muted;
    routeMuted = nodeRoute->muted;
  } else {
    nd.hasRoute = false;
    nd.routeIndex = -1;
    nd.routeDevice = -1;
    nd.nodeRouteMute = false;
  }

  const bool deviceRouteMuted = deviceRoute != nullptr && deviceRoute->muted;
  const bool monitorMuted = nd.mediaClass == "Audio/Source" && nodeRoute == nullptr && nd.monitorMute;
  nd.muted = nd.swMute || routeMuted || deviceRouteMuted || monitorMuted;
  nd.speakerAutoMute.update(nd.running && !nd.muted ? nd.speakerCard : -1);
}

void PipeWireService::applyVolumePropsFromDict(NodeData& nd, const spa_dict* props, bool applyMixerFieldsFromDict) {
  if (props == nullptr) {
    return;
  }

  if (applyMixerFieldsFromDict) {
    float candidate = -1.0F;
    if (const auto maybeChannelmixVolume = parseFloat(dictGet(props, "channelmix.volume"));
        maybeChannelmixVolume.has_value()) {
      candidate = std::clamp(*maybeChannelmixVolume, 0.0F, 1.5F);
    } else if (const auto maybeVolume = parseFloat(dictGet(props, "volume")); maybeVolume.has_value()) {
      candidate = std::clamp(*maybeVolume, 0.0F, 1.5F);
    }

    if (candidate >= 0.0F && !shouldRejectVolumeWrite(nd, candidate)) {
      nd.volume = candidate;
      confirmVolumeWrite(nd, candidate);
    }

    if (const auto maybeChannelmixMuted = parseBool(dictGet(props, "channelmix.mute"));
        maybeChannelmixMuted.has_value()) {
      nd.swMute = *maybeChannelmixMuted;
    } else if (const auto maybeMuted = parseBool(dictGet(props, "mute")); maybeMuted.has_value()) {
      nd.swMute = *maybeMuted;
    }
  }

  recomputeEffectiveMute(nd);
}

void PipeWireService::noteVolumeWritten(NodeData& nd, float volume) {
  nd.lastWrittenVolume = volume;
  nd.volumeWriteGuardUntil = std::chrono::steady_clock::now() + kVolumeWriteGuardDuration;
}

bool PipeWireService::applyNodeVolume(std::uint32_t id, float volume) {
  auto it = m_nodes.find(id);
  if (it == m_nodes.end()) {
    return false;
  }

  auto& nd = *it->second;
  if (nd.proxy == nullptr) {
    return false;
  }

  volume = std::clamp(volume, 0.0F, 1.5F);

  // Device nodes go through WirePlumber's mixer-api so the change lands where pipewire-pulse /
  // pavucontrol read it. A raw node/route write bypasses that and desyncs pavucontrol; see
  // project_volume_wireplumber_authority. The mixer queues writes until it is ready, then echoes the
  // committed value back through onMixerVolumeChanged.
  const bool isDeviceNode = nd.mediaClass == "Audio/Sink" || nd.mediaClass == "Audio/Source";
  if (isDeviceNode) {
    if (std::abs(nd.volume - volume) >= kVolumeChangeEpsilon) {
      if (m_wpMixer != nullptr) {
        m_wpMixer->setVolume(id, volume);
      }
      nd.volume = volume;
      return true;
    }
    return false;
  }

  // Program streams write SPA props directly; note the write so stale echoes are rejected until the
  // daemon confirms.
  noteVolumeWritten(nd, volume);

  // Convert linear volume to cubic (PipeWire native)
  float cubic = volume * volume * volume;

  std::uint32_t nChannels = nd.channelCount > 0 ? nd.channelCount : 2;
  std::vector<float> volumes(nChannels, cubic);

  std::uint8_t buffer[1024];
  spa_pod_builder builder;
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));

  spa_pod_frame frame;
  spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
  spa_pod_builder_prop(&builder, SPA_PROP_channelVolumes, 0);
  spa_pod_builder_array(&builder, sizeof(float), SPA_TYPE_Float, nChannels, volumes.data());
  auto* pod = static_cast<spa_pod*>(spa_pod_builder_pop(&builder, &frame));

  pw_node_set_param(nd.proxy, SPA_PARAM_Props, 0, pod);

  // Apply optimistic local state while PipeWire publishes props.
  if (std::abs(nd.volume - volume) >= kVolumeChangeEpsilon) {
    nd.volume = volume;
    return true;
  }
  return false;
}

float PipeWireService::relativeAdjustTarget(
    int gesture, float baseStep, float direction, float current, float maxVolume
) {
  const auto now = std::chrono::steady_clock::now();
  const bool held = m_relativeAdjust.gesture == gesture && (now - m_relativeAdjust.lastAt) <= kVolumeHoldWindow;

  if (held && (now - m_relativeAdjust.lastAt) < kVolumeHoldMinIpcInterval) {
    return m_relativeAdjust.target;
  }

  m_relativeAdjust.gesture = gesture;
  m_relativeAdjust.lastAt = now;

  if (!held) {
    // Isolated tap or new gesture: a fixed, granular step from the live volume.
    m_relativeAdjust.target = std::clamp(current + direction * baseStep, 0.0F, maxVolume);
    return m_relativeAdjust.target;
  }

  // Held: advance the gesture-local target by a flat baseStep on every event, relying on
  // the gesture-local target accumulator to bypass asynchronous read-back echoes.
  m_relativeAdjust.target = std::clamp(m_relativeAdjust.target + direction * baseStep, 0.0F, maxVolume);
  return m_relativeAdjust.target;
}

void PipeWireService::setNodeVolume(std::uint32_t id, float volume) {
  auto it = m_nodes.find(id);
  if (it == m_nodes.end()) {
    return;
  }

  if (it->second->proxy == nullptr) {
    return;
  }

  const float clamped = std::clamp(volume, 0.0F, 1.5F);

  const std::string& appBinary = it->second->applicationBinary;
  if (!appBinary.empty()) {
    m_userAppVolumes[appBinary] = clamped;
  }

  if (applyNodeVolume(id, clamped)) {
    rebuildState();
  }
}

void PipeWireService::setNodeMuted(std::uint32_t id, bool muted) {
  auto it = m_nodes.find(id);
  if (it == m_nodes.end()) {
    return;
  }

  auto& nd = *it->second;
  if (nd.proxy == nullptr) {
    return;
  }

  // Device nodes go through WirePlumber's mixer-api to keep pipewire-pulse / pavucontrol in sync.
  // Route-less virtual sources (e.g. EasyEffects) are captured from monitor ports, which ignore the
  // SPA_PROP_mute that mixer-api writes, so they also need SPA_PROP_monitorMute to stop capture.
  const bool isDeviceNode = nd.mediaClass == "Audio/Sink" || nd.mediaClass == "Audio/Source";
  const bool isRoutelessSource = nd.mediaClass == "Audio/Source" && !nd.hasRoute;
  if (isDeviceNode && m_wpMixer != nullptr) {
    m_wpMixer->setMuted(id, muted);
    if (isRoutelessSource) {
      std::uint8_t monitorBuffer[128];
      spa_pod_builder monitorBuilder;
      spa_pod_builder_init(&monitorBuilder, monitorBuffer, sizeof(monitorBuffer));
      auto* monitorPod = static_cast<spa_pod*>(spa_pod_builder_add_object(
          &monitorBuilder, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props, SPA_PROP_monitorMute, SPA_POD_Bool(muted)
      ));
      pw_node_set_param(nd.proxy, SPA_PARAM_Props, 0, monitorPod);
      nd.monitorMute = muted;
    }
    const bool before = nd.muted;
    nd.swMute = muted;
    recomputeEffectiveMute(nd);
    if (before != nd.muted) {
      if (id == m_state.defaultSinkId && m_state.defaultSinkId != 0) {
        emitVolumePreview(false, id, nd.volume);
      } else if (id == m_state.defaultSourceId && m_state.defaultSourceId != 0) {
        emitVolumePreview(true, id, nd.volume);
      }
      rebuildState();
    }
    return;
  }

  // Program streams, and device nodes for immediate local/UI consistency.
  if (nd.hasRoute && nd.routeIndex >= 0) {
    std::uint8_t routeBuffer[512];
    spa_pod_builder routeBuilder;
    spa_pod_builder_init(&routeBuilder, routeBuffer, sizeof(routeBuffer));

    spa_pod_frame routeFrame;
    spa_pod_builder_push_object(&routeBuilder, &routeFrame, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route);
    spa_pod_builder_prop(&routeBuilder, SPA_PARAM_ROUTE_index, 0);
    spa_pod_builder_int(&routeBuilder, nd.routeIndex);
    spa_pod_builder_prop(&routeBuilder, SPA_PARAM_ROUTE_direction, 0);
    spa_pod_builder_id(&routeBuilder, nd.routeDirection);
    spa_pod_builder_prop(&routeBuilder, SPA_PARAM_ROUTE_device, 0);
    spa_pod_builder_int(&routeBuilder, nd.routeDevice);
    spa_pod_builder_prop(&routeBuilder, SPA_PARAM_ROUTE_props, 0);
    spa_pod_frame routePropsFrame;
    spa_pod_builder_push_object(&routeBuilder, &routePropsFrame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&routeBuilder, SPA_PROP_mute, 0);
    spa_pod_builder_bool(&routeBuilder, muted);
    spa_pod_builder_pop(&routeBuilder, &routePropsFrame);
    spa_pod_builder_prop(&routeBuilder, SPA_PARAM_ROUTE_save, 0);
    spa_pod_builder_bool(&routeBuilder, true);
    auto* routePod = static_cast<spa_pod*>(spa_pod_builder_pop(&routeBuilder, &routeFrame));
    pw_node_set_param(nd.proxy, SPA_PARAM_Route, 0, routePod);
  }

  std::uint8_t buffer[256];
  spa_pod_builder builder;
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));

  spa_pod_frame frame;
  spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
  spa_pod_builder_prop(&builder, SPA_PROP_mute, 0);
  spa_pod_builder_bool(&builder, muted);
  if (isRoutelessSource) {
    spa_pod_builder_prop(&builder, SPA_PROP_monitorMute, 0);
    spa_pod_builder_bool(&builder, muted);
  }
  auto* pod = static_cast<spa_pod*>(spa_pod_builder_pop(&builder, &frame));

  pw_node_set_param(nd.proxy, SPA_PARAM_Props, 0, pod);

  const bool before = nd.muted;
  nd.swMute = muted;
  if (isRoutelessSource) {
    nd.monitorMute = muted;
  }
  if (nd.hasRoute && nd.routeIndex >= 0) {
    nd.nodeRouteMute = muted;
  }
  recomputeEffectiveMute(nd);
  if (before != nd.muted) {
    if (id == m_state.defaultSinkId && m_state.defaultSinkId != 0) {
      emitVolumePreview(false, id, nd.volume);
    } else if (id == m_state.defaultSourceId && m_state.defaultSourceId != 0) {
      emitVolumePreview(true, id, nd.volume);
    }
    rebuildState();
  }
}

void PipeWireService::setSinkVolume(std::uint32_t id, float volume) {
  setNodeVolume(id, volume);
  if (id == m_state.defaultSinkId && m_state.defaultSinkId != 0) {
    emitVolumePreview(false, id, volume);
  }
}
void PipeWireService::setSinkMuted(std::uint32_t id, bool muted) { setNodeMuted(id, muted); }
void PipeWireService::requestAutomaticSink(std::uint32_t id, std::uint64_t selectionRevision,
                                           std::chrono::steady_clock::time_point expires,
                                           std::function<bool(const AudioState&)> stillApplies) {
  if (m_profileIntents.blocksAutomaticOutput(AudioProfileIntents::Clock::now())) {
    return;
  }
  (void)queueDefaultNode(id, expires, [this, selectionRevision, applies = std::move(stillApplies)](const auto& state) {
    return !m_profileIntents.blocksAutomaticOutput(AudioProfileIntents::Clock::now())
        && m_outputSelectionRevision.current({selectionRevision}) && applies(state);
  });
}
void PipeWireService::setSourceVolume(std::uint32_t id, float volume) {
  setNodeVolume(id, volume);
  if (id == m_state.defaultSourceId && m_state.defaultSourceId != 0) {
    emitVolumePreview(true, id, volume);
  }
}
void PipeWireService::setSourceMuted(std::uint32_t id, bool muted) { setNodeMuted(id, muted); }
void PipeWireService::setDefaultSource(std::uint32_t id) { (void)requestDefaultDevice(id); }

std::optional<bool> PipeWireService::monoAudio() const {
  return m_wpMixer != nullptr ? m_wpMixer->monoAudio() : std::nullopt;
}

void PipeWireService::setMonoAudio(bool mono) {
  if (m_wpMixer != nullptr) {
    m_wpMixer->setMonoAudio(mono);
  }
}

void PipeWireService::setProgramOutputVolume(std::uint32_t id, float volume) { setNodeVolume(id, volume); }
void PipeWireService::setProgramOutputMuted(std::uint32_t id, bool muted) { setNodeMuted(id, muted); }

void PipeWireService::noteManualDefault(AudioProfileIntents::Direction direction) {
  const bool output = direction == AudioProfileIntents::Direction::Output;
  m_wpMixer->cancelDefaultNode(output ? "Audio/Sink" : "Audio/Source");
  if (output) {
    // A manual choice wins before the new node exists, and even when reselecting the same output.
    m_outputSelectionRevision.advance();
  }
}

void PipeWireService::finishProfileSwitch(AudioProfileIntents::Direction direction, const AudioState& next) {
  auto* intent = m_profileIntents.pending(direction, AudioProfileIntents::Clock::now());
  if (!intent) {
    return;
  }
  auto& pending = *intent;
  const auto card = m_devices.find(pending.port.card);
  if (card == m_devices.end() || card->second.proxy == nullptr || m_wpMixer == nullptr) {
    m_profileIntents.cancel(direction);
    return;
  }
  const bool output = direction == AudioProfileIntents::Direction::Output;
  const std::uint32_t spaDirection = output ? SPA_DIRECTION_OUTPUT : SPA_DIRECTION_INPUT;
  const auto& device = card->second;
  const auto* route = otherProfilePortRoute(pending.port, spaDirection, device.routes);
  if (route == nullptr) {
    m_profileIntents.clearTarget(direction);
    // A profile with several ports on one PCM (ACP analog) may land on another port of the same device.
    const bool landed = std::ranges::any_of(device.routes, [&](const auto& r) { return r.profile == pending.port.profile; });
    const auto entry = std::ranges::find_if(device.ports, [&](const auto& p) {
      return p.index == pending.port.index && p.direction == spaDirection;
    });
    if (!landed || pending.routeSent || entry == device.ports.end()) {
      return;
    }
    for (const std::int32_t d : entry->devices) {
      if (std::ranges::any_of(device.routes, [&](const auto& r) { return r.device == d && r.direction == spaDirection; })) {
        alignas(8) std::uint8_t buffer[256];
        spa_pod_builder builder;
        spa_pod_builder_init(&builder, buffer, sizeof(buffer));
        const auto* pod = buildOutputRoute(builder, {pending.port.card, d, pending.port.profile, pending.port.index});
        pending.routeSent = pod != nullptr && pw_device_set_param(device.proxy, SPA_PARAM_Route, 0, pod) >= 0;
        break;
      }
    }
    return;
  }
  const auto node = std::ranges::find_if(m_nodes, [&](const auto& entry) {
    const auto& nd = entry.second;
    return nd != nullptr && nd->deviceId == pending.port.card && nd->profileDevice == route->device
        && nd->mediaClass == (output ? "Audio/Sink" : "Audio/Source");
  });
  if (node == m_nodes.end()) {
    m_profileIntents.clearTarget(direction);
    return;
  }
  std::uint32_t pick = node->first;
  if (output) {
    for (const SinkChoice& choice : sinkChoices(next)) {
      if (choice.node != nullptr && choice.node->id == pick) {
        pick = choice.pickId;
        break;
      }
    }
  }
  const auto selected = m_nodes.find(pick);
  if (selected == m_nodes.end() || selected->second->serial == 0 || selected->second->name.empty()) {
    m_profileIntents.clearTarget(direction);
    return;
  }
  const AudioProfileIntents::Target identity{pick, selected->second->serial, selected->second->name};
  const auto ticket = m_profileIntents.ticket(direction);
  if (m_profileIntents.ownsTarget(ticket, identity)) {
    if ((output ? next.defaultSinkId : next.defaultSourceId) == pick) {
      m_profileIntents.confirm(direction);
    }
    return;
  }
  // If the route appeared on a replacement node, retarget under the original
  // deadline. The old node's queued callback no longer owns this intent.
  m_profileIntents.selectTarget(direction, identity);
  if (!queueDefaultNode(pick, pending.deadline, {}, ticket)) {
    m_profileIntents.clearTarget(direction);
  }
}

bool PipeWireService::requestDefaultDevice(std::uint32_t id, AudioPortId port) {
  if (id == 0) {
    const auto& outputs = m_state.otherProfileOutputs;
    const auto& inputs = m_state.otherProfileInputs;
    const bool output = std::ranges::find(outputs, port, &AudioPort::id) != outputs.end();
    const auto card = m_devices.find(port.card);
    if ((!output && std::ranges::find(inputs, port, &AudioPort::id) == inputs.end()) || card == m_devices.end()
        || card->second.proxy == nullptr || m_wpMixer == nullptr) {
      return false;
    }
    alignas(8) std::uint8_t buffer[128];
    spa_pod_builder builder;
    spa_pod_builder_init(&builder, buffer, sizeof(buffer));
    const auto* pod = buildProfileRequest(builder, port.profile);
    if (!pod || pw_device_set_param(card->second.proxy, SPA_PARAM_Profile, 0, pod) < 0) {
      return false;
    }
    const auto direction = output ? AudioProfileIntents::Direction::Output : AudioProfileIntents::Direction::Input;
    m_profileIntents.begin(direction, port, AudioProfileIntents::Clock::now() + kProfileSwitchTimeout);
    noteManualDefault(direction);
    return true;
  }
  const auto it = m_nodes.find(id);
  if (it == m_nodes.end() || (it->second->mediaClass != "Audio/Sink" && it->second->mediaClass != "Audio/Source")) {
    return false;
  }
  if (m_wpMixer == nullptr) {
    kLog.warn("unable to set the default audio device - WirePlumber unavailable");
    return false;
  }
  if (it->second->serial == 0) {
    return false;
  }
  const auto direction = it->second->mediaClass == "Audio/Sink"
      ? AudioProfileIntents::Direction::Output : AudioProfileIntents::Direction::Input;
  bool alreadyDefault = false;
  if (port.index >= 0) {
    const auto choices = sinkChoices(m_state);
    const auto row = std::ranges::find_if(choices, [&](const SinkChoice& c) {
      return c.pickId == id && c.portId() == port && c.available();
    });
    const auto card = m_devices.find(port.card);
    if (row == choices.end() || card == m_devices.end() || !card->second.proxy) {
      return false;
    }
    if (!row->port->active) {
      alignas(8) std::uint8_t buffer[256];
      spa_pod_builder builder;
      spa_pod_builder_init(&builder, buffer, sizeof(buffer));
      auto* pod = buildOutputRoute(builder, port);
      if (!pod || pw_device_set_param(card->second.proxy, SPA_PARAM_Route, 0, pod) < 0) {
        return false;
      }
    }
    alreadyDefault = m_state.defaultSinkId == id || m_state.defaultSinkId == row->node->id;
  }
  m_profileIntents.cancel(direction);
  noteManualDefault(direction);
  return alreadyDefault || queueDefaultNode(id, AudioProfileIntents::Clock::now() + std::chrono::seconds(3));
}

bool PipeWireService::queueDefaultNode(std::uint32_t id, std::chrono::steady_clock::time_point expires,
                                       std::function<bool(const AudioState&)> stillApplies,
                                       std::optional<AudioProfileIntents::Ticket> profileTicket) {
  const auto it = m_nodes.find(id);
  if (it == m_nodes.end() || it->second->serial == 0 || m_wpMixer == nullptr) {
    return false;
  }
  const auto& node = *it->second;
  const bool automatic = static_cast<bool>(stillApplies);
  m_wpMixer->setDefaultNode({
      .id = id,
      .serial = node.serial,
      .name = node.name,
      .mediaClass = node.mediaClass,
      .expires = expires,
      .automatic = automatic,
      .stillValid = [this, alive = std::weak_ptr(m_defaultRequestOwner),
                     identity = AudioProfileIntents::Target{id, node.serial, node.name},
                     generation = m_graphGeneration.ticket(), profileTicket, applies = std::move(stillApplies)] {
        if (alive.expired() || !m_graphGeneration.current(generation)
            || (profileTicket && !m_profileIntents.ownsTarget(*profileTicket, identity))) return false;
        const auto target = m_nodes.find(identity.id);
        return target != m_nodes.end() && target->second->serial == identity.serial
            && target->second->name == identity.name && (!applies || (registryReady() && applies(m_state)));
      },
  });
  return true;
}

void PipeWireService::setVolume(float volume) {
  const auto* sink = defaultSink();
  if (sink == nullptr) {
    return;
  }
  const std::uint32_t sinkId = sink->id;
  volume = std::clamp(volume, 0.0F, 1.5F);
  setNodeVolume(sinkId, volume);
  emitVolumePreview(false, sinkId, volume);
}

void PipeWireService::setMuted(bool muted) {
  const auto* sink = defaultSink();
  if (sink == nullptr) {
    return;
  }
  const std::uint32_t sinkId = sink->id;
  const float previewVolume = sink->volume;
  setNodeMuted(sinkId, muted);
  emitVolumePreview(false, sinkId, previewVolume);
}

void PipeWireService::setMicVolume(float volume) {
  const auto* source = defaultSource();
  if (source == nullptr) {
    return;
  }
  const std::uint32_t sourceId = source->id;
  volume = std::clamp(volume, 0.0F, 1.5F);
  setNodeVolume(sourceId, volume);
  emitVolumePreview(true, sourceId, volume);
}

void PipeWireService::setMicMuted(bool muted) {
  const auto* source = defaultSource();
  if (source == nullptr) {
    return;
  }
  const std::uint32_t sourceId = source->id;
  const float previewVolume = source->volume;
  setNodeMuted(sourceId, muted);
  emitVolumePreview(true, sourceId, previewVolume);
}

void PipeWireService::emitVolumePreview(bool isInput, std::uint32_t id, float volume) const {
  if (!m_volumePreviewCallback) {
    return;
  }
  const auto it = m_nodes.find(id);
  const bool muted = (it != m_nodes.end()) ? it->second->muted : false;
  m_volumePreviewCallback(isInput, id, std::clamp(volume, 0.0F, 1.5F), muted);
}

void PipeWireService::emitChanged() {
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void PipeWireService::moveProgramOutput(std::uint32_t programStreamId, std::uint32_t targetSinkId) {
  if (m_defaultMetadata == nullptr) {
    kLog.warn("moveProgramOutput: default metadata not available");
    return;
  }

  if (!m_nodes.contains(programStreamId)) {
    kLog.warn("moveProgramOutput: unknown program stream id {}", programStreamId);
    return;
  }

  // pipewire-pulse writes the deprecated target.node (an object.id) next to target.object whenever a
  // Pulse client moves a stream. target.object wins while it is set, so a leftover target.node would
  // silently re-pin the stream the moment the route is cleared: drop it either way.
  const auto clearProperty = [this, programStreamId](const char* key) {
    const int ret = pw_metadata_set_property(m_defaultMetadata, programStreamId, key, nullptr, nullptr);
    if (ret < 0) {
      kLog.warn("moveProgramOutput: failed to clear {} for stream {} ({})", key, programStreamId, ret);
    }
  };

  if (targetSinkId == 0) {
    clearProperty(PW_KEY_TARGET_OBJECT);
    clearProperty(kMetadataTargetNodeKey);
    return;
  }

  const auto sinkIt = m_nodes.find(targetSinkId);
  if (sinkIt == m_nodes.end()) {
    kLog.warn("moveProgramOutput: unknown target sink id {}", targetSinkId);
    return;
  }
  if (sinkIt->second->serial == 0) {
    kLog.warn("moveProgramOutput: sink {} has no object.serial", targetSinkId);
    return;
  }

  const std::string serial = std::to_string(sinkIt->second->serial);
  const int ret =
      pw_metadata_set_property(m_defaultMetadata, programStreamId, PW_KEY_TARGET_OBJECT, "Spa:Id", serial.c_str());
  if (ret < 0) {
    kLog.warn("moveProgramOutput: failed to move stream {} to sink {} ({})", programStreamId, targetSinkId, ret);
    return;
  }
  clearProperty(kMetadataTargetNodeKey);
}

void PipeWireService::registerIpc(IpcService& ipc, std::function<float()> maxVolume) {
  const auto* parseVolumeValueError =
      "error: invalid volume value (use percent like 65 or 65%, or normalized like 0.65)\n";
  const auto* parseVolumeStepError = "error: invalid volume step (use percent like 5 or 5%, or normalized like 0.05)\n";

  ipc.bind(
      noctalia::cli::msg::volumeSet, [this, maxVolume, parseVolumeValueError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: volume-set requires <value>\n";
        }
        const auto* sink = defaultSink();
        if (!sink)
          return "error: no default output\n";

        const auto amount = noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!amount.has_value()) {
          return parseVolumeValueError;
        }

        setVolume(std::clamp(*amount, 0.0F, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::volumeUp, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: volume-up accepts at most one optional [step]\n";
        }
        const auto* sink = defaultSink();
        if (!sink)
          return "error: no default output\n";

        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }

        setVolume(relativeAdjustTarget(1, *step, 1.0F, sink->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::volumeDown, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: volume-down accepts at most one optional [step]\n";
        }
        const auto* sink = defaultSink();
        if (!sink)
          return "error: no default output\n";

        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }

        setVolume(relativeAdjustTarget(2, *step, -1.0F, sink->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::volumeMute, [this](const std::string&) -> std::string {
    const auto* sink = defaultSink();
    if (!sink)
      return "error: no default output\n";
    setMuted(!sink->muted);
    return "ok\n";
  });

  ipc.bind(
      noctalia::cli::msg::micVolumeSet,
      [this, maxVolume, parseVolumeValueError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: mic-volume-set requires <value>\n";
        }
        const auto* source = defaultSource();
        if (!source)
          return "error: no default input\n";

        const auto amount = noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!amount.has_value()) {
          return parseVolumeValueError;
        }

        setMicVolume(std::clamp(*amount, 0.0F, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::micVolumeUp, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: mic-volume-up accepts at most one optional [step]\n";
        }
        const auto* source = defaultSource();
        if (!source)
          return "error: no default input\n";

        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }

        setMicVolume(relativeAdjustTarget(3, *step, 1.0F, source->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::micVolumeDown,
      [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: mic-volume-down accepts at most one optional [step]\n";
        }
        const auto* source = defaultSource();
        if (!source)
          return "error: no default input\n";

        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }

        setMicVolume(relativeAdjustTarget(4, *step, -1.0F, source->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::micMute, [this](const std::string&) -> std::string {
    const auto* source = defaultSource();
    if (!source)
      return "error: no default input\n";
    setMicMuted(!source->muted);
    return "ok\n";
  });
}
