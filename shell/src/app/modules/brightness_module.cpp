#include "app/modules/brightness_module.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/log.h"
#include "dbus/sensor/ambient_light_service.h"
#include "dbus/system_bus.h"
#include "protocols/async_file_writer.h"
#include "protocols/shell_socket.h"
#include "protocols/xdg_dirs.h"
#include "system/brightness_schedule.h"
#include "system/brightness_service.h"
#include "system/brightness_settings.h"
#include "system/day_night_schedule.h"
#include "system/location_service.h"
#include "system/night_light_settings.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

namespace {
  constexpr Logger kLog("app");

  constexpr auto kUndimFade = std::chrono::milliseconds(400);

  // Kept for the shell that starts after a crash, one file per session of this user.
  std::filesystem::path dimmedLevelsPath() {
    const std::string runtime = xdg::runtimeDir();
    const char* display = std::getenv("WAYLAND_DISPLAY");
    if (runtime.empty() || display == nullptr || display[0] == '\0') {
      return {};
    }
    return shell_runtime::path(runtime, "andromeda/dimmed-", display, "");
  }

  // False for a display that is unplugged, and for one whose control is not found yet.
  bool brightnessReachable(const BrightnessService& brightness, const std::string& id) {
    const BrightnessDisplay* display = brightness.findDisplay(id);
    return display != nullptr && display->controllable;
  }
} // namespace

BrightnessModule::BrightnessModule(
    SystemBus* systemBus, CompositorPlatform& platform, DirectoryWatcher& dirs, ConfigService& config,
    const LocationService& location, Hooks hooks
)
    : m_systemBus(systemBus), m_platform(platform), m_dirs(dirs), m_config(config), m_location(location),
      m_hooks(std::move(hooks)) {}

BrightnessModule::~BrightnessModule() = default;

// The schedule also reads the sunrise and sunset settings.
bool BrightnessModule::reads(const ConfigChangeSet& change) const {
  return m_service != nullptr && (change.changed<BrightnessConfig>() || change.changed<LocationConfig>());
}

void BrightnessModule::start(const Config& config) {
  try {
    m_service = std::make_unique<BrightnessService>(m_systemBus, m_platform, brightnessSettings(config), m_dirs);
    m_service->setChangeCallback([this] {
      giveBackOwedLevels();
      applyStep();
      m_hooks.changed(*m_service);
    });
  } catch (const std::exception& e) {
    kLog.warn("brightness service disabled: {}", e.what());
    m_service.reset();
  }
  if (std::ifstream file(dimmedLevelsPath()); file) {
    m_savedDimmedLevels.assign(std::istreambuf_iterator<char>(file), {});
    m_owedLevels.read(m_savedDimmedLevels);
    giveBackOwedLevels();
  }
  syncAmbientLight();
  applySchedule();
}

void BrightnessModule::stop() {
  m_scheduleTimer.stop();
  m_ambientLight.reset();
  m_service.reset();
}

void BrightnessModule::reload(const Config& config) {
  if (m_service == nullptr) {
    return;
  }
  m_service->reload(brightnessSettings(config));
  syncAmbientLight();
  applySchedule();
  m_hooks.reloaded();
}

// Low Power Mode dims each display one step (0.1, not below 0.1) and restores it when the hold ends, unless the user
// moved the brightness meanwhile. While the idle dim holds a display, the step changes the level it restores to.
void BrightnessModule::applyStep() {
  const std::optional<bool> held = m_hooks.stepHeld();
  if (!held.has_value() || m_service == nullptr) {
    return;
  }
  const bool dim = *held;
  if (!dim && !m_step.has_value()) {
    return;
  }
  if (dim && !m_step.has_value()) {
    m_step.emplace();
  }
  const std::vector<BrightnessDisplay> displays = m_service->displays();
  for (const auto& d : displays) {
    // A display that appears while the step holds is dimmed once too.
    if (dim && !m_step->insert(d.id).second) {
      continue;
    }
    const auto idle = m_idleDimmed.find(d.id);
    const float current = idle != m_idleDimmed.end() ? idle->second.from : m_service->settledBrightness(d);
    float target = current;
    if (dim) {
      if (!d.controllable || current <= DimmedLevels::kLowPowerStep) {
        continue;
      }
      m_dimmedFrom[d.id] = current;
      target = lowPowerLevel(current);
    } else {
      const auto it = m_dimmedFrom.find(d.id);
      if (it == m_dimmedFrom.end() || !DimmedLevels::untouched(current, lowPowerLevel(it->second))) {
        continue;
      }
      target = it->second;
    }
    if (idle != m_idleDimmed.end()) {
      idle->second.from = target;
    } else {
      m_hooks.suppressOsd(std::chrono::seconds(2));
      m_service->setBrightness(d.id, target);
    }
  }
  if (!dim) {
    for (const auto& [id, from] : m_dimmedFrom) {
      if (!brightnessReachable(*m_service, id)) {
        m_owedLevels.add(id, {.from = from, .to = lowPowerLevel(from)});
      }
    }
    m_dimmedFrom.clear();
    m_step.reset();
  }
  saveDimmedLevels(dimmedLevels());
}

