#pragma once

#include "compositors/keyboard_backend.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>

// Leaves a layout that types no Latin letters, such as Nepali, for one that does while a password is asked for: typed in
// the wrong script it is refused with no hint why. The lock screen does the same in the compositor.
// `Keyboard` has keyboardLayoutState() and setKeyboardLayout(name).
template <typename Keyboard> class PasswordLayout {
public:
  explicit PasswordLayout(Keyboard& keyboard) : m_keyboard(keyboard) {}

  void use() {
    if (m_left.has_value()) {
      return;
    }
    const auto state = m_keyboard.keyboardLayoutState();
    if (!state.has_value()
        || state->passwordIndex < 0
        || state->currentIndex < 0
        || state->passwordIndex == state->currentIndex) {
      return;
    }
    const std::string& current = state->names.at(static_cast<std::size_t>(state->currentIndex));
    const std::string& password = state->names.at(static_cast<std::size_t>(state->passwordIndex));
    if (m_keyboard.setKeyboardLayout(password)) {
      m_left = {current, password};
    }
  }

  // Back to the layout from before, unless the person chose another one meanwhile.
  void restore() {
    const auto left = std::exchange(m_left, std::nullopt);
    if (!left.has_value()) {
      return;
    }
    const auto state = m_keyboard.keyboardLayoutState();
    if (state.has_value()
        && state->currentIndex >= 0
        && state->names.at(static_cast<std::size_t>(state->currentIndex)) == left->second) {
      m_keyboard.setKeyboardLayout(left->first);
    }
  }

private:
  Keyboard& m_keyboard;
  // The layout that was left, and the one taken in its place.
  std::optional<std::pair<std::string, std::string>> m_left;
};
