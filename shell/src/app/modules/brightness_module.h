#pragma once

#include "app/service_host.h"
#include "core/timer_manager.h"
#include "system/ambient_brightness.h"
#include "system/dimmed_levels.h"
#include "system/idle_dim.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

class AmbientLightService;
class BrightnessService;
class CompositorPlatform;
class ConfigService;
class DirectoryWatcher;
class LocationService;
class SystemBus;

// The displays' brightness: the service, the day and night schedule, the ambient light, the low-power step and the idle
// dim. The service is null when it fails to start; the ambient light still follows for night light then.
class BrightnessModule final : public ServiceModule {
public:
  struct Hooks {
    // After a change of the service, once the levels the module owes are settled.
    std::function<void(BrightnessService&)> changed;
    // After a reload.
    std::function<void()> reloaded;
    // The brightness OSD stays quiet for changes the shell makes itself.
    std::function<void(std::chrono::milliseconds)> suppressOsd;
    std::function<void(int kelvin)> ambientKelvin;
    // Whether a rule holds the display.brightness_step knob down; nullopt without the system health service.
    std::function<std::optional<bool>()> stepHeld;
  };

  // One source (the idle manager's Dim action, or presence finding nobody at the screen) takes or releases its hold;
  // the displays move to the deeper of the two holds.
  enum class IdleDimSource : std::uint8_t { Idle, Presence };

  BrightnessModule(
      SystemBus* systemBus, CompositorPlatform& platform, DirectoryWatcher& dirs, ConfigService& config,
      const LocationService& location, Hooks hooks
  );
  ~BrightnessModule() override;

  [[nodiscard]] std::string_view name() const override { return "brightness"; }
  [[nodiscard]] std::vector<std::string_view> needs() const override { return {"night-light"}; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void stop() override;
  void reload(const Config& config) override;

  [[nodiscard]] BrightnessService* service() const noexcept { return m_service.get(); }

  void syncAmbientLight();
  void syncAmbientPause();
  void applySchedule();
  void applyStep();
  void applyIdleDim(IdleDimSource source, bool dim);
  void giveBackLevelsAtExit();

private:
  // The idle "dim" action: per display the brightness before the dim and the dimmed level.
  struct IdleDim {
    float from = 0.0F;
    float to = 0.0F;
  };

  void applyAmbientLight(double lux);
  // Where the low-power step leaves a display that was at `from`.
  [[nodiscard]] float lowPowerLevel(float from) const;
  // Everything the displays are owed, the dims held now included; saved for a shell that starts after a crash.
  [[nodiscard]] DimmedLevels dimmedLevels() const;
  void saveDimmedLevels(const DimmedLevels& levels);
  void giveBackOwedLevels();
  [[nodiscard]] bool idleDimHeld() const noexcept { return m_idleDimLevel != idle_dim::Level::None; }

  SystemBus* m_systemBus;
  CompositorPlatform& m_platform;
  DirectoryWatcher& m_dirs;
  ConfigService& m_config;
  const LocationService& m_location;
  Hooks m_hooks;
  std::unique_ptr<BrightnessService> m_service;
  // display.brightness_step: the brightness each display had before a rule dimmed it one step.
  std::map<std::string, float> m_dimmedFrom;
  // The displays the held step has handled (dimmed or skipped); nullopt while the step does not hold.
  std::optional<std::set<std::string>> m_step;
  // Automatic brightness: the sensor client, the learned curve, the level it last left on each built-in panel
  // (before the low-power step) and the lux of that level. A level that differs later is the user's choice.
  std::unique_ptr<AmbientLightService> m_ambientLight;
  AmbientBrightnessModel m_ambientModel;
  std::map<std::string, float> m_ambientSet;
  double m_ambientLux = -1.0;
  Timer m_scheduleTimer;
  std::map<std::string, IdleDim> m_idleDimmed;
  // Who holds the idle dim and how far. It holds even when no display was above the floor (m_idleDimmed empty).
  idle_dim::Sources m_idleDimSources;
  idle_dim::Level m_idleDimLevel = idle_dim::Level::None;
  // Owed to displays that were gone when their dim ended, or left by the shell before this one.
  DimmedLevels m_owedLevels;
  std::string m_savedDimmedLevels;
};
