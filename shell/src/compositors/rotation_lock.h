#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>

// The lock of a built-in screen that turns with the computer. The compositor turns the screen and saves the lock; this
// reads what it reports and asks it to change.
class RotationLock {
public:
  struct Outputs {
    // First connector whose display property `key` is not empty; empty when none.
    std::function<std::string(std::string_view key)> connectorWith;
    std::function<std::string(const std::string& connector, std::string_view key)> property;
    std::function<void(const std::string& connector, const std::string& key, const std::string& value)> setProperty;
  };
  using ChangeCallback = std::function<void(bool locked)>;

  void setOutputs(Outputs outputs) { m_outputs = std::move(outputs); }
  // Called when a lock is set or removed, also by a key or in Settings; not for the state found at start.
  void setChangeCallback(ChangeCallback callback) { m_onChange = std::move(callback); }

  // The computer has a sensor that turns its screen, and turning is not switched off.
  [[nodiscard]] bool available() const { return !connector().empty(); }
  [[nodiscard]] bool locked() const;
  void toggle();
  // The display properties changed. True when `available()` or `locked()` did.
  bool refresh();

private:
  [[nodiscard]] std::string connector() const;

  Outputs m_outputs;
  ChangeCallback m_onChange;
  bool m_available = false;
  bool m_locked = false;
};
