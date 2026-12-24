#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

class ConfigService;
class IpcService;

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
};

// Custom OSD as requested by plugins and the osd-show IPC command. No progress hides the bar;
// a given progress is clamped to [0, 1].
[[nodiscard]] OsdContent
customOsdContent(std::string icon, std::string value, std::optional<double> progress, bool inactive);

// Decides whether an OSD shows; the center island draws it.
class OsdOverlay {
public:
  void initialize(ConfigService* config);
  void registerIpc(IpcService& ipc);
  void onConfigReload();

  void setIsland(std::function<void(const OsdContent&)> show, std::function<bool()> visible);
  void show(const OsdContent& content);
  [[nodiscard]] bool isEnabled() const noexcept;

  // Callers use this to correct already-visible content in place without popping up a fresh OSD.
  [[nodiscard]] bool isVisible() const;

private:
  ConfigService* m_config = nullptr;
  std::function<void(const OsdContent&)> m_islandShow;
  std::function<bool()> m_islandVisible;
  std::optional<bool> m_runtimeEnabledOverride;
  bool m_lastConfiguredEnabled = true;
};
