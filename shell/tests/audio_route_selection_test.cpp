#include "pipewire/audio_route_selection.h"
#include "tests/test_main.h"

#include <print>
#include <spa/param/profile.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <vector>

namespace {
  bool expectRoute(
      const PipeWireService::DeviceRouteData* actual, std::int32_t expectedDevice, bool expectedMuted,
      const char* message
  ) {
    if (actual != nullptr && actual->device == expectedDevice && actual->muted == expectedMuted) {
      return true;
    }
    std::println(
        stderr, "audio_route_selection_test: {}: expected device {} muted={}, got device {} muted={}", message,
        expectedDevice, expectedMuted, actual != nullptr ? actual->device : -1, actual != nullptr && actual->muted
    );
    return false;
  }
} // namespace

TEST_MAIN(audio_route_selection) {
  using Route = PipeWireService::DeviceRouteData;
  const std::vector<Route> outputRoutes = {
      Route{.index = 0, .device = 0, .direction = SPA_DIRECTION_OUTPUT, .priority = 100, .muted = false},
      Route{.index = 1, .device = 1, .direction = SPA_DIRECTION_OUTPUT, .priority = 200, .muted = true},
  };

  bool ok = true;
  ok = expectRoute(activeAudioDeviceRoute(outputRoutes, SPA_DIRECTION_OUTPUT, 0), 0, false, "speaker route") && ok;
  ok = expectRoute(activeAudioDeviceRoute(outputRoutes, SPA_DIRECTION_OUTPUT, 1), 1, true, "headphone route") && ok;
  ok = expectRoute(
           activeAudioDeviceRoute(outputRoutes, SPA_DIRECTION_OUTPUT, kAnyProfileDevice), 1, true, "unbound fallback"
       )
      && ok;

  if (activeAudioDeviceRoute(outputRoutes, SPA_DIRECTION_OUTPUT, 9) != nullptr) {
    std::println(stderr, "audio_route_selection_test: unmatched profile device must not inherit another route");
    ok = false;
  }
  if (activeAudioDeviceRoute(outputRoutes, SPA_DIRECTION_INPUT, 0) != nullptr) {
    std::println(stderr, "audio_route_selection_test: direction mismatch must not select a route");
    ok = false;
  }

  // Within one profile device, an available route beats a higher-priority one of unknown availability.
  const std::vector<Route> sameDeviceRoutes = {
      Route{
          .index = 4,
          .device = 0,
          .direction = SPA_DIRECTION_OUTPUT,
          .priority = 100,
          .available = SPA_PARAM_AVAILABILITY_yes,
          .muted = true
      },
      Route{
          .index = 5,
          .device = 0,
          .direction = SPA_DIRECTION_OUTPUT,
          .priority = 200,
          .available = SPA_PARAM_AVAILABILITY_unknown,
          .muted = false
      },
  };
  ok = expectRoute(
           activeAudioDeviceRoute(sameDeviceRoutes, SPA_DIRECTION_OUTPUT, 0), 0, true, "available beats priority"
       )
      && ok;

  const std::vector<Route> unrelatedDeviceRoutes = {
      Route{.index = 2, .device = 1, .direction = SPA_DIRECTION_OUTPUT, .available = SPA_PARAM_AVAILABILITY_yes},
  };
  if (!audioNodeRouteAvailable({}, unrelatedDeviceRoutes, SPA_DIRECTION_OUTPUT, 0)) {
    std::println(stderr, "audio_route_selection_test: an unrelated device route must not hide the node");
    ok = false;
  }

  const std::vector<Route> unavailableMatchingRoutes = {
      Route{.index = 3, .device = 0, .direction = SPA_DIRECTION_OUTPUT, .available = SPA_PARAM_AVAILABILITY_no},
  };
  if (audioNodeRouteAvailable({}, unavailableMatchingRoutes, SPA_DIRECTION_OUTPUT, 0)) {
    std::println(stderr, "audio_route_selection_test: an unavailable matching device route must hide the node");
    ok = false;
  }

  // A jack unplug: the card's output route goes from headphones to speakers, or the headphones turn unavailable.
  const std::vector<Route> onHeadphones = {
      Route{.index = 1, .device = 0, .direction = SPA_DIRECTION_OUTPUT, .available = SPA_PARAM_AVAILABILITY_yes,
            .portType = "headphones"},
  };
  const Route toSpeaker{.index = 2, .device = 0, .direction = SPA_DIRECTION_OUTPUT,
                        .available = SPA_PARAM_AVAILABILITY_yes, .portType = "speaker"};
  Route goneHeadphones = onHeadphones[0];
  goneHeadphones.available = SPA_PARAM_AVAILABILITY_no;
  Route otherDevice = toSpeaker;
  otherDevice.device = 1;
  if (!headphonesUnplugged(onHeadphones, toSpeaker) || !headphonesUnplugged(onHeadphones, goneHeadphones)) {
    std::println(stderr, "audio_route_selection_test: leaving the headphones port must count as an unplug");
    ok = false;
  }
  if (headphonesUnplugged(onHeadphones, onHeadphones[0]) || headphonesUnplugged(onHeadphones, otherDevice)
      || headphonesUnplugged({}, toSpeaker)) {
    std::println(stderr, "audio_route_selection_test: an unchanged port, another device or a first route is no unplug");
    ok = false;
  }

  // The speaker row stands for its enhancer; unplugged HDMI is hidden; the enhancer itself is never a row.
  AudioState audio;
  audio.sinks = {
      AudioNode{.id = 10, .name = "hw_speaker"},
      AudioNode{.id = 11, .name = "hw_hdmi", .available = false},
      AudioNode{.id = 12, .name = "andromeda_speakers", .enhances = "hw_speaker"},
  };
  audio.defaultSinkId = 12;
  const std::vector<SinkChoice> choices = sinkChoices(audio);
  if (choices.size() != 1 || choices[0].node->id != 10 || choices[0].pickId != 12 || !choices[0].current) {
    std::println(stderr, "audio_route_selection_test: expected one current speaker row that picks the enhancer");
    ok = false;
  }

  alignas(8) std::uint8_t buffer[1024]{};
  spa_pod_builder builder;
  const std::int32_t devices[] = {4, 7};
  const std::int32_t profiles[] = {2, 3};
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));
  const auto speaker = parseAudioRoute(static_cast<const spa_pod*>(spa_pod_builder_add_object(
      &builder, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_EnumRoute,
      SPA_PARAM_ROUTE_index, SPA_POD_Int(25),
      SPA_PARAM_ROUTE_direction, SPA_POD_Id(SPA_DIRECTION_OUTPUT),
      SPA_PARAM_ROUTE_description, SPA_POD_String("Speakers"),
      SPA_PARAM_ROUTE_devices, SPA_POD_Array(sizeof(int), SPA_TYPE_Int, 2, devices),
      SPA_PARAM_ROUTE_profiles, SPA_POD_Array(sizeof(int), SPA_TYPE_Int, 2, profiles))));
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));
  const auto active = parseAudioRoute(static_cast<const spa_pod*>(spa_pod_builder_add_object(
      &builder, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route,
      SPA_PARAM_ROUTE_index, SPA_POD_Int(26),
      SPA_PARAM_ROUTE_direction, SPA_POD_Id(SPA_DIRECTION_OUTPUT),
      SPA_PARAM_ROUTE_device, SPA_POD_Int(7), SPA_PARAM_ROUTE_profile, SPA_POD_Int(3))));
  if (!active || !speaker || speaker->label != "Speakers" || speaker->devices.size() != 2
      || active->device != 7 || active->profile != 3) {
    std::println(stderr, "audio_route_selection_test: cannot decode a card route without volume props");
    return 1;
  }
  Route jack = *speaker;
  jack.index = 26;
  jack.portType = "headphones";
  jack.label = "Headphones";
  jack.available = SPA_PARAM_AVAILABILITY_yes;
  Route hdmi = *speaker;
  hdmi.index = 27;
  hdmi.devices = {8};
  hdmi.available = SPA_PARAM_AVAILABILITY_no;
  hdmi.portType = "hdmi";
  Route mic = jack;
  mic.index = 28;
  mic.direction = SPA_DIRECTION_INPUT;
  Route inactiveProfile = jack;
  inactiveProfile.index = 29;
  inactiveProfile.profiles = {4};
  std::vector<Route> ports{*speaker, jack, hdmi, mic, inactiveProfile};
  auto& analog = audio.sinks[0];
  analog.deviceId = 9;
  auto& display = audio.sinks[1];
  display.deviceId = 9;
  display.available = true;
  bindOutputPorts(display, 8, {}, ports);
  bindOutputPorts(analog, 7, {&*active, 1}, ports);
  const auto rows = sinkChoices(audio);
  if (rows.size() != 2 || rows[0].current || !rows[1].current || rows[0].pickId != 12
      || rows[0].portId() != AudioPortId{9, 7, 3, 25} || rows[1].portId().index != 26 || display.available) {
    std::println(stderr, "audio_route_selection_test: expected selectable speaker and active jack, no HDMI or mic");
    return 1;
  }
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));
  const auto* request = buildOutputRoute(builder, rows[0].portId());
  int index = -1, device = -1;
  bool save = false;
  if (!request || spa_pod_parse_object(
          request, SPA_TYPE_OBJECT_ParamRoute, nullptr, SPA_PARAM_ROUTE_index, SPA_POD_Int(&index),
          SPA_PARAM_ROUTE_device, SPA_POD_Int(&device), SPA_PARAM_ROUTE_save, SPA_POD_Bool(&save)
      ) < 0 || index != 25 || device != 7 || !save || spa_pod_find_prop(request, nullptr, SPA_PARAM_ROUTE_props)) {
    std::println(stderr, "audio_route_selection_test: select a card port without overwriting its volume");
    return 1;
  }
  Route selected = *active;
  selected.index = 25;
  const auto oldKey = audioPortSignature(analog);
  bindOutputPorts(analog, 7, {&selected, 1}, ports);
  const auto changed = sinkChoices(audio);
  if (changed.size() != 2 || !changed[0].current || changed[1].current || oldKey == audioPortSignature(analog)) {
    std::println(stderr, "audio_route_selection_test: moving to speakers must change selection on the same sink");
    return 1;
  }
  Route playingOnJack = *active;
  playingOnJack.portType = "headphones";
  if (headphonesUnplugged({&playingOnJack, 1}, selected, ports)) {
    std::println(stderr, "audio_route_selection_test: choosing speakers with the jack present must not pause media");
    return 1;
  }
  ports[1].available = SPA_PARAM_AVAILABILITY_unknown;
  if (headphonesUnplugged({&playingOnJack, 1}, selected, ports)) {
    std::println(stderr, "audio_route_selection_test: a jack without sensing must not pause media on a route change");
    return 1;
  }
  ports[1].available = SPA_PARAM_AVAILABILITY_no;
  if (!headphonesUnplugged({&playingOnJack, 1}, selected, ports)) {
    std::println(stderr, "audio_route_selection_test: physical unplug must still pause media");
    return 1;
  }
  bindOutputPorts(analog, 7, {&selected, 1}, ports);
  if (sinkChoices(audio).size() != 1) {
    std::println(stderr, "audio_route_selection_test: disconnected headphones must disappear");
    return 1;
  }
  audio.defaultSinkId = display.id;
  if (sinkChoices(audio).size() != 2) {
    std::println(stderr, "audio_route_selection_test: unavailable default must stay reachable");
    return 1;
  }
  for (auto status : {SPA_PARAM_AVAILABILITY_yes, SPA_PARAM_AVAILABILITY_unknown}) {
    display.available = true;
    ports[2].available = status;
    bindOutputPorts(display, 8, {}, ports);
    if (!display.available) {
      std::println(stderr, "audio_route_selection_test: do not hide HDMI on unknown or present");
      return 1;
    }
  }

  // UCM split profiles (Intel HDA HiFi): Speaker and Headphones never share a profile.
  using Profile = PipeWireService::DeviceProfileData;
  spa_pod_builder_init(&builder, buffer, sizeof(buffer));
  const auto parsedProfile = parseAudioProfile(static_cast<const spa_pod*>(spa_pod_builder_add_object(
      &builder, SPA_TYPE_OBJECT_ParamProfile, SPA_PARAM_EnumProfile,
      SPA_PARAM_PROFILE_index, SPA_POD_Int(2),
      SPA_PARAM_PROFILE_priority, SPA_POD_Int(10300),
      SPA_PARAM_PROFILE_available, SPA_POD_Id(SPA_PARAM_AVAILABILITY_yes))));
  if (!parsedProfile || parsedProfile->index != 2 || parsedProfile->priority != 10300
      || parsedProfile->available != SPA_PARAM_AVAILABILITY_yes) {
    std::println(stderr, "audio_route_selection_test: cannot decode a card profile");
    return 1;
  }
  std::vector<Profile> hifi{
      {.index = 0, .priority = 0, .available = SPA_PARAM_AVAILABILITY_yes},
      {.index = 1, .priority = 10400, .available = SPA_PARAM_AVAILABILITY_yes},
      {.index = 2, .priority = 10300, .available = SPA_PARAM_AVAILABILITY_yes},
      {.index = 3, .priority = 10300, .available = SPA_PARAM_AVAILABILITY_yes},
      {.index = 4, .priority = 10200, .available = SPA_PARAM_AVAILABILITY_yes},
  };
  const auto port = [](std::int32_t index, std::uint32_t direction, const char* label, std::vector<std::int32_t> in) {
    return Route{.index = index, .direction = direction, .available = SPA_PARAM_AVAILABILITY_unknown,
                 .portType = label, .label = label, .profiles = std::move(in)};
  };
  std::vector<Route> cardPorts{
      port(10, SPA_DIRECTION_OUTPUT, "Headphones", {1, 3}),
      port(11, SPA_DIRECTION_OUTPUT, "Speaker", {2, 4}),
      port(12, SPA_DIRECTION_INPUT, "Headset", {1, 2}),
      port(13, SPA_DIRECTION_INPUT, "Mic1", {1, 2, 3, 4}),
      port(14, SPA_DIRECTION_INPUT, "Mic2", {3, 4}),
      port(15, SPA_DIRECTION_OUTPUT, "HDMI1", {1, 2, 3, 4}),
  };
  cardPorts[5].available = SPA_PARAM_AVAILABILITY_no;
  const auto routeOf = [](std::int32_t index, std::int32_t device, std::uint32_t direction, std::int32_t profile) {
    return Route{.index = index, .device = device, .direction = direction, .profile = profile};
  };
  std::vector<Route> onJack{
      routeOf(10, 0, SPA_DIRECTION_OUTPUT, 1), routeOf(15, 1, SPA_DIRECTION_OUTPUT, 1),
      routeOf(12, 2, SPA_DIRECTION_INPUT, 1), routeOf(13, 3, SPA_DIRECTION_INPUT, 1),
  };
  const auto other = [&](std::uint32_t direction) {
    std::vector<AudioPort> out;
    appendOtherProfilePorts(out, 9, direction, onJack, cardPorts, hifi);
    return out;
  };
  auto outputs = other(SPA_DIRECTION_OUTPUT);
  if (outputs.size() != 1 || outputs[0].label != "Speaker" || outputs[0].id != AudioPortId{9, -1, 2, 11}) {
    std::println(stderr, "audio_route_selection_test: Speaker must be offered in the profile that keeps the headset mic");
    return 1;
  }
  const auto inputs = other(SPA_DIRECTION_INPUT);
  if (inputs.size() != 1 || inputs[0].id != AudioPortId{9, -1, 3, 14}) {
    std::println(stderr, "audio_route_selection_test: Mic2 must be offered in the profile that keeps the headphones");
    return 1;
  }
  hifi[2].available = SPA_PARAM_AVAILABILITY_no;
  if (other(SPA_DIRECTION_OUTPUT).at(0).id.profile != 4) {
    std::println(stderr, "audio_route_selection_test: an unavailable profile must not be picked");
    return 1;
  }
  hifi[4].available = SPA_PARAM_AVAILABILITY_no;
  if (!other(SPA_DIRECTION_OUTPUT).empty()) {
    std::println(stderr, "audio_route_selection_test: a port without an available profile is no row");
    return 1;
  }
  hifi[2].available = SPA_PARAM_AVAILABILITY_yes;
  if (![&] {
        std::vector<AudioPort> out;
        appendOtherProfilePorts(out, 9, SPA_DIRECTION_OUTPUT, {}, cardPorts, hifi);
        return out.empty();
      }()) {
    std::println(stderr, "audio_route_selection_test: a card without an active profile offers no other profile");
    return 1;
  }

  AudioState split;
  split.sinks = {AudioNode{.id = 40, .name = "hw_headphones", .deviceId = 9}};
  split.defaultSinkId = 40;
  split.otherProfileOutputs = other(SPA_DIRECTION_OUTPUT);
  const auto splitRows = sinkChoices(split);
  if (splitRows.size() != 2 || splitRows[1].node != nullptr || splitRows[1].pickId != 0 || splitRows[1].current
      || !splitRows[1].available() || splitRows[1].label() != "Speaker" || splitRows[1].portId().profile != 2) {
    std::println(stderr, "audio_route_selection_test: the Speaker of another profile must be a pickable output row");
    return 1;
  }

  const AudioPortId speakerPick = splitRows[1].portId();
  if (otherProfilePortRoute(speakerPick, SPA_DIRECTION_OUTPUT, onJack) != nullptr) {
    std::println(stderr, "audio_route_selection_test: the old profile must not count as switched");
    return 1;
  }
  const std::vector<Route> onSpeaker{routeOf(15, 1, SPA_DIRECTION_OUTPUT, 2), routeOf(11, 5, SPA_DIRECTION_OUTPUT, 2)};
  const auto* landed = otherProfilePortRoute(speakerPick, SPA_DIRECTION_OUTPUT, onSpeaker);
  if (landed == nullptr || landed->device != 5
      || otherProfilePortRoute(speakerPick, SPA_DIRECTION_INPUT, onSpeaker) != nullptr) {
    std::println(stderr, "audio_route_selection_test: the switched profile must name the Speaker's device");
    return 1;
  }

  spa_pod_builder_init(&builder, buffer, sizeof(buffer));
  const auto* profileRequest = buildProfileRequest(builder, 2);
  int profileIndex = -1;
  bool profileSave = true;
  if (!profileRequest || spa_pod_parse_object(
          profileRequest, SPA_TYPE_OBJECT_ParamProfile, nullptr, SPA_PARAM_PROFILE_index, SPA_POD_Int(&profileIndex),
          SPA_PARAM_PROFILE_save, SPA_POD_Bool(&profileSave)
      ) < 0 || profileIndex != 2 || profileSave) {
    std::println(stderr, "audio_route_selection_test: a profile request names the profile and leaves jack switching on");
    return 1;
  }

  return ok ? 0 : 1;
}
