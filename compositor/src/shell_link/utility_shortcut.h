#pragma once

#include <cstdint>
#include <utility>

namespace andromeda {

  enum class UtilityShortcutRole : uint8_t { Settings, Activity, Wallpaper };

  // A presentation reply is not a launch grant. Only the last offer to this exact shell binding
  // survives, and even a declined or stale matching reply spends it. No window or output IDs on the wire.
  class UtilityShortcutOffer {
  public:
    [[nodiscard]] uint32_t offer(const void* owner, UtilityShortcutRole role, uint64_t now) {
      if (++m_next == 0) {
        ++m_next;
      }
      m_offer = {owner, role, m_next, now};
      return m_next;
    }

    [[nodiscard]] bool take(const void* owner, UtilityShortcutRole role, uint32_t serial, uint64_t now) {
      if (!owner || m_offer.owner != owner || m_offer.role != role || serial != m_offer.serial) {
        return false;
      }
      const Offer issued = std::exchange(m_offer, Offer{});
      return now - issued.time <= 750;
    }

    void cancel() { m_offer = {}; }

  private:
    struct Offer {
      const void* owner = nullptr;
      UtilityShortcutRole role = UtilityShortcutRole::Settings;
      uint32_t serial = 0;
      uint64_t time = 0;
    } m_offer;
    uint32_t m_next = 0;
  };

} // namespace andromeda
