#include "system/activity_monitor.h"

#include "dbus/andromeda/session_activity_watch.h"
#include "dbus/session_bus.h"
#include "system/cgroup_stats.h"

#include <chrono>
#include <cstdlib>
#include <map>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>

namespace {

  constexpr auto kSampleInterval = std::chrono::seconds(1);
  constexpr auto kLease = std::chrono::seconds(10);

  const char* sliceName(UnitSlice slice) {
    switch (slice) {
    case UnitSlice::App:
      return "app";
    case UnitSlice::Background:
      return "background";
    case UnitSlice::Session:
      return "session";
    case UnitSlice::Other:
      break;
    }
    return "other";
  }

} // namespace

ActivityMonitor::ActivityMonitor(SessionBus& bus, WindowPids windowPids, std::string cgroupRoot, ChangeCallback onChange)
    : m_windowPids(std::move(windowPids)), m_onChange(std::move(onChange)),
      m_userUnits(bus.connection(), SystemdUnitsService::Manager::User, [this]() {
        m_activity.setUnits(m_userUnits.units());
        if (!m_onceWaiters.empty()) {
          // The cgroup reads run on the SharedWorker; the waiters run once they land.
          windowsChanged();
          m_activity.sampleAsync(std::chrono::steady_clock::now(), [this]() {
            for (auto waiters = std::exchange(m_onceWaiters, {}); auto& done : waiters) {
              done();
            }
          });
        }
        if (m_onChange) {
          m_onChange();
        }
      }),
      m_activity(std::move(cgroupRoot)),
      m_compositorApps(sdbus::createProxy(bus.connection(), sdbus::ServiceName{compositorBusName()},
                                          sdbus::ObjectPath{"/org/andromeda/Compositor1/Apps"})) {}

ActivityMonitor::~ActivityMonitor() = default;

void ActivityMonitor::retain() {
  ++m_refs;
  updateSampling();
}

void ActivityMonitor::release() {
  if (m_refs > 0) {
    --m_refs;
  }
  updateSampling();
}

void ActivityMonitor::touch() {
  m_leased = true;
  m_leaseTimer.start(std::chrono::duration_cast<std::chrono::milliseconds>(kLease), [this]() {
    m_leased = false;
    updateSampling();
  });
  updateSampling();
}

void ActivityMonitor::sampleOnce(std::function<void()> done) {
  m_onceWaiters.push_back(std::move(done));
  if (m_onceWaiters.size() == 1) {
    m_userUnits.refresh();
  }
}

void ActivityMonitor::updateSampling() {
  const bool want = m_refs > 0 || m_leased;
  if (want == m_sampling) {
    return;
  }
  m_sampling = want;
  m_userUnits.setLive(want);
  if (!want) {
    m_sampleTimer.stop();
    return;
  }
  m_activity.forgetRates();
  m_userUnits.refresh();
  sampleNow();
  m_sampleTimer.startRepeating(std::chrono::duration_cast<std::chrono::milliseconds>(kSampleInterval), [this]() { sampleNow(); });
}

void ActivityMonitor::requestTiers() {
  using Row = sdbus::Struct<std::string, bool, bool, std::string, bool, double, std::uint64_t>;
  // Another compositor has no such name: the call fails and the rows keep no tier.
  m_compositorApps->callMethodAsync("List").onInterface("org.andromeda.Compositor1.Apps").uponReplyInvoke(
      [this](std::optional<sdbus::Error> error, std::vector<Row> rows) {
        std::map<std::string, std::string> tiers;
        if (!error.has_value()) {
          for (const auto& row : rows) {
            tiers.emplace(row.get<0>(), row.get<3>());
          }
          // The compositor dropped the holds of units that ended.
          if (std::erase_if(m_efficiency, [&tiers](const auto& entry) {
                return entry.second.state == Efficiency::On && !tiers.contains(entry.first);
              }) > 0) {
            ++m_efficiencyVersion;
          }
        }
        if (m_activity.setUnitTiers(std::move(tiers)) && m_onChange) {
          m_onChange();
        }
      });
}

ActivityMonitor::Efficiency ActivityMonitor::efficiency(const std::string& unit) const {
  const auto it = m_efficiency.find(unit);
  return it != m_efficiency.end() ? it->second.state : Efficiency::Off;
}

bool ActivityMonitor::efficiencyWanted(const std::string& unit) const {
  const auto it = m_efficiency.find(unit);
  return it != m_efficiency.end() && it->second.wanted;
}

