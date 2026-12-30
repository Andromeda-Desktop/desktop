#include "pipewire/pipewire_service.h"
#include "tests/test_check.h"

#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Run through private_pipewire.sh: reading aloud lowers what other programs play and gives it back, seen through
// PipeWire's own tools.
namespace {

  constexpr float kLowered = 0.027F;

  struct Player {
    pid_t pid = -1;
    Player(const char* name, const char* binary) {
      const std::string properties = std::string("{ node.name = \"") + name + "\", application.name = \"" + name
          + "\", application.process.binary = \"" + binary + "\" }";
      std::vector<std::string> args{"pw-cat", "--playback", "--raw",        "--format", "s16",
                                    "--rate", "48000",      "--channels",   "2",        "--properties",
                                    properties, "/dev/zero"};
      std::vector<char*> argv;
      for (std::string& arg : args) {
        argv.push_back(arg.data());
      }
      argv.push_back(nullptr);
      TEST_CHECK(posix_spawnp(&pid, "pw-cat", nullptr, nullptr, argv.data(), environ) == 0);
    }
    ~Player() {
      kill(pid, SIGTERM);
      waitpid(pid, nullptr, 0);
    }
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;
  };

  std::string output(const std::string& command) {
    FILE* pipe = popen(command.c_str(), "r");
    TEST_CHECK(pipe != nullptr);
    std::string text;
    std::array<char, 512> chunk{};
    while (std::fgets(chunk.data(), chunk.size(), pipe) != nullptr) {
      text += chunk.data();
    }
    pclose(pipe);
    return text;
  }

  // The first value of a volume array of a node's Props, as pw-dump prints it.
  std::optional<float> gain(std::uint32_t id, std::string_view key) {
    // pw-dump also prints the object whose serial is this number.
    std::string dump = output("pw-dump " + std::to_string(id));
    constexpr std::string_view kObject = "\n  {\n    \"id\": ";
    const std::size_t start = dump.find(std::string(kObject) + std::to_string(id) + ",");
    if (start == std::string::npos) {
      return std::nullopt;
    }
    dump = dump.substr(start, dump.find(kObject, start + 1) - start);
    const std::size_t at = dump.find("\"" + std::string(key) + "\": [");
    if (at == std::string::npos) {
      return std::nullopt;
    }
    return std::strtof(dump.c_str() + dump.find('[', at) + 1, nullptr);
  }

  bool near(std::optional<float> value, float expected) {
    return value.has_value() && std::abs(*value - expected) < expected * 0.05F;
  }

  template <typename Ready> bool pumpUntil(PipeWireService* service, Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      if (service != nullptr) {
        pollfd fd{.fd = service->fd(), .events = POLLIN, .revents = 0};
        poll(&fd, 1, 20);
        service->dispatch();
      }
      if (ready()) {
        return true;
      }
    }
    return false;
  }

  std::uint32_t streamId(const PipeWireService& service, std::string_view name) {
    for (const AudioNode& node : service.state().programOutputs) {
      if (node.name == name) {
        return node.id;
      }
    }
    return 0;
  }

} // namespace

int main() {
  auto service = std::make_unique<PipeWireService>();
  Player music("music", "music");
  Player voice("voice", "andromeda-speech");
  TEST_CHECK(pumpUntil(service.get(), [&] {
    return streamId(*service, "music") != 0 && streamId(*service, "voice") != 0;
  }));
  const std::uint32_t musicId = streamId(*service, "music");
  const std::uint32_t voiceId = streamId(*service, "voice");
  // A new stream has no soft volumes until it plays.
  TEST_CHECK(pumpUntil(service.get(), [&] { return near(gain(voiceId, "softVolumes"), 1.0F); }));

  service->setProgramDuck(true);
  TEST_CHECK(pumpUntil(service.get(), [&] { return near(gain(musicId, "softVolumes"), kLowered); }));
  TEST_CHECK(near(gain(musicId, "channelVolumes"), 1.0F));
  TEST_CHECK(near(gain(voiceId, "softVolumes"), 1.0F));

  // A stream that starts while reading is lowered too.
  Player late("late", "late");
  TEST_CHECK(pumpUntil(service.get(), [&] {
    const std::uint32_t id = streamId(*service, "late");
    return id != 0 && near(gain(id, "softVolumes"), kLowered);
  }));

  // A new volume lifts the soft volume; it is lowered again from the new one.
  service->setProgramOutputVolume(musicId, 0.5F);
  TEST_CHECK(pumpUntil(service.get(), [&] { return near(gain(musicId, "softVolumes"), 0.125F * kLowered); }));
  TEST_CHECK(near(gain(musicId, "channelVolumes"), 0.125F));

  service->setProgramDuck(false);
  TEST_CHECK(pumpUntil(service.get(), [&] { return near(gain(musicId, "softVolumes"), 0.125F); }));

  // A shell that goes while reading gives the volume back.
  service->setProgramDuck(true);
  TEST_CHECK(pumpUntil(service.get(), [&] { return near(gain(musicId, "softVolumes"), 0.125F * kLowered); }));
  service.reset();
  TEST_CHECK(pumpUntil(nullptr, [&] { return near(gain(musicId, "softVolumes"), 0.125F); }));

  // A shell that died while reading left the stream lowered; the next one gives it back as it sees it.
  const std::string lowered = std::to_string(0.125F * kLowered);
  output("pw-cli set-param " + std::to_string(musicId) + " Props '{ \"softVolumes\": [ " + lowered + ", " + lowered
         + " ] }'");
  TEST_CHECK(pumpUntil(nullptr, [&] { return near(gain(musicId, "softVolumes"), 0.125F * kLowered); }));
  PipeWireService next;
  TEST_CHECK(pumpUntil(&next, [&] { return near(gain(musicId, "softVolumes"), 0.125F); }));
  TEST_CHECK(near(gain(musicId, "channelVolumes"), 0.125F));
  return 0;
}