float BrightnessModule::lowPowerLevel(float from) const {
  return DimmedLevels::lowPower(from, brightnessSettings(m_config.config()).minimumBrightness);
}

DimmedLevels BrightnessModule::dimmedLevels() const {
  DimmedLevels levels = m_owedLevels;
  for (const auto& [id, dim] : m_idleDimmed) {
    levels.add(id, {.from = dim.from, .to = dim.to});
  }
  for (const auto& [id, from] : m_dimmedFrom) {
    levels.add(id, {.from = from, .to = lowPowerLevel(from)});
  }
  return levels;
}

void BrightnessModule::saveDimmedLevels(const DimmedLevels& levels) {
  const std::filesystem::path path = dimmedLevelsPath();
  std::string text = levels.text();
  if (path.empty() || text == m_savedDimmedLevels) {
    return;
  }
  m_savedDimmedLevels = std::move(text);
  std::error_code ec;
  if (levels.empty()) {
    std::filesystem::remove(path, ec);
  } else if (!andromeda::writeFileReplacing(path, m_savedDimmedLevels)) {
    kLog.warn("cannot save the brightness of the dimmed displays");
  }
}

// A display that is not there now, or that a dim holds, waits.
void BrightnessModule::giveBackOwedLevels() {
  if (m_service == nullptr || m_owedLevels.empty() || idleDimHeld()) {
    return;
  }
  // A copy: a DDC display reports its new level while it is set, which comes back here.
  const std::vector<BrightnessDisplay> displays = m_service->displays();
  for (const auto& d : displays) {
    if (!d.controllable) {
      continue;
    }
    if (const auto level = m_owedLevels.take(d.id, m_service->settledBrightness(d)); level.has_value()) {
      m_hooks.suppressOsd(std::chrono::seconds(2));
      m_service->fadeBrightness(d.id, *level, kUndimFade);
    }
  }
  saveDimmedLevels(dimmedLevels());
}

// The login screen and the next session start from the user's own levels, not from dimmed ones. What cannot be given
// back now stays saved for the next shell.
void BrightnessModule::giveBackLevelsAtExit() {
  DimmedLevels levels = dimmedLevels();
  if (m_service == nullptr || levels.empty()) {
    return;
  }
  for (const auto& d : m_service->displays()) {
    if (!d.controllable) {
      continue;
    }
    const float left = m_service->settledBrightness(d);
    if (const auto level = levels.take(d.id, left);
        level.has_value() && !m_service->setBacklightNow(d.id, *level)) {
      levels.add(d.id, {.from = *level, .to = left});
    }
  }
  saveDimmedLevels(levels);
}

void BrightnessModule::syncAmbientLight() {
  if (!brightnessSettings(m_config.config()).automatic) {
    // The schedule or the user moves the panels now; automatic brightness must not learn from that when it is back.
    m_ambientSet.clear();
    m_ambientLux = -1.0;
  }
  const bool want = m_systemBus != nullptr
      && ((m_service != nullptr && brightnessSettings(m_config.config()).automatic)
          || nightLightSettings(m_config.config()).adaptive);
  if (want == (m_ambientLight != nullptr)) {
    return;
  }
  m_ambientSet.clear();
  m_ambientLux = -1.0;
  if (!want) {
    m_ambientLight.reset();
    m_hooks.ambientKelvin(0);
    return;
  }
  try {
    const auto onReading = [this](double lux, int kelvin) {
      if (brightnessSettings(m_config.config()).automatic) {
        applyAmbientLight(lux);
      }
      m_hooks.ambientKelvin(kelvin);
    };
    m_ambientLight =
        std::make_unique<AmbientLightService>(*m_systemBus, onReading, [this] { applySchedule(); });
    syncAmbientPause();
  } catch (const std::exception& e) {
    kLog.warn("automatic brightness disabled: {}", e.what());
  }
}

// While the idle dim holds, the levels stay; the low-power step stays 0.1 below the ambient level. The first reading
// after the dim comes while the display still fades back: the level it fades to counts, not the one on the way.
void BrightnessModule::applyAmbientLight(double lux) {
  if (m_service == nullptr || idleDimHeld()) {
    return;
  }
  const float floor = brightnessSettings(m_config.config()).minimumBrightness;
  const std::vector<BrightnessDisplay> displays = m_service->displays();
  for (const auto& d : displays) {
    if (!d.controllable || !ambientSetsBrightness(d.id, true, true)) {
      continue;
    }
    const bool stepped = m_dimmedFrom.contains(d.id);
    const float settled = m_service->settledBrightness(d);
    const float level = stepped ? settled + DimmedLevels::kLowPowerStep : settled;
    const auto set = m_ambientSet.find(d.id);
    if (set != m_ambientSet.end() && m_ambientLux >= 0.0 && std::abs(level - set->second) >= 0.02F) {
      m_ambientModel.learn(m_ambientLux, level);
    }
    const float target = std::max(floor, m_ambientModel.target(lux));
    if (std::abs(target - level) < 0.04F) {
      m_ambientSet[d.id] = level;
      continue;
    }
    m_ambientSet[d.id] = target;
    m_hooks.suppressOsd(std::chrono::seconds(3));
    if (stepped) {
      m_dimmedFrom[d.id] = target;
    }
    m_service->fadeBrightness(
        d.id, stepped ? lowPowerLevel(target) : target, std::chrono::milliseconds(2000)
    );
  }
  m_ambientLux = lux;
  saveDimmedLevels(dimmedLevels());
}

