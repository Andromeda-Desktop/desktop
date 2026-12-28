#pragma once

#include <cstdint>

namespace andromeda {

  class Output;

  // What an output tells the session lock that covers it. SessionLock implements it from its request to its end; the
  // calls are direct. Whether the session is locked is not its answer: that outlives the client's lock.
  class LockPort {
  public:
    LockPort(const LockPort&) = delete;
    LockPort& operator=(const LockPort&) = delete;

    virtual void handleOutputCommit(Output& output, uint32_t commitSeq) = 0;
    virtual void handleOutputPresent(Output& output, uint32_t commitSeq, bool presented) = 0;
    // Its enabled state or its place on the desktop changed.
    virtual void handleOutputStateChanged(Output& output) = 0;
    // Reads the light behind the glass of the lock surfaces on `output`. Returns the milliseconds until the next read,
    // 0 when none is due.
    [[nodiscard]] virtual int pollBackdrops(const Output& output) = 0;

  protected:
    LockPort() = default;
    ~LockPort() = default;
  };

  // Stands in while no client holds a lock.
  [[nodiscard]] LockPort& noLock();

} // namespace andromeda
