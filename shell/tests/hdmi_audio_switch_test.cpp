#include "pipewire/hdmi_audio_switch.h"
#include "pipewire/pipewire_service.h"

#include <cassert>
#include <chrono>

using namespace std::chrono_literals;

int main() {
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
    auto request = policy.observe(graph, true, true, start + (expired ? 15s : 12s));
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
}
