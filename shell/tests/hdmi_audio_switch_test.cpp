#include "pipewire/hdmi_audio_switch.h"
#include "pipewire/pipewire_service.h"
#include "tests/test_main.h"

#include <cassert>
#include <chrono>

using namespace std::chrono_literals;

TEST_MAIN(hdmi_audio_switch) {
  const AudioNode speaker{.id = 1, .name = "speakers", .deviceId = 42, .portType = "speaker"};
  const AudioNode buds{.id = 2, .name = "bluez_output.test.1", .deviceId = 43};
  const AudioNode dsp{.id = 3, .name = "filter", .enhances = "speakers"};
  const AudioNode display{.id = 4, .name = "tv", .deviceId = 42, .portType = "hdmi", .portConnected = true};
  const HdmiAudioSwitch::Clock::time_point start{};

  for (bool playing : {false, true}) {
    HdmiAudioSwitch policy;
    AudioState graph{.sinks = {speaker}, .defaultSinkId = 1, .playing = playing};
    assert(!policy.observe(graph, true, true, start));
    graph.sinks.push_back(buds);
    auto request = policy.observe(graph, true, true, start + 1s);
    assert(request && request->targetId == buds.id && request->appliesTo(graph));
    graph.playing = true;
    assert(!policy.observe(graph, true, true, start + 2s));
    graph.sinks.back().serial = 9002;
    assert(!request->appliesTo(graph)); // Same ID and name, different node incarnation.
    graph.sinks.back().serial = buds.serial;
    graph.sinks.pop_back();
    assert(!request->appliesTo(graph));
    assert(!policy.observe(graph, true, true, start + 3s));
    graph.sinks.push_back(AudioNode{.id = 2, .name = "unrelated"});
    assert(!request->appliesTo(graph));
    graph.sinks.back() = buds;
    graph.sinks.back().name = "bluez_output.test.headset";
    auto reconnect = policy.observe(graph, true, true, start + 4s);
    assert(reconnect && reconnect->targetName == graph.sinks.back().name);
    assert(!request->appliesTo(graph));
    graph.sinks.push_back(display);
    graph.defaultSinkId = display.id;
    assert(!reconnect->appliesTo(graph));
  }

  // Exact ALSA UCM shape from a running DSP-backed speaker, with missing port.type.
  AudioNode ucm = speaker;
  ucm.name = "alsa_output.pci-0000_00_1f.3-platform-skl_hda_dsp_generic.HiFi__Speaker__sink";
  ucm.portType.clear();
  AudioNode processor = dsp;
  processor.name = "andromeda_speakers";
  processor.enhances = ucm.name;
  for (bool useDsp : {false, true}) {
    HdmiAudioSwitch ucmPolicy;
    AudioState ucmGraph{.sinks = {ucm, processor}, .defaultSinkId = useDsp ? processor.id : ucm.id, .playing = true};
    assert(!ucmPolicy.observe(ucmGraph, true, true, start));
    ucmGraph.sinks.push_back(buds);
    const auto handoff = ucmPolicy.observe(ucmGraph, true, true, start + 1s);
    assert(handoff && handoff->targetId == buds.id && handoff->appliesTo(ucmGraph));
    ucmGraph.sinks[0].portType = "hdmi";
    assert(!handoff->appliesTo(ucmGraph));
    ucmGraph.sinks[0].portType.clear();
    ucmGraph.sinks[0].name = "alsa_output.example.HiFi__HDMI1__sink";
    ucmGraph.sinks[1].enhances = ucmGraph.sinks[0].name;
    assert(!handoff->appliesTo(ucmGraph));
  }
  {
    HdmiAudioSwitch displayPolicy;
    AudioState ucmGraph{.sinks = {ucm}, .defaultSinkId = ucm.id, .playing = true};
    assert(!displayPolicy.observe(ucmGraph, true, true, start));
    ucmGraph.sinks.push_back(display);
    assert(!displayPolicy.observe(ucmGraph, true, true, start + 6s));
  }
  {
    HdmiAudioSwitch unknownPolicy;
    AudioNode unknown = ucm;
    unknown.portType = "unknown";
    AudioState ucmGraph{.sinks = {unknown}, .defaultSinkId = unknown.id, .playing = true};
    assert(!unknownPolicy.observe(ucmGraph, true, true, start));
    ucmGraph.sinks.push_back(buds);
    const auto handoff = unknownPolicy.observe(ucmGraph, true, true, start + 1s);
    assert(handoff && handoff->targetId == buds.id);
  }
  {
    HdmiAudioSwitch latePolicy;
    AudioNode pendingCard = ucm;
    pendingCard.deviceId = 0;
    AudioState ucmGraph{.sinks = {pendingCard}, .defaultSinkId = pendingCard.id, .playing = true};
    assert(!latePolicy.observe(ucmGraph, true, true, start));
    ucmGraph.sinks.push_back(buds);
    assert(!latePolicy.observe(ucmGraph, true, true, start + 1s));
    ucmGraph.sinks[0].deviceId = ucm.deviceId;
    const auto handoff = latePolicy.observe(ucmGraph, true, true, start + 2s);
    assert(handoff && handoff->targetId == buds.id);
  }

  for (bool expires : {false, true}) {
    HdmiAudioSwitch duringSync;
    AudioState graph{.sinks = {speaker, dsp}, .defaultSinkId = dsp.id, .playing = true};
    assert(!duringSync.observe(graph, true, false, start));
    graph.sinks.push_back(buds);
    assert(!duringSync.observe(graph, true, false, start + 1s));
    const auto request = duringSync.observe(graph, true, true, start + (expires ? 6s : 5s));
    assert(request.has_value() != expires);
    if (request) assert(request->targetId == buds.id && request->appliesTo(graph));
  }
  {
    HdmiAudioSwitch disappeared;
    AudioState graph{.sinks = {speaker}, .defaultSinkId = speaker.id};
    assert(!disappeared.observe(graph, true, false, start));
    graph.sinks.push_back(buds);
    assert(!disappeared.observe(graph, true, false, start + 1s));
    graph.sinks.pop_back();
    assert(!disappeared.observe(graph, true, true, start + 2s));
    graph.sinks = {};
    assert(!disappeared.observe(graph, true, false, start + 3s));
    graph.sinks = {speaker, buds};
    assert(!disappeared.observe(graph, true, false, start + 4s));
    assert(!disappeared.observe(graph, true, true, start + 5s));
  }

  HdmiAudioSwitch policy;
  AudioState graph{.sinks = {speaker, buds}, .defaultSinkId = 1};
  assert(!policy.observe(graph, true, false, start));
  assert(!policy.observe(graph, true, true, start + 1s));
  graph.sinks = {speaker};
  assert(!policy.observe(graph, true, true, start + 6s));
  graph.defaultSinkId = 0;
  graph.sinks.push_back(buds);
  assert(!policy.observe(graph, true, true, start + 7s));
  graph.sinks.push_back(dsp);
  graph.defaultSinkId = dsp.id;
  graph.sinks[0].portType.clear();
  assert(!policy.observe(graph, true, true, start + 8s));
  graph.sinks[0] = speaker;
  auto late = policy.observe(graph, true, true, start + 9s);
  assert(late && late->targetId == buds.id);

  for (bool expired : {false, true}) {
    graph.sinks = {speaker};
    graph.defaultSinkId = 1;
    assert(!policy.observe(graph, true, true, start + 10s));
    graph.sinks.push_back(buds);
    graph.sinks.back().available = false;
    assert(!policy.observe(graph, true, true, start + 11s));
    graph.sinks.back().available = true;
    auto request = policy.observe(graph, true, true, start + (expired ? 16s : 15s));
    assert(request.has_value() != expired);
  }

  graph.sinks = {speaker};
  assert(!policy.observe(graph, true, true, start + 16s));
  graph.sinks.push_back(buds);
  assert(!policy.observe(graph, false, true, start + 17s));
  assert(!policy.observe(graph, true, true, start + 18s));
  graph.sinks = {speaker, display};
  auto hdmi = policy.observe(graph, true, true, start + 19s);
  assert(hdmi && hdmi->targetId == display.id);
  graph.defaultSinkId = display.id;
  graph.sinks.push_back(buds);
  assert(!policy.observe(graph, true, true, start + 20s));
  return 0;
}
