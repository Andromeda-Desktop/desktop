#include "idle/idle_action.h"

#include "idle/idle_settings.h"

#include <utility>

namespace {

  IdleActionRequest commandIdleAction(std::string command) {
    if (command.empty()) {
      return {};
    }
    return IdleActionRequest{.kind = IdleActionKind::Command, .command = std::move(command)};
  }

  IdleActionRequest idleAction(IdleActionKind kind) { return IdleActionRequest{.kind = kind, .command = {}}; }

} // namespace

ResolvedIdleBehavior resolveIdleBehaviorActions(const IdleBehavior& behavior) {
  IdleBehavior tmp = behavior;
  normalizeIdleBehaviorAction(tmp);
  const std::string& act = tmp.action;

  if (act == "lock") {
    return {
        .idleAction = idleAction(IdleActionKind::Lock),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "dim") {
    return {
        .idleAction = idleAction(IdleActionKind::Dim),
        .resumeAction = idleAction(IdleActionKind::Undim),
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "screen_off") {
    return {
        .idleAction = idleAction(IdleActionKind::ScreenOff),
        .resumeAction = idleAction(IdleActionKind::ScreenOn),
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "suspend") {
    return {
        .idleAction = idleAction(IdleActionKind::Suspend),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "hibernate") {
    return {
        .idleAction = idleAction(IdleActionKind::Hibernate),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  if (act == "lock_and_suspend") {
    return {
        .idleAction = idleAction(IdleActionKind::LockAndSuspend),
        .resumeAction = {},
        .resumeCommand = tmp.resumeCommand,
    };
  }
  return {
      .idleAction = commandIdleAction(behavior.command),
      .resumeAction = {},
      .resumeCommand = behavior.resumeCommand,
  };
}
