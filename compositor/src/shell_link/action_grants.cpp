#include "shell_link/action_grants.h"

#include <algorithm>

namespace andromeda {

  std::uint32_t ActionGrants::issue(const void* owner, std::uint64_t nowMs) {
    std::erase_if(m_grants, [nowMs](const Grant& grant) { return nowMs - grant.issuedMs > kLifetimeMs; });
    if (m_grants.size() >= kMaxOpen) {
      m_grants.erase(m_grants.begin());
    }
    if (++m_next == 0) {
      m_next = 1;
    }
    m_grants.push_back({.id = m_next, .owner = owner, .issuedMs = nowMs});
    return m_next;
  }

  bool ActionGrants::take(std::uint32_t id, const void* owner, std::uint64_t nowMs) {
    const auto it = std::ranges::find_if(m_grants, [&](const Grant& grant) { return grant.id == id && grant.owner == owner; });
    if (it == m_grants.end()) {
      return false;
    }
    const bool live = nowMs - it->issuedMs <= kLifetimeMs;
    m_grants.erase(it);
    return live;
  }

  void ActionGrants::drop(const void* owner) {
    std::erase_if(m_grants, [owner](const Grant& grant) { return grant.owner == owner; });
  }

} // namespace andromeda
