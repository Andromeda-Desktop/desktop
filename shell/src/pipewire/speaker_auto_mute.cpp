#include "pipewire/speaker_auto_mute.h"

#include "protocols/shell_socket.h"
#include "protocols/xdg_dirs.h"

#include <fcntl.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>

namespace {
  snd_ctl_elem_id control(const char* name, snd_ctl_elem_iface_t iface = SNDRV_CTL_ELEM_IFACE_MIXER) {
    snd_ctl_elem_id id{};
    id.iface = iface;
    std::strncpy(reinterpret_cast<char*>(id.name), name, sizeof(id.name) - 1);
    return id;
  }

  bool switchIs(int fd, snd_ctl_elem_id id, bool on) {
    snd_ctl_elem_info info{};
    info.id = id;
    snd_ctl_elem_value value{};
    value.id = id;
    return ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0 && info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN
        && info.count > 0 && info.count <= std::size(value.value.integer.value)
        && ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &value) == 0
        && std::all_of(value.value.integer.value, value.value.integer.value + info.count,
                       [on](long channel) { return channel == on; });
  }

  bool jackConnected(int fd) {
    for (const char* name : {"Headphone Jack", "Headphone Mic Jack", "Headset Jack"}) {
      if (switchIs(fd, control(name, SNDRV_CTL_ELEM_IFACE_CARD), true)) {
        return true;
      }
    }
    return false;
  }

  // Only handle the standard binary enum. Leave vendor-specific modes and existing overrides alone.
  bool changeAutoMute(int fd, bool enable) {
    snd_ctl_elem_value value{};
    value.id = control("Auto-Mute Mode");
    for (unsigned i = 0; i < 2; ++i) {
      snd_ctl_elem_info info{};
      info.id = value.id;
      info.value.enumerated.item = i;
      if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0 || info.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED
          || info.count != 1 || info.value.enumerated.items != 2
          || std::strcmp(info.value.enumerated.name, i == 0 ? "Disabled" : "Enabled") != 0) {
        return false;
      }
    }
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &value) < 0 || value.value.enumerated.item[0] != unsigned(!enable)) {
      return false;
    }
    value.value.enumerated.item[0] = enable;
    return ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &value) == 0;
  }

  int openCard(int card) {
    return open(("/dev/snd/controlC" + std::to_string(card)).c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK);
  }

  // An empty file per held card and session of this user.
  std::filesystem::path heldMarker(int card) {
    const std::string runtime = xdg::runtimeDir();
    const char* display = std::getenv("WAYLAND_DISPLAY");
    if (runtime.empty() || display == nullptr || display[0] == '\0') {
      return {};
    }
    return shell_runtime::path(runtime, "andromeda/auto-mute-", display, "-" + std::to_string(card));
  }

  void markHeld(int card) {
    const std::filesystem::path marker = heldMarker(card);
    if (marker.empty()) {
      return;
    }
    std::error_code ec;
    std::filesystem::create_directories(marker.parent_path(), ec);
    if (const int fd = open(marker.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600); fd >= 0) {
      close(fd);
    }
  }

  void forgetHeld(int card) {
    std::error_code ec;
    std::filesystem::remove(heldMarker(card), ec);
  }

  // Held by the shell before this one, and not turned on again yet.
  std::set<int>& leftHeld() {
    static std::set<int> cards;
    return cards;
  }
} // namespace

namespace noctalia::pipewire {
  SpeakerAutoMute::~SpeakerAutoMute() { update(-1); }

  void SpeakerAutoMute::update(int runningSpeakerCard) {
    // While the speaker plays and nothing is held, look again: headphones may have been plugged in since.
    if (m_card == runningSpeakerCard && (m_card < 0 || m_fd >= 0)) {
      return;
    }
    if (m_fd >= 0) {
      changeAutoMute(m_fd, true);
      close(m_fd);
      m_fd = -1;
      forgetHeld(m_card);
    }
    m_card = runningSpeakerCard;
    if (m_card < 0) {
      return;
    }
    const int fd = openCard(m_card);
    if (fd < 0) {
      return;
    }
    if (leftHeld().erase(m_card) > 0) {
      changeAutoMute(fd, true);
      forgetHeld(m_card);
    }
    if (jackConnected(fd) && switchIs(fd, control("Headphone Playback Switch"), false)
        && switchIs(fd, control("Speaker Playback Switch"), true) && changeAutoMute(fd, false)) {
      m_fd = fd;
      markHeld(m_card);
    } else {
      close(fd);
    }
  }

  void SpeakerAutoMute::recover() {
    for (int card = 0; card < 32; ++card) { // the kernel's limit without a module option
      std::error_code ec;
      if (const std::filesystem::path marker = heldMarker(card);
          marker.empty() || !std::filesystem::exists(marker, ec)) {
        continue;
      }
      if (const int fd = openCard(card); fd >= 0) {
        changeAutoMute(fd, true);
        close(fd);
      } else if (errno == EACCES || errno == EPERM) {
        leftHeld().insert(card);
        continue;
      }
      forgetHeld(card);
    }
  }
} // namespace noctalia::pipewire
