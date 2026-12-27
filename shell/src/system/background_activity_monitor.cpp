#include "system/background_activity_monitor.h"

#include "core/log.h"
#include "core/shared_worker.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "system/activity_actions.h"
#include "system/activity_monitor.h"
#include "system/background_warning_state.h"
#include "system/cgroup_stats.h"
#include "system/desktop_entry.h"
#include "system/xdg_autostart.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <utility>

namespace {

  constexpr Logger kLog("background-activity");
  constexpr std::size_t kGroupAt = 3;

  std::string memoryText(std::uint64_t bytes) {
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    return mb >= 1024.0 ? std::format("{:.1f} GB", mb / 1024.0) : std::format("{:.0f} MB", mb);
  }

  std::string agoText(std::uint64_t seconds) {
    if (seconds >= 3600) {
      return std::format("{} h", seconds / 3600);
    }
    return std::format("{} min", std::max<std::uint64_t>(1, seconds / 60));
  }

  std::string featureText(ShellFeature feature) {
    switch (feature) {
    case ShellFeature::Bluetooth:
      return i18n::tr("notifications.internal.activity-feature-bluetooth");
    case ShellFeature::Network:
      return i18n::tr("notifications.internal.activity-feature-network");
    case ShellFeature::Sound:
      return i18n::tr("notifications.internal.activity-feature-sound");
    case ShellFeature::Battery:
      return i18n::tr("notifications.internal.activity-feature-battery");
    case ShellFeature::Notifications:
      return i18n::tr("notifications.internal.activity-feature-notifications");
    case ShellFeature::Link:
      return i18n::tr("notifications.internal.activity-feature-link");
    case ShellFeature::PolkitAgent:
      return i18n::tr("notifications.internal.activity-feature-polkit");
    case ShellFeature::Clipboard:
      return i18n::tr("notifications.internal.activity-feature-clipboard");
    case ShellFeature::NightLight:
      return i18n::tr("notifications.internal.activity-feature-night-light");
    case ShellFeature::Drives:
      return i18n::tr("notifications.internal.activity-feature-drives");
    case ShellFeature::Plasma:
    case ShellFeature::None:
      break;
    }
    return {};
  }

  std::uint64_t nowRealtimeUsec() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count()
    );
  }

  std::string autostartUserDir() { return autostartDirsFromEnv().user; }

  std::vector<AutostartEntry> autostartEntries() {
    const char* desktops = std::getenv("XDG_CURRENT_DESKTOP");
    return scanAutostart(autostartDirsFromEnv(), desktops != nullptr ? desktops : "");
  }

} // namespace

BackgroundActivityMonitor::BackgroundActivityMonitor(
    ActivityMonitor& activity, ActivityActions& actions, BackgroundWarningState& state, NotificationManager& notifications,
    Hooks hooks
)
    : m_activity(activity), m_actions(actions), m_state(state), m_notifications(notifications), m_hooks(std::move(hooks)) {}

void BackgroundActivityMonitor::start() {
  if (m_started) {
    return;
  }
  m_started = true;
  m_timer.start(std::chrono::duration_cast<std::chrono::milliseconds>(kFirstCheck), [this]() {
    checkNow();
    m_timer.startRepeating(std::chrono::duration_cast<std::chrono::milliseconds>(kInterval), [this]() { checkNow(); });
  });
}

void BackgroundActivityMonitor::checkNow(std::function<void(std::size_t)> done) {
  m_activity.sampleOnce([this, done = std::move(done)]() {
    if (m_hooks.sampled) {
      m_hooks.sampled();
    }
    m_flaggedCount = static_cast<std::size_t>(std::ranges::count_if(classifyRows(), [](const auto& entry) {
      return entry.second.verdict.finding != BackgroundVerdict::Finding::None && !entry.second.ignored;
    }));
    if (m_hooks.enabled && !m_hooks.enabled()) {
      if (done) {
        done(0);
      }
      return;
    }
    auto findings = evaluate();
    const std::size_t count = findings.size();
    if (!findings.empty()) {
      notify(std::move(findings));
    }
    if (done) {
      done(count);
    }
  });
}

