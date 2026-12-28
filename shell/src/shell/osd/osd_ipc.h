#pragma once

#include <functional>

class AudioOsd;
class BrightnessOsd;
class IpcService;
class KeyboardBacklightOsd;
class PipeWireService;

struct OsdIpcAudio {
  std::function<PipeWireService*()> service;
  std::function<float()> maxVolume;
};

// `andromeda-shell msg *-osd <value>`: shows a level without changing it.
void registerLevelOsdIpc(
    IpcService& ipc, AudioOsd& audio, BrightnessOsd& brightness, KeyboardBacklightOsd& keyboardBacklight,
    OsdIpcAudio sound
);
