#pragma once

#include "core/loop_bus.h"

#include <cstdint>
#include <functional>

struct sd_bus;
struct sd_bus_error;
struct sd_bus_message;
struct sd_bus_slot;
struct wl_event_loop;
struct wl_event_source;

namespace andromeda {

  // Holds each sleep until the session is ready for it: through System1 (Login.HoldSleep; System1 holds the only
  // logind delay), or without System1 through an own logind delay lock. `sleeping(true)` runs before the system
  // sleeps; ready() runs `darken()`; once `dark()` is true or the outputs took too long to power off, `settled()` runs
  // from the event loop, where it may destroy an output, and the hold ends.
  // When the hold budget has 1 s left, `late()` runs, then the same steps.
  // A sleep starts only through the relay that holds it, but ends through either: System1 can leave the bus across a
  // resume before it relays logind's end, and a missed end keeps the session in its sleep phase, refusing every
  // unlock. When System1 leaves or comes back, or the bus reopens, during a sleep, logind's PreparingForSleep says
  // whether the sleep is already over. It also says, once System1 takes the hold, whether a sleep is already on its
  // way: System1 then waits for this session, which started too late to hear of it. Without a system bus it does
  // nothing.
  // System1 also ends the sleep for the session when a driver hangs in its resume, so `sleeping(false)` says only that
  // the session is awake; `resumed()` follows when logind says the kernel's whole resume is done, and `stalled()` runs
  // when that takes over 1 s.
  class SleepWatch {
  public:
    SleepWatch(
        wl_event_loop* loop, std::function<void(bool sleeping)> sleeping, std::function<void()> late,
        std::function<void()> darken, std::function<bool()> dark, std::function<void()> settled,
        std::function<void()> stalled, std::function<void()> resumed
    );
    ~SleepWatch();

    SleepWatch(const SleepWatch&) = delete;
    SleepWatch& operator=(const SleepWatch&) = delete;

    // The session may sleep now (locked, or the shell said so). Does nothing unless a sleep waits for it.
    void ready();
    // An output's power change finished: ends the hold when it was the last one the sleep waited for.
    void outputSettled();
    // A sleep is on its way or runs: the session heard of its start and not of its end.
    [[nodiscard]] bool sleeping() const {
      return m_hold == Hold::Waiting || m_hold == Hold::Darkening || m_hold == Hold::Dark || m_hold == Hold::Released;
    }
    // No sleep runs, and the last one's resume is done.
    [[nodiscard]] bool systemAwake() const { return m_hold == Hold::Awake; }
    // The session is awake, and something still holds up the system's resume.
    [[nodiscard]] bool resumeStalled() const { return m_hold == Hold::Stalled; }

  private:
    // Who sends PrepareForSleep and takes the hold.
    enum class Relay : std::uint8_t { None, Logind, System1 };
    // Awake; Waiting: a sleep waits for ready(); Darkening: it waits for the outputs to power off; Dark: they are off,
    // and settled() follows from the event loop; Released: the hold ended for this sleep; Resuming: the session is
    // awake, and logind has not said that the system is; Stalled: so for over 1 s.
    enum class Hold : std::uint8_t { Awake, Waiting, Darkening, Dark, Released, Resuming, Stalled };

    static int onDeadline(void* data);
    static int onLogindPrepare(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onSystem1Prepare(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onOwnerChanged(sd_bus_message* message, void* data, sd_bus_error* error);
    static int onHoldReply(sd_bus_message* reply, void* data, sd_bus_error* error);
    static int onInhibitReply(sd_bus_message* reply, void* data, sd_bus_error* error);
    static int onBudgetReply(sd_bus_message* reply, void* data, sd_bus_error* error);
    static int onPreparingReply(sd_bus_message* reply, void* data, sd_bus_error* error);
    void prepare(Relay from, sd_bus_message* message);
    void endHold();
    // The session is awake: Resuming.
    void wakeSession(const char* source);
    // The system is awake too: Awake, through wakeSession() when nothing woke the session before.
    void endSleep(const char* source);
    // A sleep waits for this session: Waiting, unless it already is on its way through the hold.
    void startSleep();
    // During a sleep: reads logind's PreparingForSleep and ends the sleep when it is false.
    void checkSleepEnded();
    // The answer ends a sleep that is over, or starts one that began before this session held sleeps.
    void readPreparing();
    void holdThroughSystem1();
    void holdThroughLogind();
    void inhibit();
    void release();
    void follow();

    std::function<void(bool)> m_sleeping;
    std::function<void()> m_late;
    std::function<void()> m_darken;
    std::function<bool()> m_dark;
    std::function<void()> m_settled;
    std::function<void()> m_stalled;
    std::function<void()> m_resumed;
    bus::Client m_bus;
    sd_bus_slot* m_holdSlot = nullptr;
    sd_bus_slot* m_inhibitSlot = nullptr;
    sd_bus_slot* m_budgetSlot = nullptr;
    sd_bus_slot* m_preparingSlot = nullptr;
    // The time limit of Waiting (then `late()` runs), Darkening and Resuming, and the end of Dark.
    wl_event_source* m_deadline = nullptr;
    Relay m_relay = Relay::None;
    Hold m_hold = Hold::Awake;
    // logind's InhibitDelayMaxUSec less System1's 0.5 s margin; logind's default until an answer comes.
    std::uint64_t m_budgetUs = 4'500'000;
    // The own logind delay lock while m_relay is Logind and no sleep runs.
    int m_lockFd = -1;
  };

} // namespace andromeda
