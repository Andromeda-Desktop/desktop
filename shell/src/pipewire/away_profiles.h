#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

// Switch user: while somebody else is at the screen, this session's sound cards are set to their "off" profile, which
// closes the devices, so the other person's session can open them. Apps play on into nothing and are not touched. The
// cards that were on come back with the profile they had. The names and profiles are kept as text ("profile name" per
// line), so a shell that restarts in between can still bring them back.
class AwayProfiles {
public:
  struct Card {
    std::string_view name; // device.name
    std::int32_t active = -1;
    std::int32_t off = -1;
  };

  [[nodiscard]] bool away() const noexcept { return m_away; }
  void leave() noexcept { m_away = true; }
  void back() noexcept { m_away = false; }
  [[nodiscard]] bool empty() const noexcept { return m_profiles.empty(); }

  // The profile `card` needs now, when it is another one than it has.
  [[nodiscard]] std::optional<std::int32_t> wanted(const Card& card) {
    if (card.name.empty() || card.active < 0 || card.off < 0) {
      return std::nullopt;
    }
    if (m_away) {
      if (card.active == card.off) {
        return std::nullopt;
      }
      m_profiles.insert_or_assign(std::string(card.name), card.active);
      return card.off;
    }
    const auto kept = m_profiles.find(card.name);
    if (kept == m_profiles.end()) {
      return std::nullopt;
    }
    const std::int32_t profile = kept->second;
    m_profiles.erase(kept);
    // Someone picked a profile meanwhile: theirs stays.
    return card.active == card.off ? std::optional{profile} : std::nullopt;
  }

  [[nodiscard]] std::string text() const {
    std::string out;
    for (const auto& [name, profile] : m_profiles) {
      out += std::to_string(profile) + " " + name + "\n";
    }
    return out;
  }

  void read(std::string_view text) {
    while (!text.empty()) {
      const std::size_t end = text.find('\n');
      const std::string_view line = text.substr(0, end);
      text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
      const std::size_t space = line.find(' ');
      std::int32_t profile = 0;
      bool number = space != std::string_view::npos && space > 0 && space < 6;
      for (std::size_t i = 0; number && i < space; ++i) {
        number = line[i] >= '0' && line[i] <= '9';
        profile = profile * 10 + (line[i] - '0');
      }
      if (number && space + 1 < line.size()) {
        m_profiles.insert_or_assign(std::string(line.substr(space + 1)), profile);
      }
    }
  }

private:
  std::map<std::string, std::int32_t, std::less<>> m_profiles;
  bool m_away = false;
};
