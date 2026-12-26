#pragma once

#include <cstdint>
#include <functional>
#include <memory>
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

  // `show` returns whether the island takes the OSD.
  void setIsland(std::function<bool(const OsdContent&)> show, std::function<bool()> visible);
  void show(const OsdContent& content);
  // Runs the undo of the OSD on screen, once. False when none shows.
  bool pressUndo();
  [[nodiscard]] bool isEnabled() const noexcept;

  // Callers use this to correct already-visible content in place without popping up a fresh OSD.
  [[nodiscard]] bool isVisible() const;

private:
  ConfigService* m_config = nullptr;
  std::function<bool(const OsdContent&)> m_islandShow;
  std::function<bool()> m_islandVisible;
  std::function<void()> m_undo;
  std::optional<bool> m_runtimeEnabledOverride;
  bool m_lastConfiguredEnabled = true;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
