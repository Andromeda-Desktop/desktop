#include "pipewire/audio_route_selection.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <spa/param/profile.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>

namespace {
  [[nodiscard]] std::string routePortType(const spa_pod* param) {
    const spa_pod_prop* info = spa_pod_find_prop(param, nullptr, SPA_PARAM_ROUTE_info);
    if (info == nullptr || !spa_pod_is_struct(&info->value)) {
      return {};
    }
    spa_pod_parser parser;
    spa_pod_frame frame;
    spa_pod_parser_pod(&parser, &info->value);
    std::int32_t count = 0;
    if (spa_pod_parser_push_struct(&parser, &frame) < 0 || spa_pod_parser_get_int(&parser, &count) < 0) {
      return {};
    }
    for (std::int32_t i = 0; i < count; ++i) {
      const char* key = nullptr;
      const char* value = nullptr;
      if (spa_pod_parser_get_string(&parser, &key) < 0 || spa_pod_parser_get_string(&parser, &value) < 0) {
        break;
      }
      if (std::strcmp(key, "port.type") == 0) {
        return value;
      }
    }
    return {};
  }

  std::vector<std::int32_t> routeIds(const spa_pod* param, std::uint32_t key) {
    const auto* p = spa_pod_find_prop(param, nullptr, key);
    if (!p || !spa_pod_is_array(&p->value) || SPA_POD_ARRAY_VALUE_TYPE(&p->value) != SPA_TYPE_Int
        || SPA_POD_ARRAY_VALUE_SIZE(&p->value) != sizeof(std::int32_t)) {
      return {};
    }
    std::uint32_t count = 0;
    const auto* data = static_cast<const std::int32_t*>(spa_pod_get_array(&p->value, &count));
    return {data, data + count};
  }

  [[nodiscard]] bool routeMatchesDevice(const PipeWireService::DeviceRouteData& route, std::int32_t profileDevice) {
    return profileDevice == kAnyProfileDevice || route.device == profileDevice;
  }

  [[nodiscard]] bool routeIsSelectable(
      const PipeWireService::DeviceRouteData& route, std::uint32_t wantDirection, std::int32_t profileDevice
  ) {
    return route.index >= 0
        && route.direction == wantDirection
        && route.available != SPA_PARAM_AVAILABILITY_no
        && routeMatchesDevice(route, profileDevice);
  }

  [[nodiscard]] bool routeIsBetterCandidate(
      const PipeWireService::DeviceRouteData& candidate, const PipeWireService::DeviceRouteData& current
  ) {
    const bool candidateAvailable = candidate.available == SPA_PARAM_AVAILABILITY_yes;
    const bool currentAvailable = current.available == SPA_PARAM_AVAILABILITY_yes;
    if (candidateAvailable != currentAvailable) {
      return candidateAvailable;
    }
    return candidate.priority > current.priority;
  }
} // namespace

std::optional<PipeWireService::DeviceRouteData> parseAudioRoute(const spa_pod* param, const spa_pod** outProps) {
  PipeWireService::DeviceRouteData route;
  const char* label = nullptr;
  const spa_pod* props = nullptr;
  if (!param || spa_pod_parse_object(
          param, SPA_TYPE_OBJECT_ParamRoute, nullptr,
          SPA_PARAM_ROUTE_index, SPA_POD_Int(&route.index),
          SPA_PARAM_ROUTE_direction, SPA_POD_Id(&route.direction),
          SPA_PARAM_ROUTE_device, SPA_POD_OPT_Int(&route.device),
          SPA_PARAM_ROUTE_profile, SPA_POD_OPT_Int(&route.profile),
          SPA_PARAM_ROUTE_priority, SPA_POD_OPT_Int(&route.priority),
          SPA_PARAM_ROUTE_available, SPA_POD_OPT_Id(&route.available),
          SPA_PARAM_ROUTE_description, SPA_POD_OPT_String(&label),
          SPA_PARAM_ROUTE_props, SPA_POD_OPT_PodObject(&props)
      ) < 0 || route.index < 0) {
    return std::nullopt;
  }
  if (outProps) {
    *outProps = props;
  }
  if (props) {
    if (const auto* mute = spa_pod_find_prop(props, nullptr, SPA_PROP_mute)) {
      spa_pod_get_bool(&mute->value, &route.muted);
    }
  }
  route.portType = routePortType(param);
  route.label = label ? label : "";
  if (route.device < 0) {
    route.devices = routeIds(param, SPA_PARAM_ROUTE_devices);
    route.profiles = routeIds(param, SPA_PARAM_ROUTE_profiles);
  }
  return route;
}

