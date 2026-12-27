#pragma once

#include "config/override_value.h"

#include <string>
#include <vector>

struct Config;

struct IdleBehavior {
  std::string name;
  bool enabled = true;
  double timeoutSeconds = 0.0;
  /// lock | dim | screen_off | suspend | lock_and_suspend | hibernate | command (custom shell strings)
  std::string action;
  std::string command;
  std::string resumeCommand;
  /// When `action` is `suspend`, lock the session before running suspend so lock surfaces are ready (recommended).
  bool lockBeforeSuspend = true;
  /// Shorter timeout (seconds) applied only while the session is locked; 0 = always use timeoutSeconds.
  double lockedTimeoutSeconds = 0.0;
  /// any | battery | ac: the behavior runs only while the machine is on that power source.
  std::string power = "any";

  bool operator==(const IdleBehavior&) const = default;
};

[[nodiscard]] OverrideRows overrideRows(const std::vector<IdleBehavior>& behaviors);
[[nodiscard]] std::vector<IdleBehavior> defaultIdleBehaviors();
void normalizeIdleBehaviorAction(IdleBehavior& behavior);

// [idle]
struct IdleSettings {
  std::vector<IdleBehavior> behaviors;
  // The presence sensor (System1 Sensors.ClaimPresence): "off", "dim", or "lock" (dim, then lock leaveDelaySeconds
  // later) when you leave; wake a blanked screen when you come back within a minute.
  std::string onLeave = "off";
  bool wakeOnApproach = false;
  int leaveDelaySeconds = 30;
  /// Block logind handle-lid-switch so apps stay awake when the laptop lid is closed.
  bool keepAwakeOnLid = false;

  bool operator==(const IdleSettings&) const = default;
};

// The idle settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const IdleSettings& idleSettings(const Config& config);
