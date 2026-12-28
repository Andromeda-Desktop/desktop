#include "shell/osd/osd_ipc.h"

#include "cli/schema_msg.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "pipewire/pipewire_service.h"
#include "shell/osd/audio_osd.h"
#include "shell/osd/brightness_osd.h"
#include "shell/osd/keyboard_backlight_osd.h"

#include <format>
#include <string>
#include <string_view>

namespace {
  std::string invalid(std::string_view what) {
    return std::format(
        "error: invalid {} value (use percent like 65 or 65%, or normalized like 0.65)\n", what
    );
  }

  template <typename Osd>
  std::string showLevel(Osd& osd, std::string_view command, std::string_view what, const std::string& args) {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() != 1) {
      return std::format("error: {} requires <value>\n", command);
    }
    const auto value = noctalia::ipc::parseNormalizedOrPercent(parts[0]);
    if (!value.has_value()) {
      return invalid(what);
    }
    osd.showValue(*value);
    return "ok\n";
  }
} // namespace

void registerLevelOsdIpc(
    IpcService& ipc, AudioOsd& audio, BrightnessOsd& brightness, KeyboardBacklightOsd& keyboardBacklight,
    OsdIpcAudio sound
) {
  ipc.bind(noctalia::cli::msg::keyboardBacklightOsd, [&keyboardBacklight](const std::string& args) {
    return showLevel(keyboardBacklight, "keyboard-backlight-osd", "keyboard backlight", args);
  });
  ipc.bind(noctalia::cli::msg::brightnessOsd, [&brightness](const std::string& args) {
    return showLevel(brightness, "brightness-osd", "brightness", args);
  });
  ipc.bind(noctalia::cli::msg::volumeOsd, [&audio, sound](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() > 1) {
      return "error: volume-osd accepts at most one optional [value]\n";
    }
    const PipeWireService* const service = sound.service();
    const auto* sink = service != nullptr ? service->defaultSink() : nullptr;
    if (sink == nullptr && parts.empty()) {
      return "error: no default output\n";
    }
    float volume = sink != nullptr ? sink->volume : 0.0F;
    if (parts.size() == 1) {
      const auto value = noctalia::ipc::parseNormalizedOrPercent(parts[0], sound.maxVolume() * 100.0F);
      if (!value.has_value()) {
        return invalid("volume");
      }
      volume = *value;
    }
    audio.showOutputValue(volume, sink != nullptr && sink->muted);
    return "ok\n";
  });
  ipc.bind(noctalia::cli::msg::micVolumeOsd, [&audio, sound](const std::string& args) -> std::string {
    const auto parts = noctalia::ipc::splitWords(args);
    if (parts.size() > 1) {
      return "error: mic-volume-osd accepts at most one optional [value]\n";
    }
    const PipeWireService* const service = sound.service();
    if (service == nullptr) {
      return "error: audio unavailable\n";
    }
    const auto* source = service->defaultSource();
    if (source == nullptr) {
      return "error: no default input\n";
    }
    float volume = source->volume;
    if (parts.size() == 1) {
      const auto value = noctalia::ipc::parseNormalizedOrPercent(parts[0], sound.maxVolume() * 100.0F);
      if (!value.has_value()) {
        return invalid("mic volume");
      }
      volume = *value;
    }
    audio.showInputValue(volume, source->muted);
    return "ok\n";
  });
}
