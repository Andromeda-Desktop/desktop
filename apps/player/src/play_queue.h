#pragma once

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <string>
#include <vector>

// The order music plays in: an album, a playlist or a list of songs, and the songs the user put in between. mpv's
// playlist follows it. `current` is always the place of the playing song in items().
class PlayQueue {
public:
  struct Item {
    std::string path;
    bool added = false;         // put in by the user: plays before the rest of the list goes on
    std::uint32_t original = 0; // place in the list; only the order of these counts
    bool operator==(const Item&) const = default;
  };

  void start(std::vector<std::string> paths, std::string source);
  void clear() { *this = {}; }

  [[nodiscard]] const std::vector<Item>& items() const noexcept { return m_items; }
  [[nodiscard]] bool empty() const noexcept { return m_items.empty(); }
  [[nodiscard]] const std::string& source() const noexcept { return m_source; } // name of the album or list
  [[nodiscard]] bool shuffled() const noexcept { return m_shuffled; }
  [[nodiscard]] std::vector<std::string> paths() const;
  // The added songs that follow the playing one.
  [[nodiscard]] std::size_t addedAfter(std::size_t current) const;

  // On: the playing song, the added ones, then the others at random. Off: the list's own order, the added songs still
  // next. Returns the new place of the playing song.
  std::size_t shuffle(bool on, std::size_t current, std::mt19937& random);
  // Directly behind the playing song, or behind the songs added before. Returns the place of the first.
  std::size_t playNext(const std::vector<std::string>& paths, std::size_t current);
  std::size_t playLast(const std::vector<std::string>& paths, std::size_t current);
  // The song at `from` goes before the one at `to`, one past the last for the end. Both lie behind the playing one.
  // Between added songs it becomes one of them, behind them a part of the list; where the two meet `added` says it, and
  // without that it stays what it was. False when nothing changes.
  bool move(std::size_t from, std::size_t to, std::size_t current, std::optional<bool> added = std::nullopt);
  bool remove(std::size_t index, std::size_t current);
  void clearAfter(std::size_t current);

  // For the next start. `current` out of range is cut; anything else gives an empty queue.
  [[nodiscard]] nlohmann::json save(std::size_t current) const;
  [[nodiscard]] static PlayQueue load(const nlohmann::json& in, std::size_t& current);
  // One of a newer version loads as none, so its file is kept before another queue takes its place.
  [[nodiscard]] static bool isNewer(const nlohmann::json& in);

private:
  std::size_t insert(const std::vector<std::string>& paths, std::size_t at);
  void number(); // originals from the order of the items

  std::vector<Item> m_items;
  std::string m_source;
  bool m_shuffled = false;
  std::string m_more; // a newer version's keys of the queue that was loaded, as a JSON object
};
