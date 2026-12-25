#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Which running thing sits in which of a bar's equal, fixed places. A thing keeps its place until it ends, so nothing on
// the bar slides or trades places. A new one takes a place that shows nothing, then one with a resting face, the last
// first. The place under the pointer never changes: the user may be about to press it. Only a call or a recording may take
// the place of something else that runs: the user must be able to end it from the bar.
class LivePlaces {
public:
  struct Place {
    std::string key;    // empty: the place rests
    bool ended = false; // it ended under the pointer and stays until the pointer leaves
    bool operator==(const Place&) const = default;
  };

  // `running`: keys, the most important first. `rests`: per place, whether it has a resting face to show; its size is
  // the number of places. `held`: the place under the pointer. `firm`: that many of the first keys never wait while a
  // later one shows. Returns whether any place or the waiting list changed.
  bool sync(
      std::span<const std::string> running, const std::vector<bool>& rests, std::optional<std::size_t> held,
      std::size_t firm = 0
  ) {
    const std::vector<Place> before = m_places;
    const std::vector<std::string> waitedBefore = m_waiting;
    m_places.resize(rests.size());
    for (std::size_t i = 0; i < m_places.size(); ++i) {
      Place& place = m_places[i];
      if (place.key.empty()) {
        continue;
      }
      place.ended = std::ranges::find(running, place.key) == running.end();
      if (place.ended && held != i) {
        place = {};
      }
    }
    m_waiting.clear();
    for (std::size_t rank = 0; rank < running.size(); ++rank) {
      const std::string& key = running[rank];
      if (std::ranges::find(m_places, key, &Place::key) != m_places.end()) {
        continue;
      }
      if (const auto free = freePlace(rests, held); free.has_value()) {
        m_places[*free] = {.key = key};
      } else if (const auto taken = rank < firm ? leastPlace(running.subspan(firm), held) : std::nullopt; taken.has_value()) {
        m_places[*taken] = {.key = key};
      } else {
        m_waiting.push_back(key);
      }
    }
    return m_places != before || m_waiting != waitedBefore;
  }

  [[nodiscard]] const std::vector<Place>& places() const noexcept { return m_places; }
  // Running things no place is free for.
  [[nodiscard]] const std::vector<std::string>& waiting() const noexcept { return m_waiting; }
  // The place that carries the count of the waiting ones: the last with a running thing.
  [[nodiscard]] std::optional<std::size_t> countPlace() const {
    if (m_waiting.empty()) {
      return std::nullopt;
    }
    for (std::size_t i = m_places.size(); i-- > 0;) {
      if (!m_places[i].key.empty()) {
        return i;
      }
    }
    return std::nullopt;
  }

private:
  // The place of the last of `later` that shows.
  [[nodiscard]] std::optional<std::size_t> leastPlace(
      std::span<const std::string> later, std::optional<std::size_t> held
  ) const {
    for (std::size_t rank = later.size(); rank-- > 0;) {
      const auto place = std::ranges::find(m_places, later[rank], &Place::key);
      if (place != m_places.end() && held != static_cast<std::size_t>(place - m_places.begin())) {
        return static_cast<std::size_t>(place - m_places.begin());
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<std::size_t> freePlace(
      const std::vector<bool>& rests, std::optional<std::size_t> held
  ) const {
    for (std::size_t i = 0; i < m_places.size(); ++i) {
      if (m_places[i].key.empty() && !rests[i] && held != i) {
        return i;
      }
    }
    for (std::size_t i = m_places.size(); i-- > 0;) {
      if (m_places[i].key.empty() && held != i) {
        return i;
      }
    }
    return std::nullopt;
  }

  std::vector<Place> m_places;
  std::vector<std::string> m_waiting;
};
