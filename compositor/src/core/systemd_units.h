#pragma once

#include "core/loop_bus.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct sd_bus;
struct sd_bus_message;
struct wl_event_loop;
struct wl_event_source;

namespace andromeda {

  // The compositor's one client of the systemd user manager. Calls are asynchronous on the compositor's event loop,
  // so the compositor never waits on systemd. Without sd-bus or a user bus every call is a no-op.
  class SystemdUnits {
  public:
    // Runtime unit properties; an unset field is left as it is.
    struct Properties {
      std::optional<std::uint64_t> cpuWeight;
      std::optional<std::uint64_t> ioWeight;
      std::optional<std::vector<int>> allowedCpus; // empty = every CPU
      std::optional<std::uint64_t> memoryLow;      // bytes
      std::optional<std::uint64_t> memoryMin;      // bytes
    };
    // Extra properties of a new scope; an empty field is not sent.
    struct ScopeOptions {
      std::string description;
      std::vector<std::string> partOf;
      std::vector<std::string> after;
      std::optional<std::uint64_t> cpuWeight;
    };

    explicit SystemdUnits(wl_event_loop* loop);
    virtual ~SystemdUnits();
    SystemdUnits(const SystemdUnits&) = delete;
    SystemdUnits& operator=(const SystemdUnits&) = delete;

    [[nodiscard]] bool active() const { return m_bus.get() != nullptr; }
    virtual void setProperties(const std::string& unit, const Properties& properties);
    // Runs each time the lost bus opened again. Units keep what systemd was told before the loss; a call made in
    // between was not sent.
    void onReopen(std::function<void()> reopened);
    // `done` gets true once systemd reports the unit frozen or thawed, and false when the call failed or the bus went
    // before the answer. Returns false when the call was not sent; `done` then never runs.
    virtual bool setFrozen(const std::string& unit, bool frozen, std::function<void(bool ok)> done = {});
    // Moves `pid` into a new transient scope `unit` under app.slice. `done` gets true once systemd started it, and
    // false when it failed or the bus went before the answer.
    // Returns false when the call was not sent; `done` then never runs.
    virtual bool startScope(
        const std::string& unit, int pid, std::function<void(bool ok)> done, const ScopeOptions& options = {}
    );
    // Asks every process of the unit to end; systemd refuses it for a frozen one. A unit that is gone is no failure.
    virtual void stopUnit(const std::string& unit);
    // Kills every process of the unit, a frozen one without letting it run again. A unit that is gone is no failure.
    virtual void killUnit(const std::string& unit);
    // Calls `found` once for each loaded unit whose name matches one of the patterns.
    void listUnits(const std::vector<std::string>& patterns, std::function<void(const std::string&)> found);

  private:
    bus::Client m_bus;
  };

} // namespace andromeda
