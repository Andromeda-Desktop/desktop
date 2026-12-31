#pragma once

namespace andromeda {

  class Output;

  // What an output tells the screen magnifier. Magnifier implements it; the calls are direct.
  class MagnifierPort {
  public:
    MagnifierPort(const MagnifierPort&) = delete;
    MagnifierPort& operator=(const MagnifierPort&) = delete;

    virtual void outputsChanged() = 0;
    // Before `output` draws a magnified frame: a window that moves under its caret takes the view along.
    virtual void settle(const Output& output) = 0;

  protected:
    MagnifierPort() = default;
    ~MagnifierPort() = default;
  };

  // Stands in before the magnifier exists and after it.
  [[nodiscard]] MagnifierPort& noMagnifier();

} // namespace andromeda
