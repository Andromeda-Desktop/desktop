#include "theme/scheme_follow.h"

#include <utility>

void SchemeFollow::publish(std::string_view scheme) {
  if (m_undecided == 0) {
    m_scheme = scheme;
  }
}

std::optional<std::string> SchemeFollow::seen(std::string_view scheme, bool settled, bool masked) {
  if (!settled) {
    return std::nullopt;
  }
  const std::string before = std::exchange(m_seen, std::string(scheme));
  // The first one can be stale from an earlier session, so only a change after it counts.
  if (masked || before.empty() || scheme == before || scheme == m_scheme || (scheme != "light" && scheme != "dark")) {
    return std::nullopt;
  }
  m_scheme = scheme;
  ++m_undecided;
  return m_scheme;
}

void SchemeFollow::decided() {
  if (m_undecided > 0) {
    --m_undecided;
  }
}

std::optional<std::string> SchemeFollow::take(std::string_view current, bool settled, bool unmasking) {
  if (m_scheme.empty()) {
    return std::nullopt;
  }
  if (unmasking) {
    m_sent.clear();
  } else if (current == m_scheme && (settled || m_sent.empty())) {
    m_sent.clear();
    return std::nullopt;
  }
  if (m_sent == m_scheme) {
    return std::nullopt;
  }
  m_sent = m_scheme;
  return m_scheme;
}
