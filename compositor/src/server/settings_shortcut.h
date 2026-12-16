#pragma once

#include <cstdint>
#include <utility>

namespace andromeda {

  // A presentation reply is not a launch grant. Only the last offer to this exact shell binding
  // survives, and even a declined or stale matching reply spends it. No window or output IDs on the wire.
  class SettingsShortcut {
  public:
    [[nodiscard]] uint32_t offer(const void* owner, uint64_t now, uint64_t generation) {
      if (++m_next == 0) {
        ++m_next;
      }
      m_offer = {owner, m_next, now, generation};
      return m_next;
    }

    [[nodiscard]] bool take(const void* owner, uint32_t serial, uint64_t now, uint64_t generation) {
      if (!owner || m_offer.owner != owner || serial != m_offer.serial) {
        return false;
      }
      const Offer issued = std::exchange(m_offer, Offer{});
      return now - issued.time <= 750 && generation == issued.generation;
    }

    void cancel() { m_offer = {}; }

  private:
    struct Offer {
      const void* owner = nullptr;
      uint32_t serial = 0;
      uint64_t time = 0;
      uint64_t generation = 0;
    } m_offer;
    uint32_t m_next = 0;
  };

} // namespace andromeda
