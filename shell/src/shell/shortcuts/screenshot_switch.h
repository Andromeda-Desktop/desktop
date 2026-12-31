#pragma once

// Taking a screenshot as a button sees it; what the picture does next follows the user's settings.
class ScreenshotSwitch {
public:
  [[nodiscard]] virtual bool available() const noexcept = 0;
  virtual void takeFullscreen() = 0;
  virtual void takeRegion() = 0;

protected:
  ~ScreenshotSwitch() = default;
};
