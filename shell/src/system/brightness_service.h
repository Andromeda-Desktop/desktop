#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

class IpcService;
class SystemBus;
class CompositorPlatform;
class DirectoryWatcher;
struct BrightnessConfig;
struct wl_output;

struct BrightnessDisplay {
  std::string id;           // stable display id (usually connector name)
  std::string label;        // human-readable (connector name or description)
  float brightness = 0;     // 0.0–1.0 normalized
  bool controllable = true; // false when listed for display info only
  std::int32_t physicalWidth = 0;
  std::int32_t physicalHeight = 0;
  std::int32_t logicalWidth = 0;
  std::int32_t logicalHeight = 0;
  std::int32_t scale = 1;

  bool operator==(const BrightnessDisplay&) const = default;
};

class BrightnessService {
public:
  using ChangeCallback = std::function<void()>;
  enum class BatchChangePhase {
    Begin,
    End,
  };

  BrightnessService(SystemBus* bus, CompositorPlatform& platform, const BrightnessConfig& config,
                    DirectoryWatcher& dirs);
  ~BrightnessService();

  BrightnessService(const BrightnessService&) = delete;
  BrightnessService& operator=(const BrightnessService&) = delete;

  [[nodiscard]] const std::vector<BrightnessDisplay>& displays() const noexcept;
  [[nodiscard]] const BrightnessDisplay* findDisplay(const std::string& id) const;
  [[nodiscard]] const BrightnessDisplay* findByOutput(wl_output* output) const;
  [[nodiscard]] bool available() const noexcept;
  // Day and night levels of the brightness schedule: the display's [brightness.monitor] values, else the global ones.
  [[nodiscard]] std::pair<float, float> scheduledLevels(const std::string& displayId) const;

  void setAllBrightness(float value);
  void setBrightness(const std::string& displayId, float value);
  // Moves a backlight to value over duration in perceptually even steps; a DDC display jumps. A later set or fade
  // on the display replaces it.
  void fadeBrightness(const std::string& displayId, float value, std::chrono::milliseconds duration);
  // For a shell that is about to end: sets a backlight and waits for the answer. False when it was not set, which goes
  // for every DDC display, whose write takes seconds.
  [[nodiscard]] bool setBacklightNow(const std::string& displayId, float value);
  [[nodiscard]] bool fading(const std::string& displayId) const;
  // The level the display has once its fade ends; its level now without one.
  [[nodiscard]] float settledBrightness(const BrightnessDisplay& display) const;
  void requestDdcRefresh();
  void requestDdcRescan();
  void reload(const BrightnessConfig& config);
  void onOutputsChanged();
  void registerIpc(IpcService& ipc, const std::function<void(BatchChangePhase)>& onBatchChange = {});

  void setChangeCallback(ChangeCallback callback);

  // Poll integration — inotify fd for external brightness changes.

private:
  struct Impl;
  Impl* m_impl;
};