void BackgroundActivityMonitor::notifyPortalBackground(const std::string& appId, const std::string& name) {
  m_activity.sampleOnce([this, appId, name]() {
    Finding finding;
    finding.rowKey = appId;
    finding.name = name.empty() ? appId : name;
    finding.units = rowUnits(appId);
    kLog.info("portal background: {} ({} units)", appId, finding.units.size());
    const std::string title = i18n::tr("notifications.internal.activity-background-title", "name", finding.name);
    const bool stoppable = !finding.units.empty();
    const auto one = std::make_shared<const std::vector<Finding>>(std::vector<Finding>{std::move(finding)});
    std::vector<NoticeButton> buttons;
    if (stoppable) {
      buttons.push_back(button("stop", "notifications.internal.activity-stop", one));
    }
    buttons.push_back(button("show", "notifications.internal.activity-show", one));
    (void)m_notifications.addInternal(
        {.appName = i18n::tr("notifications.internal.activity"),
         .summary = title,
         .body = i18n::tr("notifications.internal.activity-portal-body"),
         .target = NoticeTarget::Nothing{},
         .buttons = std::move(buttons),
         .persistInHistory = true,
         .icon = "andromeda-glyph:activity"}
    );
  });
}

BackgroundContext BackgroundActivityMonitor::makeContext() const {
  BackgroundContext context;
  context.nowUsec = nowRealtimeUsec();
  context.cpuCount = m_activity.activity().cpuCount();
  if (m_hooks.thresholds) {
    context.thresholds = m_hooks.thresholds();
  }
  if (const char* home = std::getenv("HOME"); home != nullptr) {
    context.homeDir = home;
  }
  if (m_hooks.trayPids) {
    for (const int pid : m_hooks.trayPids()) {
      if (std::string unit = unitForPid(pid); !unit.empty()) {
        context.trayUnits.insert(std::move(unit));
      }
    }
  }
  if (m_hooks.enabledFeatures) {
    context.enabledFeatures = m_hooks.enabledFeatures();
  }
  // The context outlives this call: look the monitor's state up per call instead of capturing locals.
  context.hasTerminal = [this](const ActivityRow& row) {
    const auto& units = m_activity.userUnits().units();
    const auto& service = m_activity.activity();
    return std::ranges::any_of(row.units, [&](const std::string& name) {
      const auto it = std::ranges::find(units, name, &SystemdUnit::name);
      return it != units.end() && cgroupHasTerminal(service.cgroupRoot(), it->controlGroup);
    });
  };

  return context;
}

std::vector<SystemdUnit> BackgroundActivityMonitor::rowUnits(const std::string& rowKey) const {
  std::vector<SystemdUnit> result;
  const auto& rows = m_activity.activity().rows();
  const auto row = std::ranges::find(rows, rowKey, &ActivityRow::key);
  if (row == rows.end()) {
    return result;
  }
  const auto& units = m_activity.userUnits().units();
  for (const auto& name : row->units) {
    if (const auto u = std::ranges::find(units, name, &SystemdUnit::name); u != units.end()) {
      result.push_back(*u);
    }
  }
  return result;
}

std::map<std::string, BackgroundActivityMonitor::RowState> BackgroundActivityMonitor::classifyRows() const {
  const BackgroundContext context = makeContext();
  const auto& units = m_activity.userUnits().units();
  const auto autostart = autostartEntries();
  std::map<std::string, RowState> states;
  for (const auto& row : m_activity.activity().rows()) {
    if (row.units.empty()) {
      continue;
    }
    const auto unit = std::ranges::find(units, row.units.front(), &SystemdUnit::name);
    if (unit == units.end()) {
      continue;
    }
    states[row.key] = RowState{
        .verdict = classifyBackground(row, unit->fragmentPath, unit->unitFilePreset, context),
        .ignored = m_state.ignored(row.key),
        .atLogin = unit->unitFileState == "enabled" || std::ranges::contains(autostart, unit->name, &AutostartEntry::unitName),
    };
  }
  return states;
}

