#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

// The videos somebody began, the last one first: what Home's Keep watching is made of. Where a file starts when it is
// opened again is kept apart from it, in the state's /resume.
class WatchHistory {
public:
  struct Entry {
    std::string path;
    double position = 0.0; // seconds
    double length = 0.0;   // 0: not known
    std::int64_t at = 0;   // when it was last watched, Unix seconds
    bool done = false;     // seen to its end
    bool hidden = false;   // taken out of Keep watching, until it is watched again
    std::string more = {};  // a newer version's keys, as a JSON object
    bool operator==(const Entry&) const = default;
  };
  static constexpr std::size_t kMost = 300;

  [[nodiscard]] static WatchHistory parse(const nlohmann::json& saved);
  [[nodiscard]] nlohmann::json json() const;

  // Takes the place of what was known about its path.
  void note(Entry entry);
  bool forget(std::string_view path);
  // Takes the card of `path` away: its own, or the one that follows from the videos of its folder that were seen.
  void hide(const std::string& path);
  [[nodiscard]] const Entry* find(std::string_view path) const;
  [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return m_entries; }

  // How far from the end a video counts as seen: long ones end with credits.
  [[nodiscard]] static double tail(double length);

private:
  std::vector<Entry> m_entries;
  std::vector<std::string> m_unread; // entries of a form this version cannot read, as JSON
};

// One picture of Keep watching: a video to go on with, or the one after a video that was seen to its end.
struct WatchCard {
  std::string path;
  double position = 0.0;
  double length = 0.0;
  std::string folder; // the name of the folder it is one of; empty in a folder that says nothing about its videos
  bool next = false;
  bool operator==(const WatchCard&) const = default;
};

// The cards for what is on disk now. It looks at files: call it on a worker. `plain` are folders that hold videos of no
// one series, such as Videos and Downloads. `length` reads the length of a file.
[[nodiscard]] std::vector<WatchCard> watchCards(const std::vector<WatchHistory::Entry>& entries,
                                                const std::vector<std::filesystem::path>& plain,
                                                const std::function<double(const std::filesystem::path&)>& length);