const spa_pod* buildOutputRoute(spa_pod_builder& builder, AudioPortId port) {
  return static_cast<const spa_pod*>(spa_pod_builder_add_object(
      &builder, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route,
      SPA_PARAM_ROUTE_index, SPA_POD_Int(port.index),
      SPA_PARAM_ROUTE_device, SPA_POD_Int(port.device),
      SPA_PARAM_ROUTE_save, SPA_POD_Bool(true)));
}

std::optional<PipeWireService::DeviceProfileData> parseAudioProfile(const spa_pod* param) {
  PipeWireService::DeviceProfileData profile;
  const char* name = nullptr;
  if (!param || spa_pod_parse_object(
          param, SPA_TYPE_OBJECT_ParamProfile, nullptr,
          SPA_PARAM_PROFILE_index, SPA_POD_Int(&profile.index),
          SPA_PARAM_PROFILE_name, SPA_POD_OPT_String(&name),
          SPA_PARAM_PROFILE_priority, SPA_POD_OPT_Int(&profile.priority),
          SPA_PARAM_PROFILE_available, SPA_POD_OPT_Id(&profile.available)
      ) < 0 || profile.index < 0) {
    return std::nullopt;
  }
  profile.off = name != nullptr && std::string_view(name) == "off";
  return profile;
}

const spa_pod* buildProfileRequest(spa_pod_builder& builder, std::int32_t profile) {
  return static_cast<const spa_pod*>(spa_pod_builder_add_object(
      &builder, SPA_TYPE_OBJECT_ParamProfile, SPA_PARAM_Profile,
      SPA_PARAM_PROFILE_index, SPA_POD_Int(profile),
      SPA_PARAM_PROFILE_save, SPA_POD_Bool(false)));
}

void appendOtherProfilePorts(
    std::vector<AudioPort>& out, std::uint32_t card, std::uint32_t direction, AudioDeviceRoutes routes,
    AudioDeviceRoutes ports, std::span<const PipeWireService::DeviceProfileData> profiles
) {
  const auto active = std::ranges::find_if(routes, [](const auto& r) { return r.profile >= 0; });
  if (active == routes.end()) {
    return;
  }
  const auto holds = [](const PipeWireService::DeviceRouteData& port, std::int32_t profile) {
    return std::ranges::find(port.profiles, profile) != port.profiles.end();
  };
  const auto kept = [&](std::int32_t profile) {
    return std::ranges::count_if(routes, [&](const auto& route) {
      return std::ranges::any_of(ports, [&](const auto& port) {
        return port.index == route.index && port.direction == route.direction && holds(port, profile);
      });
    });
  };
  for (const auto& port : ports) {
    if (port.direction != direction || port.index < 0 || port.label.empty() || port.profiles.empty()
        || port.available == SPA_PARAM_AVAILABILITY_no || holds(port, active->profile)) {
      continue;
    }
    const PipeWireService::DeviceProfileData* best = nullptr;
    std::ptrdiff_t bestKept = -1;
    for (const auto& profile : profiles) {
      if (profile.available == SPA_PARAM_AVAILABILITY_no || !holds(port, profile.index)) {
        continue;
      }
      const auto k = kept(profile.index);
      if (best == nullptr || k > bestKept || (k == bestKept && profile.priority > best->priority)) {
        best = &profile;
        bestKept = k;
      }
    }
    if (best != nullptr) {
      out.push_back({{card, -1, best->index, port.index}, port.label, port.portType, false});
    }
  }
}

