#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// One-time grants for shell actions the user's own input started (dsk_shell_v1 user_action / name_token). Pure: the
// caller passes the owner and the time.
namespace andromeda {

  class ActionGrants {
  public:
    static constexpr std::uint64_t kLifetimeMs = 30'000; // the xdg-activation token timeout
    static constexpr std::size_t kMaxOpen = 16;

    // A fresh nonzero id for `owner`, valid once until kLifetimeMs after `nowMs`; the oldest open grant lapses past
    // kMaxOpen.
    std::uint32_t issue(const void* owner, std::uint64_t nowMs);
    // True once for an open grant `id` of `owner` within its lifetime; after any take by its owner the grant is gone.
    // Another owner's take changes nothing, so no client can spend the shell's grant.
    bool take(std::uint32_t id, const void* owner, std::uint64_t nowMs);
    // The owner left: its grants lapse.
    void drop(const void* owner);
    [[nodiscard]] std::size_t open() const { return m_grants.size(); }

  private:
    struct Grant {
      std::uint32_t id = 0;
      const void* owner = nullptr;
      std::uint64_t issuedMs = 0;
    };
    std::vector<Grant> m_grants;
    std::uint32_t m_next = 0;
  };

} // namespace andromeda
