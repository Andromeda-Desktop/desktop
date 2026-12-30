#include "shell/auth/password_peek.h"

#include <chrono>

namespace {
  constexpr std::chrono::seconds kLimit{8};
} // namespace

void PasswordPeek::hold(std::optional<std::uint32_t> key) {
  show(key ? By::Key : By::Pointer, key.value_or(0));
}

void PasswordPeek::toggle() {
  if (shown()) {
    end();
  } else {
    show(By::Press, 0);
  }
}

void PasswordPeek::show(By by, std::uint32_t key) {
  const bool was = shown();
  m_by = by;
  m_key = key;
  m_limit.start(kLimit, [this] { end(); });
  if (!was && m_onChange) {
    m_onChange();
  }
}

void PasswordPeek::released() {
  if (m_by == By::Pointer) {
    end();
  }
}

void PasswordPeek::keyReleased(std::uint32_t key) {
  if (m_by == By::Key && m_key == key) {
    end();
  }
}

void PasswordPeek::typed() {
  if (shown()) {
    m_limit.start(kLimit, [this] { end(); });
  }
}

void PasswordPeek::end() {
  if (!shown()) {
    return;
  }
  m_by = By::None;
  m_limit.stop();
  if (m_onChange) {
    m_onChange();
  }
}