const PipeWireService::DeviceRouteData*
otherProfilePortRoute(AudioPortId port, std::uint32_t direction, AudioDeviceRoutes routes) {
  const auto it = std::ranges::find_if(routes, [&](const auto& r) {
    return r.index == port.index && r.direction == direction && r.profile == port.profile && r.device >= 0;
  });
  return it != routes.end() ? &*it : nullptr;
}

void bindOutputPorts(AudioNode& node, std::int32_t device, AudioDeviceRoutes routes, AudioDeviceRoutes ports) {
  node.ports.clear();
  if (device < 0 || !node.deviceId || ports.empty()) {
    return;
  }
  const auto* active = audioNodeRoute({}, routes, SPA_DIRECTION_OUTPUT, device);
  const auto matches = [device, active](const auto& port) {
    return port.direction == SPA_DIRECTION_OUTPUT && port.index >= 0
        && std::ranges::find(port.devices, device) != port.devices.end()
        && (!active || active->profile < 0 || port.profiles.empty()
            || std::ranges::find(port.profiles, active->profile) != port.profiles.end());
  };
  const auto assigned = std::ranges::find_if(ports, [&](const auto& p) {
    return active && p.index == active->index && matches(p);
  });
  if (assigned == ports.end()) {
    // A disconnected HDMI node may have no active Route at all.
    if (!active && !node.portConnected && std::ranges::any_of(ports, matches)
        && std::ranges::none_of(ports, [&](const auto& p) {
             return matches(p) && p.available != SPA_PARAM_AVAILABILITY_no;
           })) {
      node.available = false;
    }
    return;
  }
  if (!node.portConnected && assigned->available == SPA_PARAM_AVAILABILITY_no) {
    node.available = false;
  }
  if (active->profile < 0 || assigned->label.empty() || assigned->profiles.empty()) {
    return;
  }
  if (std::ranges::count_if(ports, matches) < 2) {
    return;
  }
  for (const auto& p : ports) {
    if (!matches(p) || p.label.empty() || p.profiles.empty()) {
      continue;
    }
    const bool selected = p.index == active->index;
    if (!selected && p.available == SPA_PARAM_AVAILABILITY_no) {
      continue;
    }
    node.ports.push_back({{node.deviceId, device, active->profile, p.index}, p.label, p.portType, selected});
  }
}

const PipeWireService::DeviceRouteData*
activeAudioDeviceRoute(AudioDeviceRoutes routes, std::uint32_t wantDirection, std::int32_t profileDevice) {
  const PipeWireService::DeviceRouteData* best = nullptr;
  for (const auto& route : routes) {
    if (!routeIsSelectable(route, wantDirection, profileDevice)) {
      continue;
    }
    if (best == nullptr || routeIsBetterCandidate(route, *best)) {
      best = &route;
    }
  }
  return best;
}

bool audioNodeRouteAvailable(
    AudioDeviceRoutes nodeRoutes, AudioDeviceRoutes deviceRoutes, std::uint32_t wantDirection,
    std::int32_t profileDevice
) {
  if (activeAudioDeviceRoute(nodeRoutes, wantDirection, kAnyProfileDevice) != nullptr
      || activeAudioDeviceRoute(deviceRoutes, wantDirection, profileDevice) != nullptr) {
    return true;
  }

  const auto matchesDirection = [wantDirection](const PipeWireService::DeviceRouteData& route) {
    return route.direction == wantDirection;
  };
  const auto matchesDevice = [wantDirection, profileDevice](const PipeWireService::DeviceRouteData& route) {
    return route.direction == wantDirection && routeMatchesDevice(route, profileDevice);
  };
  return !std::ranges::any_of(nodeRoutes, matchesDirection) && !std::ranges::any_of(deviceRoutes, matchesDevice);
}