// Built-in panels stay with the ambient light while it sets their brightness, and no level changes under the idle dim
// or low-power step.
void BrightnessModule::applySchedule() {
  const auto& config = m_config.config();
  const LocationConfig& location = locationSettings(config);
  const BrightnessConfig& brightness = brightnessSettings(config);
  const auto resolved = m_location.resolvedLocation();
  const std::optional<double> lat = resolved ? std::optional(resolved->latitude) : std::nullopt;
  const std::optional<double> lon = resolved ? std::optional(resolved->longitude) : std::nullopt;
  const bool usable = day_night_schedule::isManualMode(location) ? day_night_schedule::hasUsableCustomTimes(location)
                                                                 : lat && lon;
  if (m_service == nullptr || !brightness.scheduled || !usable) {
    m_scheduleTimer.stop();
    return;
  }
  const auto at = day_night_schedule::evaluate(location, lat, lon);
  auto delay = brightness_schedule::nextDelay(at, brightness.scheduledDay, brightness.scheduledNight);
  if (!idleDimHeld()) {
    const bool sensor = m_ambientLight != nullptr && !m_ambientLight->noSensor();
    const std::vector<BrightnessDisplay> displays = m_service->displays();
    for (const auto& d : displays) {
      if (!d.controllable || ambientSetsBrightness(d.id, sensor, brightness.automatic) || m_dimmedFrom.contains(d.id)) {
        continue;
      }
      const auto [day, night] = m_service->scheduledLevels(d.id);
      delay = std::min(delay, brightness_schedule::nextDelay(at, day, night));
      const float target = brightness_schedule::level(at, day, night);
      if (std::abs(target - m_service->settledBrightness(d)) > 0.005F) {
        m_hooks.suppressOsd(std::chrono::seconds(2));
        m_service->setBrightness(d.id, target);
      }
    }
  }
  m_scheduleTimer.start(delay, [this] { applySchedule(); });
}

// The idle "dim" behavior fades each display to half its brightness (presence finding nobody: to the floor, 0.05)
// and fades it back on input, unless the user moved the brightness meanwhile (a move ends the fade). Moving between
// half and the floor keeps each display's own level to come back to.
void BrightnessModule::applyIdleDim(IdleDimSource source, bool dim) {
  (source == IdleDimSource::Presence ? m_idleDimSources.presence : m_idleDimSources.idle) = dim;
  const idle_dim::Level next = m_idleDimSources.level();
  if (m_service == nullptr || next == m_idleDimLevel) {
    return;
  }
  const idle_dim::Level previous = std::exchange(m_idleDimLevel, next);
  constexpr auto kDimFade = std::chrono::milliseconds(1500);
  const float minimum = brightnessSettings(m_config.config()).minimumBrightness;
  m_hooks.suppressOsd(std::chrono::seconds(2));
  for (const auto& d : m_service->displays()) {
    if (previous == idle_dim::Level::None) {
      const float from = m_service->settledBrightness(d);
      if (d.controllable && from > idle_dim::kFloor) {
        const float to = idle_dim::target(next, from, minimum);
        m_idleDimmed[d.id] = {.from = from, .to = to};
        m_service->fadeBrightness(d.id, to, kDimFade);
      }
      continue;
    }
    const auto it = m_idleDimmed.find(d.id);
    // A display the user moved since the dim keeps the level they chose.
    if (it == m_idleDimmed.end()
        || !(m_service->fading(d.id) || std::abs(d.brightness - it->second.to) < 0.02F)) {
      continue;
    }
    it->second.to = idle_dim::target(next, it->second.from, minimum);
    const bool deeper = next == idle_dim::Level::Deep;
    m_service->fadeBrightness(d.id, it->second.to, deeper ? kDimFade : kUndimFade);
  }
  if (next == idle_dim::Level::None) {
    for (const auto& [id, dimmed] : m_idleDimmed) {
      if (!brightnessReachable(*m_service, id)) {
        m_owedLevels.add(id, {.from = dimmed.from, .to = dimmed.to});
      }
    }
    m_idleDimmed.clear();
    giveBackOwedLevels();
  }
  saveDimmedLevels(dimmedLevels());
  syncAmbientPause();
}

// applyAmbientLight ignores readings while dimmed, and nobody sees a screen that is off, so the sensor sleeps too.
void BrightnessModule::syncAmbientPause() {
  if (m_ambientLight != nullptr) {
    m_ambientLight->setPaused(idleDimHeld() || m_platform.allOutputsOff());
  }
}
