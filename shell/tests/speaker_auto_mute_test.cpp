#include "pipewire/speaker_auto_mute.h"
#include "tests/test_check.h"

#include <sound/asound.h>
#include <sys/ioctl.h>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {
  struct Mixer {
    bool jack = true;
    bool headphones = false;
    bool speaker = true;
    unsigned modes = 2;
    unsigned mode = 1;
    int writes = 0;
    int opens = 0;
    bool readable = true;
  } mixer;
  constexpr int kFd = 100;
} // namespace

extern "C" int __real_open(const char* path, int flags, ...);
extern "C" int __real_close(int fd);

// Exercise the real ALSA requests without requiring a sound card or modifying the host mixer.
extern "C" int __wrap_open(const char* path, int flags, ...) {
  if (!std::string_view(path).starts_with("/dev/snd/")) {
    return __real_open(path, flags, 0600); // the marker of a held card
  }
  TEST_CHECK(std::string_view(path) == "/dev/snd/controlC3");
  if (!mixer.readable) {
    errno = EACCES;
    return -1;
  }
  ++mixer.opens;
  return kFd;
}
extern "C" int __wrap_open64(const char* path, int flags, ...) { return __wrap_open(path, flags); }
extern "C" int __wrap_close(int fd) {
  if (fd != kFd) {
    return __real_close(fd);
  }
  --mixer.opens;
  return 0;
}

extern "C" int __wrap_ioctl(int fd, unsigned long request, void* arg) {
  TEST_CHECK(fd == kFd);
  const auto& id = request == SNDRV_CTL_IOCTL_ELEM_INFO ? static_cast<snd_ctl_elem_info*>(arg)->id
                                                       : static_cast<snd_ctl_elem_value*>(arg)->id;
  const std::string_view name(reinterpret_cast<const char*>(id.name));
  const bool mode = name == "Auto-Mute Mode";
  if (!mode && name != "Headphone Mic Jack" && name != "Headphone Playback Switch" && name != "Speaker Playback Switch") {
    return -1;
  }
  if (request == SNDRV_CTL_IOCTL_ELEM_INFO) {
    auto& info = *static_cast<snd_ctl_elem_info*>(arg);
    info.count = 1;
    info.type = mode ? SNDRV_CTL_ELEM_TYPE_ENUMERATED : SNDRV_CTL_ELEM_TYPE_BOOLEAN;
    if (mode) {
      info.value.enumerated.items = mixer.modes;
      std::strcpy(info.value.enumerated.name, info.value.enumerated.item ? "Enabled" : "Disabled");
    }
    return 0;
  }
  auto& value = static_cast<snd_ctl_elem_value*>(arg)->value;
  if (request == SNDRV_CTL_IOCTL_ELEM_WRITE) {
    TEST_CHECK(mode);
    mixer.mode = value.enumerated.item[0];
    ++mixer.writes;
  } else if (mode) {
    value.enumerated.item[0] = mixer.mode;
  } else {
    value.integer.value[0] = name == "Headphone Mic Jack" ? mixer.jack
                           : name == "Speaker Playback Switch" ? mixer.speaker : mixer.headphones;
  }
  return 0;
}

int main() {
  using namespace noctalia::pipewire;
  const auto runtime = std::filesystem::temp_directory_path() / ("speaker-auto-mute-" + std::to_string(getpid()));
  std::filesystem::create_directories(runtime);
  setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
  setenv("WAYLAND_DISPLAY", "wayland-test", 1);
  const auto marker = runtime / "andromeda" / "auto-mute-wayland-test-3";
  constexpr auto speaker = "HiFi: Speaker: sink";
  TEST_CHECK(isUcmSpeaker("Audio/Sink", true, "HDA:10ec0236", speaker));
  TEST_CHECK(!isUcmSpeaker("Audio/Source", true, "HDA:10ec0236", speaker));
  TEST_CHECK(!isUcmSpeaker("Audio/Sink", false, "HDA:10ec0236", speaker));
  TEST_CHECK(!isUcmSpeaker("Audio/Sink", true, "USB", speaker));
  TEST_CHECK(!isUcmSpeaker("Audio/Sink", true, "HDA:10ec0236", "HiFi: Headphones: sink"));

  {
    SpeakerAutoMute guard;
    guard.update(3);
    guard.update(3);
    TEST_CHECK(mixer.mode == 0 && mixer.writes == 1);
    TEST_CHECK(std::filesystem::exists(marker));
    guard.update(-1);
    TEST_CHECK(!std::filesystem::exists(marker));
    TEST_CHECK(mixer.mode == 1 && mixer.writes == 2 && mixer.opens == 0);
    guard.update(3);
  }
  TEST_CHECK(mixer.mode == 1 && mixer.writes == 4 && mixer.opens == 0);

  for (auto card : {Mixer{.jack = false}, Mixer{.headphones = true}, Mixer{.speaker = false},
                    Mixer{.modes = 3}, Mixer{.mode = 0}}) {
    mixer = card;
    SpeakerAutoMute guard;
    guard.update(3);
    guard.update(-1);
    TEST_CHECK(mixer.writes == 0 && mixer.opens == 0);
  }

  // Headphones go in while the speakers play.
  {
    mixer = Mixer{.jack = false};
    SpeakerAutoMute guard;
    guard.update(3);
    mixer.jack = true;
    guard.update(3);
    TEST_CHECK(mixer.mode == 0 && mixer.writes == 1 && mixer.opens == 1);
  }
  TEST_CHECK(mixer.mode == 1 && mixer.opens == 0);

  // The shell crashed while it held the card: the next one turns Auto-Mute on again, once.
  const auto crash = [&marker] {
    mixer = Mixer{};
    alignas(SpeakerAutoMute) std::byte lost[sizeof(SpeakerAutoMute)];
    (new (lost) SpeakerAutoMute)->update(3); // never destroyed, as in a crash
    TEST_CHECK(mixer.mode == 0 && std::filesystem::exists(marker));
    mixer.opens = 0;
  };
  crash();
  SpeakerAutoMute::recover();
  TEST_CHECK(mixer.mode == 1 && mixer.opens == 0 && !std::filesystem::exists(marker));
  mixer.mode = 0; // the user's own choice from here on
  SpeakerAutoMute::recover();
  TEST_CHECK(mixer.mode == 0);

  // Somebody else is at the screen, so the card cannot be opened: it follows when the speaker plays, and ends as usual.
  crash();
  mixer.readable = false;
  SpeakerAutoMute::recover();
  TEST_CHECK(mixer.mode == 0 && std::filesystem::exists(marker));
  mixer.readable = true;
  {
    SpeakerAutoMute guard;
    guard.update(3);
    TEST_CHECK(mixer.mode == 0 && std::filesystem::exists(marker));
  }
  TEST_CHECK(mixer.mode == 1 && mixer.opens == 0 && !std::filesystem::exists(marker));

  std::filesystem::remove_all(runtime);
}