void ActivityMonitor::setEfficiency(const std::string& unit, bool on, std::function<void(std::string error)> done) {
  const Efficiency from = efficiency(unit);
  if (!on && from == Efficiency::Off) {
    return;
  }
  EfficiencyHold& hold = m_efficiency[unit];
  hold.wanted = on;
  hold.done = std::move(done);
  ++m_efficiencyVersion;
  if (from == Efficiency::Off) {
    requestHold(unit);
  } else if (from == Efficiency::On && !on) {
    releaseHold(unit);
  }
}

void ActivityMonitor::requestHold(const std::string& unit) {
  m_efficiency[unit].state = Efficiency::Requesting;
  ++m_efficiencyVersion;
  m_compositorApps->callMethodAsync("HoldTier")
      .onInterface("org.andromeda.Compositor1.Apps")
      .withArguments(unit, std::string("T3"), std::string("Efficiency Mode"))
      .uponReplyInvoke([this, unit](std::optional<sdbus::Error> error, const std::string& id) {
        EfficiencyHold& hold = m_efficiency[unit];
        ++m_efficiencyVersion;
        if (error.has_value()) {
          // Turned off again meanwhile: nothing the user still asks for failed.
          const std::string message = hold.wanted ? error->getMessage() : std::string();
          const auto done = std::move(hold.done);
          m_efficiency.erase(unit);
          done(message);
          return;
        }
        hold.state = Efficiency::On;
        hold.holdId = id;
        if (!hold.wanted) {
          releaseHold(unit);
          return;
        }
        const auto done = std::move(hold.done);
        done({});
      });
}

void ActivityMonitor::releaseHold(const std::string& unit) {
  EfficiencyHold& hold = m_efficiency[unit];
  hold.state = Efficiency::Releasing;
  ++m_efficiencyVersion;
  m_compositorApps->callMethodAsync("Release")
      .onInterface("org.andromeda.Compositor1.Apps")
      .withArguments(hold.holdId)
      .uponReplyInvoke([this, unit](std::optional<sdbus::Error> error) {
        EfficiencyHold& held = m_efficiency[unit];
        ++m_efficiencyVersion;
        // NoHold: the compositor ended the hold already. Any other error leaves the hold in place.
        if (error.has_value() && !error->getName().ends_with(".NoHold")) {
          const std::string message = held.wanted ? std::string() : error->getMessage();
          held.state = Efficiency::On;
          held.wanted = true;
          const auto done = std::move(held.done);
          done(message);
          return;
        }
        if (held.wanted) {
          requestHold(unit);
          return;
        }
        const auto done = std::move(held.done);
        m_efficiency.erase(unit);
        done({});
      });
}

void ActivityMonitor::sampleNow() {
  requestTiers();
  windowsChanged();
  m_activity.sampleAsync(std::chrono::steady_clock::now(), [this]() {
    if (m_onChange) {
      m_onChange();
    }
  });
}

void ActivityMonitor::windowsChanged() {
  std::map<std::string, std::string> byUnit;
  std::set<std::string> notResponding;
  for (const auto& window : m_windowPids()) {
    if (window.pid <= 0) {
      continue;
    }
    if (std::string unit = unitForPid(window.pid); !unit.empty()) {
      if (window.notResponding) {
        notResponding.insert(unit);
      }
      byUnit.try_emplace(std::move(unit), window.appId);
    }
  }
  m_activity.setWindowUnits(std::move(byUnit), std::move(notResponding));
}

std::string ActivityMonitor::dumpJson() const {
  nlohmann::json rows = nlohmann::json::array();
  for (const auto& row : m_activity.rows()) {
    rows.push_back({
        {"key", row.key},
        {"app_id", row.appId},
        {"units", row.units},
        {"has_window", row.hasWindow},
        {"not_responding", row.notResponding},
        {"system", row.systemManager},
        {"slice", sliceName(row.slice)},
        {"started_usec", row.startedUsec},
        {"cpu_percent", row.cpuPercent},
        {"memory_bytes", row.memoryBytes},
        {"swap_bytes", row.swapBytes},
        {"io_read_bps", row.ioReadBytesPerSec},
        {"io_write_bps", row.ioWriteBytesPerSec},
        {"memory_pressure", row.memoryPressure},
        {"tier", std::string(qosTierName(row.qosTier))},
    });
  }
  return nlohmann::json{{"available", m_userUnits.available()}, {"sampling", m_sampling}, {"rows", rows}}.dump();
}
