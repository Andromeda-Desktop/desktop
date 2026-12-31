#pragma once

#include "core/poll_schedule.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

class PollSource;
class WaylandConnection;

class MainLoop {
public:
  using PollSourcesProvider = std::function<std::vector<PollSource*>()>;

  // closeSurfaces runs once at shutdown, before the last Wayland flush.
  MainLoop(WaylandConnection& wayland, PollSourcesProvider sourcesProvider, std::function<void()> closeSurfaces = {});

  void run();

  // How often each kind of source woke since the start, without the timers and the deferred calls, which name their
  // callers in TimerManager::uses() and DeferredCall::uses().
  struct SourceUse {
    std::string type;
    std::uint64_t wakes = 0;
  };
  [[nodiscard]] static std::vector<SourceUse> sourceUses();

  // Developer diagnostics: a main-loop pass of 250 ms or more writes a stall report (protocols/stall_watch.h). Off,
  // only a pass of 3 s or more is reported, for two clock reads and at most one system call per 3 s. Call on the main
  // thread.
  static void setDeveloperDiagnostics(bool on);

  // Watches this thread from the start of the process until run(): a start that hangs ends the process, as a hung pass
  // does (app/frozen_end.h). Call it when the crash reports are set up.
  static void watchStart();

private:
  WaylandConnection& m_wayland;
  PollSourcesProvider m_sourcesProvider;
  std::function<void()> m_closeSurfaces;

  PollSchedule m_schedule;
};
