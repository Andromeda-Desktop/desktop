#pragma once

// The screen recording as a button sees it.
class RecordingSwitch {
public:
  [[nodiscard]] virtual bool active() const noexcept = 0;
  // Starts a recording of the screen, or ends the one that runs.
  virtual void press() = 0;

protected:
  ~RecordingSwitch() = default;
};
