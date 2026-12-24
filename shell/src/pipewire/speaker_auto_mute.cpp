#include "pipewire/speaker_auto_mute.h"

#include <fcntl.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <algorithm>
#include <cstring>
#include <string>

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
    }
    m_card = runningSpeakerCard;
    if (m_card < 0) {
      return;
    }
    const auto path = "/dev/snd/controlC" + std::to_string(m_card);
    const int fd = open(path.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
      return;
    }
    if (jackConnected(fd) && switchIs(fd, control("Headphone Playback Switch"), false)
        && switchIs(fd, control("Speaker Playback Switch"), true) && changeAutoMute(fd, false)) {
      m_fd = fd;
    } else {
      close(fd);
    }
  }
} // namespace noctalia::pipewire
