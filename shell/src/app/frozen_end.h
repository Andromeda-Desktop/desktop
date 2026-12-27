#pragma once

#include "protocols/loop_state.h"
#include "protocols/stall_watch.h"

#include <cstdint>

// A desktop whose main loop hangs shows a picture that takes no click, and nothing starts it again: to systemd it runs.
// So the stall watch ends the process, after its freeze report, and systemd starts a new one: the shell
// (andromeda-shell.service) or the lock screen (andromeda-lock.service). It counts as a crash there. A loop that others
// hold up is left alone, however long it takes: the disk, the graphics driver, a machine out of memory, a sleep, a
// debugger, or a compositor that gives no answer itself.
namespace frozen_end {

  // Main-loop passes. With the 3 s that a pass runs before its first look, the desktop is back after about 15 s.
  inline constexpr std::uint64_t kHungNs = 12'000'000'000;
  // A start does more, and may wait 25 s for one D-Bus service that does not answer.
  inline constexpr std::uint64_t kStartFreezeNs = 10'000'000'000;
  inline constexpr std::uint64_t kStartHungNs = 20'000'000'000;
  // BSD's EX_SOFTWARE: systemd takes it for a failure.
  inline constexpr int kExitCode = 70;

  // Adds up the time in which a silent loop was hung.
  class HungTime {
  public:
    // Looks further apart than this were made by a process that did not run in between.
    static constexpr std::uint64_t kFarApartNs = 3'000'000'000;

    explicit HungTime(std::uint64_t limitNs) : m_limitNs(limitNs) {}

    // One look at the pass that began at `startNs`; `heldUp`: something outside the loop explains the silence. True
    // when the loop was hung for the limit.
    [[nodiscard]] bool look(std::uint64_t startNs, const andromeda::LoopSample& now, bool heldUp);

  private:
    std::uint64_t m_limitNs;
    std::uint64_t m_startNs = 0;
    std::uint64_t m_hungNs = 0;
    andromeda::LoopSample m_before;
  };

  // Lets `watch` end this process when the thread that calls this hangs for `hungNs`. Only under systemd: a process
  // started by hand has nobody to start it again. Before the first arm().
  void install(andromeda::stall::Watch& watch, std::uint64_t hungNs);

} // namespace frozen_end
