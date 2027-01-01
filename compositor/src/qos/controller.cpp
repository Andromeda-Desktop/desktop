#include "qos/controller.h"

#include "core/application_scope.h"
#include "core/log.h"
#include "core/systemd_units.h"
#include "protocols/file_text.h"
#include "qos/actuation.h"
#include "qos/cpu_topology.h"
#include "qos/holds.h"

#include <fcntl.h>
#include <strings.h>
#include <unistd.h>
#include <wayland-server-core.h>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace andromeda::qos {

  using file_text::readFile;

  namespace {

    constexpr Logger kLog("qos");
    // No event reports a battery change here: while a scope can move between T2 and T3, the state is read this often.
    constexpr std::uint64_t kBatteryRecheckMs = 60'000;

    std::uint64_t nowMs() {
      using namespace std::chrono;
      return static_cast<std::uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }

    // Test-only: ANDROMEDA_QOS_TEST_DELAYS_MS="<hidden>,<hidden long>" shortens the policy delays.
    Delays delaysFromEnvironment() {
      Delays delays;
      if (const char* value = std::getenv("ANDROMEDA_QOS_TEST_DELAYS_MS")) {
        unsigned long long hidden = 0;
        unsigned long long hiddenLong = 0;
        if (std::sscanf(value, "%llu,%llu", &hidden, &hiddenLong) == 2) {
          delays = {.hiddenMs = hidden, .balancedHiddenMs = hidden, .hiddenLongMs = hiddenLong};
        }
      }
      return delays;
    }

    // Test-only: ANDROMEDA_QOS_TEST_RECLAIM_MS="<interval>" sets the base interval between memory reclaim passes.
    ReclaimConfig reclaimConfigFromEnvironment() {
      ReclaimConfig config;
      if (const char* value = std::getenv("ANDROMEDA_QOS_TEST_RECLAIM_MS")) {
        unsigned long long interval = 0;
        if (std::sscanf(value, "%llu", &interval) == 1 && interval > 0) {
          config.baseIntervalMs = interval;
        }
      }
      return config;
    }

    const char* tierName(Tier tier) {
      switch (tier) {
      case Tier::Focus:
        return "T0";
      case Tier::Visible:
        return "T1";
      case Tier::Hidden:
        return "T2";
      case Tier::HiddenLong:
        return "T3";
      }
      return "?";
    }

    std::string cpuList(const std::vector<int>& cpus) {
      std::string out;
      for (const int cpu : cpus) {
        out += (out.empty() ? "" : ",") + std::to_string(cpu);
      }
      return out.empty() ? "none" : out;
    }

    // Field 22 of /proc/<pid>/stat (clock ticks since boot): with the pid it names one process, even after pid reuse.
    std::string processStartTime(const std::string& root, pid_t pid) {
      const std::string stat = readFile(std::format("{}/proc/{}/stat", root, pid));
      const std::size_t comm = stat.rfind(')');
      if (comm == std::string::npos) {
        return {};
      }
      std::istringstream fields(stat.substr(comm + 1));
      std::string field;
      // After the comm: state is field 3, so start time is the 20th field from here.
      for (int i = 0; i < 20 && fields >> field; ++i) {
      }
      return fields ? field : std::string{};
    }

    // A shell scope of the terminal's pty daemon: `<prefix>-<ptyd pid>s<session>.scope` (apps/terminal/ptyd holder.rs).
    bool isTerminalShellScope(std::string_view unit) {
      constexpr std::string_view kSuffix = ".scope";
      if (!unit.starts_with("app-") || !unit.ends_with(kSuffix)) {
        return false;
      }
      unit.remove_suffix(kSuffix.size());
      const std::string_view tail = unit.substr(unit.rfind('-') + 1);
      const std::size_t s = tail.find('s');
      const auto digits = [](std::string_view text) { return !text.empty() && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; }); };
      return s != std::string_view::npos && digits(tail.substr(0, s)) && digits(tail.substr(s + 1));
    }

    // snapd moves each app it starts into a scope of its own, out of the one the shell made:
    // snap.<snap>.<app>-<uuid>.scope.
    bool isSnapScope(std::string_view unit) { return unit.starts_with("snap.") && unit.ends_with(".scope"); }

    // The direct children of `pid`, from every thread (a child belongs to the thread that forked it).
    std::vector<pid_t> childrenOf(const std::string& root, pid_t pid) {
      std::vector<pid_t> children;
      std::error_code error;
      for (const auto& task : std::filesystem::directory_iterator(std::format("{}/proc/{}/task", root, pid), error)) {
        std::istringstream list(readFile((task.path() / "children").string()));
        for (pid_t child = 0; list >> child;) {
          children.push_back(child);
        }
      }
      return children;
    }

    // cgroup v2 line: 0::/user.slice/.../<unit>[/<sub-cgroup>]
    std::string cgroupPath(const std::string& text) {
      const std::size_t line = text.find("0::");
      return line == std::string::npos ? std::string() : text.substr(line + 3, text.find('\n', line) - line - 3);
    }
  } // namespace

  Controller::Controller(
      wl_event_loop* loop, SystemdUnits& units, bool ownsSession, std::function<Snapshot()> snapshot, std::string root
  )
      : m_root(std::move(root)),
        m_loop(loop),
        m_units(units),
        m_actuator(units),
        m_snapshot(std::move(snapshot)),
        m_efficiencyCpus(efficiencyCpus(m_root + "/sys/devices/system/cpu")),
        m_focusMemoryLow(static_cast<std::uint64_t>(sysconf(_SC_PHYS_PAGES)) * static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE)) / 4),
        m_delays(delaysFromEnvironment()),
        m_reclaimer(loop, [this] { schedule(); }, &nowMs, reclaimConfigFromEnvironment()) {
    if (const char* powerSupply = std::getenv("ANDROMEDA_QOS_TEST_POWER_SUPPLY")) {
      m_powerSupply = powerSupply;
    } else {
      m_battery = std::make_unique<OnBatteryWatch>(loop, [this] { schedule(); });
    }
    m_timer = wl_event_loop_add_timer(loop, onTimer, this);
    const std::string own = readFile(m_root + "/proc/self/cgroup");
    m_ownCgroup = cgroupPath(own);
    m_ownUnit = systemdUnitFromCgroup(own);
    kLog.info("efficiency CPUs for hidden apps: {}", cpuList(m_efficiencyCpus));
    // Session daemons run in background.slice (docs/qos.md §4). Only the session compositor sets it: a nested run
    // shares the user manager.
    m_pinsBackground = ownsSession && !m_efficiencyCpus.empty();
    if (m_pinsBackground) {
      units.setProperties("background.slice", {.cpuWeight = std::nullopt, .ioWeight = std::nullopt, .allowedCpus = m_efficiencyCpus, .memoryLow = std::nullopt, .memoryMin = std::nullopt});
    }
    registry().changed = [this] { schedule(); };
    units.onReopen([this] {
      m_actuator.resendProperties();
      // A scope asked for when the bus went may or may not exist: read where each process is, and ask again.
      m_adopting.clear();
      m_pids.clear();
      schedule();
    });
  }

  Controller::~Controller() {
    registry().changed = nullptr;
    m_units.onReopen({});
    if (m_pinsBackground) {
      m_units.setProperties("background.slice", {.cpuWeight = std::nullopt, .ioWeight = std::nullopt, .allowedCpus = std::vector<int>{}, .memoryLow = std::nullopt, .memoryMin = std::nullopt});
    }
    if (m_idle != nullptr) {
      wl_event_source_remove(m_idle);
    }
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void Controller::schedule() {
    if (m_idle == nullptr) {
      m_idle = wl_event_loop_add_idle(m_loop, onIdle, this);
    }
  }

  void Controller::onIdle(void* data) {
    auto* self = static_cast<Controller*>(data);
    self->m_idle = nullptr;
    self->evaluate();
  }

  int Controller::onTimer(void* data) {
    static_cast<Controller*>(data)->evaluate();
    return 0;
  }

  void Controller::focus(pid_t pid) {
    if (pid <= 0) {
      return;
    }
    const Cgroup& cgroup = cgroupOf(pid, m_pids);
    if (!cgroup.unit.empty() && cgroup.unit != m_focused && !m_shellUnits.contains(cgroup.unit)) {
      m_focused = cgroup.unit;
      schedule();
    }
  }

  void Controller::holdThawIntent(bool held) {
    // Every holder releases what it took; an unmatched release is a holder bug, and release builds keep the count at 0.
    assert(held || m_thawHolds > 0);
    if (!held && m_thawHolds == 0) {
      kLog.warn("thaw intent released with no hold");
      return;
    }
    m_thawHolds += held ? 1 : -1;
    schedule();
  }

  bool Controller::launchEnded(const std::string& unit) {
    if (!m_scopes.contains(unit)) {
      return false;
    }
    m_actuator.invalidateCpuWeight(unit);
    schedule();
    return true;
  }

  void Controller::resetAppUnits(std::function<bool(const std::string&)> launching) {
    m_actuator.resetAppUnits([this, launching = std::move(launching)](const std::string& unit) {
      return m_scopes.contains(unit) || launching(unit);
    });
  }

  const Controller::Cgroup& Controller::cgroupOf(pid_t pid, std::unordered_map<pid_t, Cgroup>& seen) {
    if (auto it = seen.find(pid); it != seen.end()) {
      return it->second;
    }
    if (auto it = m_pids.find(pid); it != m_pids.end() && !m_adopting.contains(pid)) {
      return seen.emplace(pid, it->second).first->second;
    }
    Cgroup cgroup;
    const std::string text = readFile(std::format("{}/proc/{}/cgroup", m_root, pid));
    std::string unit = systemdUnitFromCgroup(text);
    const std::string path = cgroupPath(text);
    if (path == m_ownCgroup) {
      // A child the compositor spawned without a scope. Xwayland stays with the compositor.
      cgroup.adoptable = pid != getpid() && readFile(std::format("{}/proc/{}/comm", m_root, pid)) != "Xwayland\n";
    } else if (isTerminalShellScope(unit)) {
      // An app started from a terminal shell: the shell scope holds the user's other jobs, so the app gets its own.
      cgroup.adoptable = true;
    } else if ((unit.starts_with("app-") || unit.starts_with("dev-") || isSnapScope(unit)) && unit != m_ownUnit) {
      // An app's unit, or a dev tool's own scope (tools/scope.sh: a nested session from `just dev-nested`). The
      // compositor's own unit (a nested run from a terminal) is never throttled or frozen.
      if (const std::size_t at = path.find("/" + unit); at != std::string::npos) {
        cgroup.dir = m_root + "/sys/fs/cgroup" + path.substr(0, at + 1 + unit.size());
        cgroup.unit = std::move(unit);
      }
    }
    return seen.emplace(pid, std::move(cgroup)).first->second;
  }

  void Controller::adopt(pid_t pid) {
    if (m_adopting.contains(pid)) {
      return;
    }
    const std::string started = processStartTime(m_root, pid);
    if (started.empty()) {
      return;
    }
    // Named per process, so a unit left by an earlier process with this pid never collides.
    const std::string unit = std::format("app-andromeda-{}-{}.scope", pid, started);
    m_adopting.insert(pid);
    kLog.debug("pid {} has no app scope: moving it to {}", pid, unit);
    m_units.startScope(unit, pid, [this](bool ok) {
      // The reply comes before systemd moves the pid: it stays in m_adopting, so cgroupOf re-reads it until it moves.
      if (ok) {
        schedule();
      }
    });
  }

  bool Controller::onBattery() const {
    if (m_battery) {
      // Unknown (andromeda-system not on the bus) counts as mains power: no battery-only throttling.
      return m_battery->onBattery().value_or(false);
    }
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(m_powerSupply, error)) {
      const auto read = [&entry](const char* name) {
        std::ifstream stream(entry.path() / name);
        std::string value;
        std::getline(stream, value);
        return value;
      };
      const std::string scope = read("scope");
      // A peripheral (scope Device) reports its own battery.
      if (read("type") == "Battery" && (scope.empty() || scope == "System") && read("status") == "Discharging") {
        return true;
      }
    }
    return false;
  }

  void Controller::arm(std::optional<std::uint64_t> atMs, std::uint64_t nowMs) {
    if (m_timer == nullptr) {
      return;
    }
    // Zero disarms the timer.
    const int delayMs = atMs ? static_cast<int>(std::max<std::uint64_t>(1, *atMs > nowMs ? *atMs - nowMs : 1)) : 0;
    wl_event_source_timer_update(m_timer, delayMs);
  }

  void Controller::evaluate() {
    const Snapshot snapshot = m_snapshot();
    std::vector<int>& windowPids = registry().windowPids;
    windowPids.clear();
    for (const Snapshot::Window& window : snapshot.windows) {
      if (std::ranges::find(windowPids, window.pid) == windowPids.end()) {
        windowPids.push_back(window.pid);
      }
    }
    struct Gathered {
      AppInputs inputs;
      int windows = 0;
      bool neverThrottle = false;
      bool freezeWhenHidden = false;
      bool thawShown = false;
      bool opening = false; // a window's app id is an open target
      // The window units this scope follows (the launch scope of an app that moved into its own scope).
      std::vector<std::string> follows;
    };
    // Case-blind: a desktop id and the app id its window sets can differ in case (org.gnome.Nautilus, gimp vs GIMP).
    const auto opensIn = [&snapshot](const std::string& appId) {
      return !appId.empty() && std::ranges::any_of(snapshot.openTargets, [&appId](const std::string& target) {
               return strcasecmp(target.c_str(), appId.c_str()) == 0;
             });
    };
    std::unordered_map<std::string, Gathered> gathered;
    std::unordered_map<pid_t, Cgroup> seen;
    // One /proc children walk per window pid while it has a window: a browser's windows share one. The children
    // that matter were forked before the app moved into its own scope; a later child inherits the window's scope.
    std::unordered_map<pid_t, std::vector<pid_t>> children;
    // A failed move is never asked again while its window lives; a pid whose windows are gone may be reused.
    std::erase_if(m_adopting, [&snapshot](pid_t pid) {
      return std::ranges::none_of(snapshot.windows, [pid](const Snapshot::Window& window) { return window.pid == pid; });
    });
    // A shell started inside an app unit (from a terminal, by autostart) takes that unit out of QoS.
    m_shellUnits.clear();
    for (const pid_t pid : snapshot.shellPids) {
      if (const Cgroup& cgroup = cgroupOf(pid, seen); !cgroup.unit.empty()) {
        m_shellUnits.insert(cgroup.unit);
      }
    }
    for (const Snapshot::Window& window : snapshot.windows) {
      const Cgroup& cgroup = cgroupOf(window.pid, seen);
      if (m_shellUnits.contains(cgroup.unit)) {
        continue;
      }
      if (cgroup.unit.empty()) {
        if (cgroup.adoptable && window.adoptable) {
          adopt(window.pid);
        }
        continue;
      }
      const auto addWindow = [&](const Cgroup& scope) -> Gathered& {
        Scope& tracked = m_scopes.try_emplace(scope.unit, m_delays).first->second;
        tracked.dir = scope.dir;
        if (tracked.appId.empty()) {
          tracked.appId = window.appId;
        }
        Gathered& app = gathered[scope.unit];
        ++app.windows;
        app.inputs.visible = app.inputs.visible || !window.hidden;
        app.inputs.screenCast = app.inputs.screenCast || window.screenCast;
        app.neverThrottle = app.neverThrottle || window.rule == Rule::NeverThrottle;
        app.freezeWhenHidden = app.freezeWhenHidden || window.rule == Rule::FreezeWhenHidden;
        app.thawShown = app.thawShown || window.thawShown;
        app.opening = app.opening || opensIn(window.appId);
        return app;
      };
      addWindow(cgroup);
      // An app that moves itself into its own scope (Chromium) leaves the children it forked before in the launch
      // scope: they follow the window, or a hidden app freezes only its browser process.
      auto [walked, fresh] = children.try_emplace(window.pid);
      if (fresh) {
        const auto cached = m_children.find(window.pid);
        walked->second = cached != m_children.end() ? std::move(cached->second) : childrenOf(m_root, window.pid);
      }
      for (const pid_t child : walked->second) {
        if (const Cgroup& scope = cgroupOf(child, seen);
            !scope.unit.empty() && scope.unit != cgroup.unit && !m_shellUnits.contains(scope.unit)) {
          addWindow(scope).follows.push_back(cgroup.unit);
        }
      }
    }
    // Audio and inhibitors often come from a child process (a browser's content process): matched by unit, not pid.
    for (const pid_t pid : snapshot.idleInhibitorPids) {
      if (const Cgroup& cgroup = cgroupOf(pid, seen); m_scopes.contains(cgroup.unit)) {
        gathered[cgroup.unit].inputs.idleInhibitor = true;
      }
    }
    for (const Snapshot::Activity& activity : snapshot.activity) {
      if (const Cgroup& cgroup = cgroupOf(activity.pid, seen); m_scopes.contains(cgroup.unit)) {
        AppInputs& inputs = gathered[cgroup.unit].inputs;
        inputs.audio = inputs.audio || activity.audio;
        inputs.call = inputs.call || activity.call;
        inputs.userWork = inputs.userWork || activity.userWork;
        inputs.trayItem = inputs.trayItem || activity.trayItem;
      }
    }
    // A split app is one app: an exemption in any of its scopes holds for all, or a hidden browser keeps playing from
    // its audio service while the renderers that feed it freeze in the launch scope.
    const auto share = [](Gathered& a, Gathered& b) {
      bool changed = false;
      const auto both = [&changed](bool& x, bool& y) {
        if (x != y) {
          x = y = true;
          changed = true;
        }
      };
      both(a.inputs.audio, b.inputs.audio);
      both(a.inputs.call, b.inputs.call);
      both(a.inputs.idleInhibitor, b.inputs.idleInhibitor);
      both(a.inputs.screenCast, b.inputs.screenCast);
      both(a.inputs.userWork, b.inputs.userWork);
      both(a.inputs.trayItem, b.inputs.trayItem);
      both(a.neverThrottle, b.neverThrottle);
      return changed;
    };
    // A launch scope can hold the leftovers of several apps: repeat until every chain has the same exemptions.
    for (bool changed = true; changed;) {
      changed = false;
      for (auto& [unit, app] : gathered) {
        for (const std::string& leader : app.follows) {
          if (const auto found = gathered.find(leader); found != gathered.end() && found->first != unit) {
            changed = share(app, found->second) || changed;
          }
        }
      }
    }
    // Only the pids this snapshot names stay cached, so a reused pid is read again.
    m_pids = std::move(seen);
    m_children = std::move(children);

    const std::uint64_t now = nowMs();
    std::optional<std::uint64_t> next;
    bool batteryCanMatter = false;
    for (auto it = m_scopes.begin(); it != m_scopes.end();) {
      const std::string& unit = it->first;
      Scope& scope = it->second;
      if (m_shellUnits.contains(unit)) {
        kLog.info("{} holds the shell: QoS releases it", unit);
        m_reclaimer.forget(unit);
        m_actuator.apply(unit, scope.dir, settingsFor(Tier::Visible, m_efficiencyCpus, m_focusMemoryLow), false);
        m_actuator.forget(unit);
        registry().holds.forget(unit);
        registry().apps.erase(unit);
        if (m_focused == unit) {
          m_focused.clear();
        }
        it = m_scopes.erase(it);
        continue;
      }
      Gathered& app = gathered[unit];
      if (app.windows == 0) {
        std::error_code error;
        if (!std::filesystem::exists(scope.dir, error)) {
          kLog.debug("{} ended", unit);
          m_actuator.forget(unit);
          m_reclaimer.forget(unit);
          registry().holds.forget(unit);
          registry().apps.erase(unit);
          registry().ended.add(unit, scope.appId);
          if (m_focused == unit) {
            m_focused.clear();
          }
          it = m_scopes.erase(it);
          continue;
        }
      } else {
        scope.rule = app.neverThrottle ? Rule::NeverThrottle
            : app.freezeWhenHidden     ? Rule::FreezeWhenHidden
                                       : Rule::Normal;
      }
      if (app.windows > 0) {
        scope.windowlessSinceMs = 0;
      } else if (scope.windowlessSinceMs == 0) {
        scope.windowlessSinceMs = now;
      }
      AppInputs inputs = app.inputs;
      inputs.focused = (unit == m_focused || std::ranges::contains(app.follows, m_focused)) && inputs.visible;
      inputs.thawIntent = thawIntent(m_thawHolds > 0, app.thawShown, snapshot.opensUnknown || app.opening || opensIn(scope.appId));
      inputs.freezeHidden = snapshot.freezeHiddenApps && registry().freezeHidden;
      inputs.rule = scope.rule;
      inputs.background = app.windows == 0 && snapshot.freezeBackgroundApps;
      inputs.busService = registry().busNames.contains(scope.appId);
      const bool exempt = qos::exempt(inputs);
      const Power power{
          .profile = m_battery ? m_battery->profile() : Profile::Balanced, .onBattery = onBattery(), .game = snapshot.game
      };
      // Optimize off: a Normal app keeps the visible tier; its own rule and system-health holds still apply.
      const Decision policy = snapshot.optimizeBackgroundApps || inputs.rule != Rule::Normal || inputs.background
          ? scope.policy.update(inputs, power, now)
          : Decision{};
      Decision decision = registry().holds.apply(unit, policy, exempt || inputs.focused);
      // A frozen app cannot draw what the user sees, and never answers the launch or link that opens it.
      decision.frozen = decision.frozen && !inputs.visible && !inputs.thawIntent;
      registry().apps[unit] = AppState{
          .dir = scope.dir, .appId = scope.appId, .windows = app.windows, .windowlessSinceMs = scope.windowlessSinceMs,
          .visible = inputs.visible, .focused = inputs.focused, .exempt = exempt,
          .tier = decision.tier, .frozen = decision.frozen,
      };
      if (decision.tier != scope.tier || decision.frozen != scope.frozen) {
        kLog.debug("{} {}{}", unit, tierName(decision.tier), decision.frozen ? " frozen" : "");
      }
      // A running pass is cancelled before the thaw, so it is at most one chunk from stopping when the app wakes.
      m_reclaimer.observe(
          unit, scope.dir,
          {.tier = policy.tier, .hidden = !inputs.visible, .frozen = decision.frozen, .thawIntent = inputs.thawIntent},
          power.onBattery, now
      );
      m_actuator.apply(unit, scope.dir, settingsFor(decision.tier, m_efficiencyCpus, m_focusMemoryLow), decision.frozen);
      scope.tier = decision.tier;
      scope.frozen = decision.frozen;
      if (decision.recheckAtMs) {
        next = std::min(next.value_or(*decision.recheckAtMs), *decision.recheckAtMs);
      }
      // Unplugging can move a T2 scope to T3; plugging in moves a T3 scope back.
      batteryCanMatter = batteryCanMatter
          || (decision.tier == Tier::Hidden && !power.onBattery)
          || decision.tier == Tier::HiddenLong;
      ++it;
    }
    if (batteryCanMatter) {
      next = std::min(next.value_or(now + kBatteryRecheckMs), now + kBatteryRecheckMs);
    }
    if (const std::optional<std::uint64_t> reclaimDue = m_reclaimer.run(now)) {
      next = std::min(next.value_or(*reclaimDue), *reclaimDue);
    }
    arm(next, now);
  }

} // namespace andromeda::qos
