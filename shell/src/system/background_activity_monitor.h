#pragma once

#include "core/timer_manager.h"
#include "system/background_activity.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class ActivityMonitor;
class ActivityActions;
struct ActivityActionResult;
class BackgroundWarningState;
class NotificationManager;
struct NoticeButton;
struct SystemdUnit;

// The background warning: 10 min after login and then every 30 min it lists units once (no live sampling),
// classifies them and posts one notification per new finding, or one grouped notification for 3 or more.
class BackgroundActivityMonitor {
public:
  struct Hooks {
    std::function<std::vector<int>()> trayPids;               // PIDs that own a StatusNotifierItem
    std::function<std::set<ShellFeature>()> enabledFeatures; // shell features that make helpers redundant
    // The token is the user's click on the notification; an open Activity window comes forward with it.
    std::function<void(const std::string& rowKey, const std::string& activationToken)> showActivity;
    std::function<bool()> enabled; // system.background.warn
    std::function<BackgroundThresholds()> thresholds;
    std::function<void()> sampled; // after each check's sample, warning on or off (Activity history)
  };

  BackgroundActivityMonitor(
      ActivityMonitor& activity, ActivityActions& actions, BackgroundWarningState& state, NotificationManager& notifications,
      Hooks hooks
  );

  void start();
  // Runs one check now (IPC `activity-check`); done() runs after any notification is posted.
  void checkNow(std::function<void(std::size_t findings)> done = {});

  // The Activity window's view of one row: its verdict, whether the user ignored it, whether it starts at login.
  struct RowState {
    BackgroundVerdict verdict;
    bool ignored = false;
    bool atLogin = false;
  };
  // Classifies every current row with the same rules as the warning (no notified/ignored filter). Costs one bus call
  // per tray item and /proc reads for flag candidates: call it on demand, not every frame.
  [[nodiscard]] std::map<std::string, RowState> classifyRows() const;
  // classifyRows() with its /proc, cgroup and autostart reads on the SharedWorker; `done` runs on the main loop
  // while `alive` lives. Tray PIDs and the ignore list are read on the main loop first.
  void classifyRowsAsync(std::weak_ptr<void> alive, std::function<void(std::map<std::string, RowState>)> done) const;
  // Row actions for the Activity window; replies run on the main loop.
  void disableAtLogin(const std::string& rowKey, std::function<void(const ActivityActionResult&)> reply);
  void setIgnored(const std::string& rowKey, bool ignored);
  // xdg-desktop-portal's NotifyBackground: a sandboxed app runs with no window. Posts one notification with Stop
  // (when the app's units are known) and Show.
  void notifyPortalBackground(const std::string& appId, const std::string& name);
  // Rows with a finding the user did not ignore, as of the last check (Settings › Performance count).
  // Empty until the first check has run.
  [[nodiscard]] std::optional<std::size_t> flaggedCount() const noexcept { return m_flaggedCount; }
  // The plain reason line for a finding (the notification body), or empty when the verdict has no finding.
  [[nodiscard]] static std::string reasonText(const RowState& state, std::uint64_t memoryBytes);

  static constexpr auto kFirstCheck = std::chrono::minutes(10);
  static constexpr auto kInterval = std::chrono::minutes(30);

private:
  struct Finding {
    std::string rowKey;
    std::string name;
    std::string unitKey; // FragmentPath, else unit name
    std::int64_t mtime = 0;
    BackgroundVerdict verdict;
    std::uint64_t memoryBytes = 0;
    bool atLogin = false;
    std::vector<SystemdUnit> units;
  };

  [[nodiscard]] BackgroundContext makeContext() const;
  [[nodiscard]] std::vector<SystemdUnit> rowUnits(const std::string& rowKey) const;
  std::vector<Finding> evaluate() const;
  void notify(std::vector<Finding> findings);
  // A button that carries `action` out on the message's findings.
  [[nodiscard]] NoticeButton
  button(std::string action, const char* label, std::shared_ptr<const std::vector<Finding>> findings);
  void act(const std::vector<Finding>& findings, const std::string& action, const std::string& activationToken);

  ActivityMonitor& m_activity;
  ActivityActions& m_actions;
  BackgroundWarningState& m_state;
  NotificationManager& m_notifications;
  Hooks m_hooks;
  Timer m_timer;
  bool m_started = false;
  std::optional<std::size_t> m_flaggedCount;
};
