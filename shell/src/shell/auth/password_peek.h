#pragma once

#include "core/timer_manager.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

// Hold to show the password (rulebook 9.15): it stands in plain letters only while the button in the field is held, by
// a mouse, a finger or a key, and no longer than a few seconds after the last key or press. The host ends it when the
// password goes, the screen turns off or the lock ends.
class PasswordPeek {
public:
  void setOnChange(std::function<void()> callback) { m_onChange = std::move(callback); }
  // `key`: the held key's code; none = a mouse button or a finger.
  void hold(std::optional<std::uint32_t> key);
  // Assistive technology presses and lets go in one: the first press shows, the next one hides.
  void toggle();
  // A mouse button or a finger came up, or left the surface.
  void released();
  void keyReleased(std::uint32_t key);
  // Something was typed: the time starts again.
  void typed();
  void end();
  [[nodiscard]] bool shown() const noexcept { return m_by != By::None; }

private:
  enum class By : std::uint8_t { None, Pointer, Key, Press };
  void show(By by, std::uint32_t key);

  By m_by = By::None;
  std::uint32_t m_key = 0;
  Timer m_limit;
  std::function<void()> m_onChange;
};
