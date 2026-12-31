#pragma once

#include <cstddef>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>

// Where the desktop icons stand: desktop-icons.json, {output: {file name: [column, row] or [column, row, x, y]}}.
namespace desktop_icon_places {
  struct Slot {
    int column = 0;
    int row = 0;
    bool operator==(const Slot&) const = default;
  };

  struct Places {
    std::map<std::string, Slot> slots;
    std::map<std::string, std::pair<float, float>> freeAt;
  };

  // Places of files that are gone are remembered, up to this many of one output.
  inline constexpr std::size_t kMostPlaces = 2000;
  // Over the limit, drops places of files that are not `present`; the file holds no times, so name order picks them.
  void trim(Places& places, const std::set<std::string>& present);

  [[nodiscard]] Places read(const std::filesystem::path& file, const std::string& output);
  // Replaces the places of `output`; the other outputs and what a newer version wrote stay.
  void write(const std::filesystem::path& file, const std::string& output, const Places& places);
} // namespace desktop_icon_places
