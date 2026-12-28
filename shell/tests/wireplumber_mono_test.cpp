#include "pipewire/wireplumber_mixer.h"
#include "tests/test_check.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <poll.h>
#include <string>
#include <vector>

// Run through private_pipewire.sh: the mono switch against a real WirePlumber, seen through its own tools.
namespace {
  std::string output(const char* command) {
    FILE* pipe = popen(command, "r");
    TEST_CHECK(pipe != nullptr);
    std::string text;
    std::array<char, 256> chunk{};
    while (std::fgets(chunk.data(), chunk.size(), pipe) != nullptr) {
      text += chunk.data();
    }
    pclose(pipe);
    return text;
  }

  template <typename Ready> bool pumpUntil(WirePlumberMixer& mixer, Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      std::vector<pollfd> fds;
      const std::size_t start = mixer.addPollFds(fds);
      const int timeout = mixer.pollTimeoutMs();
      poll(fds.data(), fds.size(), timeout < 0 || timeout > 50 ? 50 : timeout);
      mixer.dispatch(fds, start);
      if (ready()) {
        return true;
      }
    }
    return false;
  }

  bool cardIsMono() { return output("pw-link -i").find("private-card:playback_MONO") != std::string::npos; }
  bool cardIsStereo() { return output("pw-link -i").find("private-card:playback_FL") != std::string::npos; }

  std::string savedSetting() { return output("wpctl settings node.features.audio.mono"); }
} // namespace

int main() {
  WirePlumberMixer mixer;
  int changes = 0;
  mixer.setMonoChangeCallback([&changes] { ++changes; });

  TEST_CHECK(pumpUntil(mixer, [&] { return mixer.monoAudio() == std::optional<bool>(false); }));
  TEST_CHECK(pumpUntil(mixer, cardIsStereo));

  mixer.setMonoAudio(true);
  TEST_CHECK(pumpUntil(mixer, [&] { return mixer.monoAudio() == std::optional<bool>(true) && cardIsMono(); }));
  TEST_CHECK(pumpUntil(mixer, [&] { return savedSetting().find("Saved: true") != std::string::npos; }));

  // Another program turns it off: the switch follows.
  const int before = changes;
  output("wpctl settings node.features.audio.mono false");
  TEST_CHECK(pumpUntil(mixer, [&] { return changes > before && mixer.monoAudio() == std::optional<bool>(false); }));
  TEST_CHECK(pumpUntil(mixer, cardIsStereo));

  // WirePlumber restarts: the saved choice comes back and the switch still works. It writes its file a moment after
  // the save.
  TEST_CHECK(pumpUntil(mixer, [&] {
    return output("cat \"$XDG_STATE_HOME/wireplumber/sm-settings\" 2>/dev/null")
               .find("node.features.audio.mono=true")
        != std::string::npos;
  }));
  TEST_CHECK(std::system("sh \"$PRIVATE_PIPEWIRE/restart-wireplumber\"") == 0);
  TEST_CHECK(pumpUntil(mixer, [&] { return mixer.monoAudio() == std::optional<bool>(true); }));
  mixer.setMonoAudio(false);
  TEST_CHECK(pumpUntil(mixer, [&] { return savedSetting().find("Saved: false") != std::string::npos; }));
  return 0;
}
