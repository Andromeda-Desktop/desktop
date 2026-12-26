#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace wallpaper {

  // The outputs, by connector, whose wallpaper another source draws, and the plugin runtimes that said so.
  class ExternalOutputs {
  public:
    [[nodiscard]] bool contains(const std::string& connector) const { return m_owners.contains(connector); }

    // Each of these returns whether the answer of contains() changed for an output.
    bool claim(std::uint64_t ownerId, const std::string& connector) {
      const auto [owners, added] = m_owners.try_emplace(connector);
      owners->second.insert(ownerId);
      return added;
    }
    // Whoever claimed it.
    bool giveBack(const std::string& connector) { return m_owners.erase(connector) > 0; }
    // The owner is gone; an output that another one claimed too stays with that one.
    bool release(std::uint64_t ownerId) {
      const auto released = std::erase_if(m_owners, [ownerId](auto& output) {
        return output.second.erase(ownerId) > 0 && output.second.empty();
      });
      return released != 0;
    }

  private:
    std::unordered_map<std::string, std::unordered_set<std::uint64_t>> m_owners;
  };

} // namespace wallpaper
