#pragma once

#include <cstdint>
#include <functional>
#include <string>

enum class OsdKind : std::uint8_t {
  Volume,
  Microphone,
  Brightness,
  Wifi,
  Bluetooth,
  PowerProfile,
  Caffeine,
  NightLight,
  Dnd,
  LockKeys,
  KeyboardLayout,
  Media,
  MediaVolume,
  Privacy,
  KeyboardBacklight,
  RotationLock,
  Accessibility,
  Custom
};

struct OsdContent {
  OsdKind kind = OsdKind::Volume;
  std::string icon;
  std::string value;
  float progress = 0.0F;
  bool showProgress = true;
  bool overLimit = false;
  bool inactive = false;
  // With an undo the OSD has an Undo button and stays component.toast.undo_timeout_ms, longer while the pointer is on it.
  std::function<void()> undo = {};
};