void BackgroundActivityMonitor::classifyRowsAsync(
    std::weak_ptr<void> alive, std::function<void(std::map<std::string, RowState>)> done
) const {
  BackgroundContext context;
  context.nowUsec = nowRealtimeUsec();
  context.cpuCount = m_activity.activity().cpuCount();
  if (m_hooks.thresholds) {
    context.thresholds = m_hooks.thresholds();
  }
  if (const char* home = std::getenv("HOME"); home != nullptr) {
    context.homeDir = home;
  }
  if (m_hooks.enabledFeatures) {
    context.enabledFeatures = m_hooks.enabledFeatures();
  }
  struct Input {
    ActivityRow row;
    SystemdUnit unit;
    std::vector<std::string> groups; // control groups of every unit of the row
    bool ignored = false;
  };
  std::vector<Input> inputs;
  const auto& units = m_activity.userUnits().units();
  for (const auto& row : m_activity.activity().rows()) {
    if (row.units.empty()) {
      continue;
    }
    const auto unit = std::ranges::find(units, row.units.front(), &SystemdUnit::name);
    if (unit == units.end()) {
      continue;
    }
    Input input{.row = row, .unit = *unit, .ignored = m_state.ignored(row.key)};
    for (const auto& name : row.units) {
      if (const auto it = std::ranges::find(units, name, &SystemdUnit::name); it != units.end()) {
        input.groups.push_back(it->controlGroup);
      }
    }
    inputs.push_back(std::move(input));
  }
  using States = std::map<std::string, RowState>;
  SharedWorker::instance().post<States>(
      std::move(alive),
      [context = std::move(context), inputs = std::move(inputs), root = m_activity.activity().cgroupRoot(),
       trayPids = m_hooks.trayPids ? m_hooks.trayPids() : std::vector<int>{}]() mutable {
        for (const int pid : trayPids) {
          if (std::string unit = unitForPid(pid); !unit.empty()) {
            context.trayUnits.insert(std::move(unit));
          }
        }
        std::map<std::string, const std::vector<std::string>*> groups;
        for (const auto& input : inputs) {
          groups[input.row.key] = &input.groups;
        }
        context.hasTerminal = [&groups, &root](const ActivityRow& row) {
          const auto it = groups.find(row.key);
          return it != groups.end() && std::ranges::any_of(*it->second, [&](const std::string& group) {
                   return cgroupHasTerminal(root, group);
                 });
        };
        const auto autostart = autostartEntries();
        States states;
        for (const auto& input : inputs) {
          states[input.row.key] = RowState{
              .verdict = classifyBackground(input.row, input.unit.fragmentPath, input.unit.unitFilePreset, context),
              .ignored = input.ignored,
              .atLogin = input.unit.unitFileState == "enabled"
                  || std::ranges::contains(autostart, input.unit.name, &AutostartEntry::unitName),
          };
        }
        return states;
      },
      std::move(done)
  );
}

void BackgroundActivityMonitor::disableAtLogin(
    const std::string& rowKey, std::function<void(const ActivityActionResult&)> reply
) {
  for (const auto& unit : rowUnits(rowKey)) {
    m_actions.disableAtLogin(unit, autostartEntries(), autostartUserDir(), reply);
  }
}

void BackgroundActivityMonitor::setIgnored(const std::string& rowKey, bool ignored) { m_state.setIgnored(rowKey, ignored); }

std::string BackgroundActivityMonitor::reasonText(const RowState& state, std::uint64_t memoryBytes) {
  switch (state.verdict.finding) {
  case BackgroundVerdict::Finding::None:
    return {};
  case BackgroundVerdict::Finding::Duplicate:
    return state.verdict.duplicates == ShellFeature::Plasma
               ? i18n::tr("notifications.internal.activity-duplicate-plasma-body")
               : i18n::tr("notifications.internal.activity-duplicate-body", "feature", featureText(state.verdict.duplicates));
  case BackgroundVerdict::Finding::UsesResources:
    return i18n::tr(
        state.atLogin ? "notifications.internal.activity-background-body-login" : "notifications.internal.activity-background-body",
        "memory", memoryText(memoryBytes), "ago", agoText(state.verdict.uptimeSec)
    );
  }
  return {};
}

std::vector<BackgroundActivityMonitor::Finding> BackgroundActivityMonitor::evaluate() const {
  const auto& service = m_activity.activity();
  const auto& units = m_activity.userUnits().units();
  const BackgroundContext context = makeContext();
  const auto autostart = autostartEntries();
  const auto& entries = desktopEntries();
  std::vector<Finding> findings;
  for (const auto& row : service.rows()) {
    if (m_state.ignored(row.key) || row.units.empty()) {
      continue;
    }
    const auto unit = std::ranges::find(units, row.units.front(), &SystemdUnit::name);
    if (unit == units.end()) {
      continue;
    }
    const BackgroundVerdict verdict = classifyBackground(row, unit->fragmentPath, unit->unitFilePreset, context);
    if (verdict.finding == BackgroundVerdict::Finding::None || !verdict.notify) {
      continue;
    }
    Finding finding;
    finding.rowKey = row.key;
    finding.unitKey = unit->fragmentPath.empty() ? unit->name : unit->fragmentPath;
    finding.mtime = unit->fragmentPath.empty() ? 0 : fileMtime(unit->fragmentPath);
    if (m_state.alreadyNotified(finding.unitKey, finding.mtime)) {
      continue;
    }
    const auto autostartEntry = std::ranges::find(autostart, unit->name, &AutostartEntry::unitName);
    const auto desktop = row.appId.empty() ? entries.end() : std::ranges::find(entries, row.appId, &DesktopEntry::id);
    if (desktop != entries.end() && !desktop->name.empty()) {
      finding.name = desktop->name;
    } else if (autostartEntry != autostart.end() && !autostartEntry->name.empty()) {
      finding.name = autostartEntry->name;
    } else if (!unit->description.empty()) {
      finding.name = unit->description;
    } else {
      finding.name = row.key;
    }
    finding.verdict = verdict;
    finding.memoryBytes = row.memoryBytes;
    finding.atLogin = unit->unitFileState == "enabled" || autostartEntry != autostart.end();
    for (const auto& name : row.units) {
      if (const auto u = std::ranges::find(units, name, &SystemdUnit::name); u != units.end()) {
        finding.units.push_back(*u);
      }
    }
    findings.push_back(std::move(finding));
  }
  return findings;
}

