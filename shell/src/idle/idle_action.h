#pragma once

#include <cstdint>
#include <string>

struct IdleBehavior;

enum class IdleActionKind : std::uint8_t {
  None = 0,
  Command,
  Lock,
  ScreenOff,
  ScreenOn,
  Dim,
  Undim,
  Suspend,
  LockAndSuspend,
  Hibernate,
};

struct IdleActionRequest {
  IdleActionKind kind = IdleActionKind::None;
  std::string command;
  bool lockBeforeSuspend = true;

  bool operator==(const IdleActionRequest&) const = default;
};

struct ResolvedIdleBehavior {
  IdleActionRequest idleAction;
  IdleActionRequest resumeAction;
  std::string resumeCommand;

  bool operator==(const ResolvedIdleBehavior&) const = default;
};

[[nodiscard]] ResolvedIdleBehavior resolveIdleBehaviorActions(const IdleBehavior& behavior);