const PipeWireService::DeviceRouteData* audioNodeRoute(
    AudioDeviceRoutes nodeRoutes, AudioDeviceRoutes deviceRoutes, std::uint32_t wantDirection,
    std::int32_t profileDevice
) {
  const auto best = [wantDirection](AudioDeviceRoutes routes, std::int32_t device) {
    const PipeWireService::DeviceRouteData* found = nullptr;
    for (const auto& route : routes) {
      if (route.index >= 0
          && route.direction == wantDirection
          && routeMatchesDevice(route, device)
          && (found == nullptr || routeIsBetterCandidate(route, *found))) {
        found = &route;
      }
    }
    return found;
  };
  const PipeWireService::DeviceRouteData* nodeRoute = best(nodeRoutes, kAnyProfileDevice);
  return nodeRoute != nullptr ? nodeRoute : best(deviceRoutes, profileDevice);
}

namespace {
  bool headphonesRoute(const PipeWireService::DeviceRouteData& route) {
    return (route.portType == "headphones" || route.portType == "headset") && route.available != SPA_PARAM_AVAILABILITY_no;
  }
} // namespace

bool headphonesUnplugged(
    AudioDeviceRoutes before, const PipeWireService::DeviceRouteData& now, AudioDeviceRoutes ports
) {
  if (now.direction != SPA_DIRECTION_OUTPUT) {
    return false;
  }
  const auto was = std::ranges::find_if(before, [&now](const PipeWireService::DeviceRouteData& r) {
    return r.direction == SPA_DIRECTION_OUTPUT && r.device == now.device;
  });
  if (was == before.end() || !headphonesRoute(*was) || headphonesRoute(now)) {
    return false;
  }
  // Choosing speakers while the jack is still present isn't an unplug.
  if (was->index == now.index || was->profile < 0 || was->profile != now.profile) {
    return true;
  }
  return std::ranges::none_of(ports, [&](const auto& port) {
    return port.index == was->index && port.direction == now.direction && port.available != SPA_PARAM_AVAILABILITY_no
        && std::ranges::find(port.devices, now.device) != port.devices.end();
  });
}

std::string audioPortSignature(const AudioNode& node) {
  std::string key;
  for (const auto& p : node.ports) {
    key += std::format(
        "|{}:{}:{}:{}:{}:{}:{}", p.id.card, p.id.device, p.id.profile, p.id.index, p.active, p.type, p.label
    );
  }
  return key;
}

std::string otherProfileSignature(const AudioState& state) {
  std::string key;
  for (const auto* ports : {&state.otherProfileOutputs, &state.otherProfileInputs}) {
    key += '|';
    for (const AudioPort& p : *ports) {
      key += std::format(":{}:{}:{}:{}:{}", p.id.card, p.id.profile, p.id.index, p.label, p.type);
    }
  }
  return key;
}

std::vector<SinkChoice> sinkChoices(const AudioState& state) {
  std::vector<SinkChoice> out;
  for (const AudioNode& n : state.sinks) {
    if (!n.enhances.empty()) {
      continue;
    }
    std::uint32_t pick = n.id;
    for (const AudioNode& e : state.sinks) {
      if (e.enhances == n.name) {
        pick = e.id;
        break;
      }
    }
    const bool current = n.id == state.defaultSinkId || pick == state.defaultSinkId;
    if (!n.ports.empty()) {
      for (const auto& port : n.ports) {
        if (!port.active || n.available || current) {
          out.push_back({.node = &n, .pickId = pick, .current = current && port.active, .port = &port});
        }
      }
    } else if (n.available || current) {
      out.push_back({.node = &n, .pickId = pick, .current = current});
    }
  }
  for (const AudioPort& port : state.otherProfileOutputs) {
    out.push_back({.port = &port});
  }
  return out;
}