void BackgroundActivityMonitor::notify(std::vector<Finding> findings) {
  const auto post = [this](std::string summary, std::string body, std::vector<NoticeButton> buttons) {
    (void)m_notifications.addInternal(
        {.appName = i18n::tr("notifications.internal.activity"),
         .summary = std::move(summary),
         .body = std::move(body),
         .target = NoticeTarget::Nothing{},
         .buttons = std::move(buttons),
         .persistInHistory = true,
         .icon = "andromeda-glyph:activity"}
    );
  };

  for (const auto& finding : findings) {
    m_state.markNotified(finding.unitKey, finding.mtime);
    kLog.info("background finding: {} ({}, {})", finding.rowKey, finding.verdict.finding == BackgroundVerdict::Finding::Duplicate ? "duplicate" : "uses resources", finding.unitKey);
  }
  if (findings.size() >= kGroupAt) {
    std::string names;
    std::uint64_t memory = 0;
    for (std::size_t i = 0; i < findings.size(); ++i) {
      memory += findings[i].memoryBytes;
      if (i < kGroupAt) {
        names += (i == 0 ? "" : i + 1 == std::min(findings.size(), kGroupAt) ? " and " : ", ") + findings[i].name;
      }
    }
    const std::string title =
        i18n::tr("notifications.internal.activity-grouped-title", "count", std::to_string(findings.size()));
    const std::string body =
        i18n::tr("notifications.internal.activity-grouped-body", "names", names, "memory", memoryText(memory));
    const auto group = std::make_shared<const std::vector<Finding>>(std::move(findings));
    post(
        title, body,
        {button("default", "notifications.internal.activity-show", group),
         button("show", "notifications.internal.activity-show", group),
         button("ignore-all", "notifications.internal.activity-ignore-all", group)}
    );
    return;
  }
  for (auto& finding : findings) {
    const std::string body = reasonText(RowState{.verdict = finding.verdict, .atLogin = finding.atLogin}, finding.memoryBytes);
    const std::string title = i18n::tr("notifications.internal.activity-background-title", "name", finding.name);
    const bool duplicate = finding.verdict.finding == BackgroundVerdict::Finding::Duplicate;
    const bool atLogin = finding.atLogin;
    const auto one = std::make_shared<const std::vector<Finding>>(std::vector<Finding>{std::move(finding)});
    std::vector<NoticeButton> buttons;
    if (duplicate) {
      buttons = {button("stop-disable", "notifications.internal.activity-stop-dont-start", one),
                 button("keep", "notifications.internal.activity-keep", one)};
    } else {
      buttons = {button("stop", "notifications.internal.activity-stop", one)};
      if (atLogin) {
        buttons.push_back(button("disable", "notifications.internal.activity-dont-start", one));
      }
      buttons.push_back(button("show", "notifications.internal.activity-show", one));
    }
    post(title, body, std::move(buttons));
  }
}

NoticeButton BackgroundActivityMonitor::button(
    std::string action, const char* label, std::shared_ptr<const std::vector<Finding>> findings
) {
  return {
      action, i18n::tr(label),
      [this, action, findings = std::move(findings)](std::uint32_t, const std::string& activationToken) {
        act(*findings, action, activationToken);
      }
  };
}

void BackgroundActivityMonitor::act(
    const std::vector<Finding>& findings, const std::string& action, const std::string& activationToken
) {
  const auto logResult = [](const std::string& what, const std::string& unit) {
    return [what, unit](const ActivityActionResult& result) {
      if (!result.ok) {
        kLog.warn("{} {} failed: {}", what, unit, result.error);
      }
    };
  };
  for (const auto& finding : findings) {
    if (action == "show" || action == "default") {
      if (m_hooks.showActivity) {
        m_hooks.showActivity(finding.rowKey, activationToken);
      }
      return; // one window for the whole group
    }
    if (action == "keep" || action == "ignore-all") {
      m_state.setIgnored(finding.rowKey, true);
      continue;
    }
    for (const auto& unit : finding.units) {
      if (action == "disable" || action == "stop-disable") {
        m_actions.disableAtLogin(unit, autostartEntries(), autostartUserDir(), logResult("disable", unit.name));
      }
      if (action == "stop" || action == "stop-disable") {
        m_actions.stop(unit, logResult("stop", unit.name));
      }
    }
  }
}
