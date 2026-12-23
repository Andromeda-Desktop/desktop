#include "pipewire/sound_routes.h"

#include <cstdio>

using namespace xdpu;

namespace {

  int failures = 0;

  void expect(const char* what, const std::vector<SoundNode>& nodes, const std::set<SoundLink>& wanted) {
    if (soundRoutes(nodes, {"zen"}) != wanted) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }

  SoundNode playback(uint32_t id, const char* app, const char* pid, const char* name) {
    return {.id = id, .role = SoundNode::Role::Playback, .appId = app, .processId = pid, .names = {name},
            .ports = {{id * 10 + 1, "FL"}, {id * 10 + 2, "FR"}}};
  }

  SoundNode microphone(uint32_t id, const char* app, const char* pid, const char* name) {
    return {.id = id, .role = SoundNode::Role::Microphone, .appId = app, .processId = pid, .names = {name},
            .ports = {{id * 10 + 1, "MONO"}}};
  }

} // namespace

int main() {
  const SoundNode mic = microphone(1, "zen", "7", "Meet");
  const SoundNode call = playback(2, "zen", "7", "Meet");
  const SoundNode music = playback(3, "spotify", "8", "Song");
  expect("another app's playback reaches the microphone", {mic, music}, {{31, 11}, {32, 11}});
  expect("the call never echoes", {mic, call}, {});
  expect("another tab is heard beside the call", {mic, call, playback(4, "zen", "7", "Video")}, {{41, 11}, {42, 11}});
  SoundNode renamed = call;
  renamed.names.insert("(3) Meet");
  expect("a call that changed its title stays out", {mic, renamed, playback(4, "zen", "7", "Video")}, {{41, 11}, {42, 11}});
  expect("an app that does not name its calls keeps all of its playback out",
         {microphone(1, "zen", "7", "RecordStream"), playback(2, "zen", "7", "Playback")}, {});
  expect("a stream of the same process is the app's own", {mic, playback(2, "", "7", "Meet")}, {});
  expect("an app that does not share gets nothing", {microphone(1, "discord", "9", "Voice"), music}, {});

  SoundNode stereo = mic;
  stereo.ports = {{11, "FL"}, {12, "FR"}};
  expect("stereo keeps its sides", {stereo, music}, {{31, 11}, {32, 12}});
  SoundNode center = music;
  center.ports = {{31, "FC"}};
  expect("a channel without a counterpart goes to both sides", {stereo, center}, {{31, 11}, {31, 12}});
  return failures == 0 ? 0 : 1;
}
