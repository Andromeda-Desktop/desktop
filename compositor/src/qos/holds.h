#pragma once

#include "qos/policy.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Tier and freeze holds that other processes (the andromeda-system session part) place on app units through
// org.andromeda.Compositor1.Apps (docs/system-health.md §5). Pure: no D-Bus, no clock.
namespace andromeda::qos {

  class Holds {
  public:
    struct Hold {
      std::string id;
      std::string owner; // bus name; the hold ends when it leaves the bus
      std::string unit;
      std::optional<Tier> tier; // nullopt: a freeze hold
      std::string reason;
    };

    // `known`: the unit is an app scope the controller owns. Returns the hold id, or nullopt for an unknown unit.
    std::optional<std::string> holdTier(const std::string& owner, const std::string& unit, Tier tier, std::string reason,
                                        bool known);
    std::optional<std::string> holdFreeze(const std::string& owner, const std::string& unit, std::string reason,
                                          bool known);
    // Only the owner may release its hold. Returns true when a hold ended.
    bool release(const std::string& id, const std::string& owner);
    // Returns true when the owner had holds.
    bool releaseOwner(const std::string& owner);
    // Ends every hold: the bus went, and every owner with it. Returns true when there were holds.
    bool releaseAll();
    // A unit that ended takes its holds with it.
    void forget(const std::string& unit);

    // The policy decision with the holds on `unit`: the most throttled tier wins and a freeze hold freezes. Holds do
    // not touch an exempt app (focused, audio, call, screen cast, idle inhibitor, never_throttle).
    [[nodiscard]] Decision apply(const std::string& unit, Decision policy, bool exempt) const;

    [[nodiscard]] bool empty() const { return m_holds.empty(); }
    [[nodiscard]] std::vector<Hold> list() const;

  private:
    std::optional<std::string> add(Hold hold, bool known);

    std::map<std::string, Hold> m_holds; // by id
    std::uint64_t m_next = 1;
  };

  // One app scope as the controller last evaluated it.
  struct AppState {
    std::string dir; // cgroup directory
    std::string appId; // of its first window; empty when it set none
    int windows = 0;   // mapped ones
    std::uint64_t windowlessSinceMs = 0; // CLOCK_MONOTONIC, while `windows` is 0
    bool visible = false;
    bool focused = false;
    bool exempt = false;
    Tier tier = Tier::Visible;
    bool frozen = false;
  };

  // App units that ended a short while ago, for a notice about an app that was closed: it is asked for once the unit is
  // gone. Bounded, the oldest leaves first.
  class EndedApps {
  public:
    void add(std::string unit, std::string appId);
    // The app id of an ended unit; nullopt for one it does not know.
    [[nodiscard]] std::optional<std::string> find(std::string_view unit) const;

  private:
    static constexpr std::size_t kMax = 64;
    std::deque<std::pair<std::string, std::string>> m_apps;
  };

  // Process-wide link between the controller and org.andromeda.Compositor1.Apps: the controller writes `apps` on each
  // evaluation and applies `holds`; the bus object places holds and calls `changed` so the controller evaluates.
  struct Registry {
    Holds holds;
    std::map<std::string, AppState> apps; // by unit
    EndedApps ended;
    // The process of the last focused window (layer-shell surfaces do not count); 0 before the first focus.
    int focusedPid = 0;
    // The process of each mapped toplevel, as of the last evaluation (every map and unmap schedules one).
    std::vector<int> windowPids;
    // display.fps_cap_hidden from SetHiddenFpsCap: frame callbacks per second for hidden content that still draws
    // (background_render windows); 0 = no cap. Ends when `fpsCapOwner` leaves the bus.
    unsigned hiddenFpsCap = 0;
    std::string fpsCapOwner;
    // display.refresh_cap_hz from SetRefreshCap: outputs with no configured mode pick their fastest mode at or below
    // it; 0 = no cap. Ends when `refreshCapOwner` leaves the bus. Only andromeda-system's power rules set it, each while
    // the Power Saver profile is on, so the reason a client shows is always kRefreshCapReason.
    unsigned refreshCap = 0;
    static constexpr const char* kRefreshCapReason = "power_saver";
    std::string refreshCapOwner;
    // qos.freeze_hidden from SetFreezeHidden (power saver on battery): T3 freezes every non-exempt app while the
    // general.freeze_hidden_apps setting is on. Ends when `freezeHiddenOwner` leaves the bus.
    bool freezeHidden = false;
    std::string freezeHiddenOwner;
    std::set<std::string, std::less<>> busNames; // well-known session bus names that have an owner
    std::function<void()> changed;
  };
  Registry& registry();

} // namespace andromeda::qos
