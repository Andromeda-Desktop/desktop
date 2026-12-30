// An alert (a timer that ended) finds its sound with the shell's sounds turned off; nothing plays here, there is no server.
#include "pipewire/sound_player.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <pipewire/pipewire.h>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {
  // A tenth of a second of silence, 8 bit mono at 8 kHz.
  void writeWav(const std::filesystem::path& path) {
    constexpr std::uint32_t kSamples = 800;
    std::ofstream out(path, std::ios::binary);
    const auto number = [&out](std::uint32_t value, int bytes) {
      for (int i = 0; i < bytes; ++i) {
        out.put(static_cast<char>((value >> (8 * i)) & 0xFFU));
      }
    };
    out << "RIFF";
    number(36 + kSamples, 4);
    out << "WAVEfmt ";
    number(16, 4);
    number(1, 2);
    number(1, 2);
    number(8000, 4);
    number(8000, 4);
    number(1, 2);
    number(8, 2);
    out << "data";
    number(kSamples, 4);
    out << std::string(kSamples, '\x80');
  }
} // namespace

TEST_MAIN(sound_alert) {
  const auto root = std::filesystem::temp_directory_path() / std::format("andromeda-sound-alert-{}", ::getpid());
  const auto theme = root / "sounds" / "freedesktop";
  std::filesystem::create_directories(theme / "stereo");
  std::ofstream(theme / "index.theme") << "[Sound Theme]\nName=Test\nDirectories=stereo\n\n[stereo]\nOutputProfile=stereo\n";
  writeWav(theme / "stereo" / (std::string(SoundPlayer::kEventAlarm) + ".wav"));
  ::setenv("XDG_DATA_HOME", root.c_str(), 1);
  ::setenv("XDG_DATA_DIRS", root.c_str(), 1);
  ::setenv("XDG_RUNTIME_DIR", root.c_str(), 1); // no PipeWire server there
  pw_init(nullptr, nullptr);
  {
    SoundPlayer player;
    player.setTheme("freedesktop");
    const std::string alarm(SoundPlayer::kEventAlarm);
    TEST_CHECK(player.playAlert(alarm));
    player.setShellSoundsEnabled(false);
    TEST_CHECK(player.playAlert(alarm));
    TEST_CHECK(!player.playAlert("phone-incoming-call"));
  }
  pw_deinit();
  std::filesystem::remove_all(root);
  return 0;
}
