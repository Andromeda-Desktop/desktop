#include "play_queue.h"

#include "protocols/json_unknown_keys.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace {
  constexpr int kVersion = 1;

  auto at(std::vector<PlayQueue::Item>& items, std::size_t index) {
    return items.begin() + static_cast<std::ptrdiff_t>(std::min(index, items.size()));
  }

  // JSON holds UTF-8 only, and a file name can be anything.
  bool storable(const std::string& path) {
    try {
      (void)nlohmann::json(path).dump();
      return true;
    } catch (const nlohmann::json::exception&) {
      return false;
    }
  }
} // namespace

void PlayQueue::start(std::vector<std::string> paths, std::string source) {
  m_more.clear();
  m_items.clear();
  m_items.reserve(paths.size());
  for (std::string& path : paths) {
    m_items.push_back({.path = std::move(path)});
  }
  m_source = std::move(source);
  m_shuffled = false;
  number();
}

void PlayQueue::number() {
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    m_items[i].original = static_cast<std::uint32_t>(i);
  }
}

std::vector<std::string> PlayQueue::paths() const {
  std::vector<std::string> out;
  out.reserve(m_items.size());
  for (const Item& item : m_items) {
    out.push_back(item.path);
  }
  return out;
}

std::size_t PlayQueue::addedAfter(std::size_t current) const {
  std::size_t end = current + 1;
  while (end < m_items.size() && m_items[end].added) {
    ++end;
  }
  return end - current - 1;
}

std::size_t PlayQueue::shuffle(bool on, std::size_t current, std::mt19937& random) {
  if (on == m_shuffled || current >= m_items.size()) {
    return current;
  }
  m_shuffled = on;
  const std::size_t added = addedAfter(current);
  std::vector<Item> next(at(m_items, current + 1), at(m_items, current + 1 + added));
  if (on) {
    number();
    std::vector<Item> rest;
    rest.reserve(m_items.size());
    for (std::size_t i = 0; i < m_items.size(); ++i) {
      // An added song that has played is not one of the list: it does not come again.
      if (i != current && !m_items[i].added) {
        rest.push_back(std::move(m_items[i]));
      }
    }
    std::ranges::shuffle(rest, random);
    std::vector<Item> items{std::move(m_items[current])};
    std::ranges::move(next, std::back_inserter(items));
    std::ranges::move(rest, std::back_inserter(items));
    m_items = std::move(items);
    return 0;
  }
  // An added song that plays now stands behind the song of the list that played before it.
  std::size_t anchor = current;
  while (anchor > 0 && m_items[anchor].added) {
    --anchor;
  }
  const Item playing = m_items[current];
  std::uint32_t place = m_items[anchor].added ? 0 : m_items[anchor].original;
  const bool first = m_items[anchor].added; // no song of the list played before
  std::vector<Item> items;
  items.reserve(m_items.size());
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    if (!m_items[i].added) {
      items.push_back(std::move(m_items[i]));
    }
  }
  std::ranges::stable_sort(items, {}, &Item::original);
  std::size_t here = 0;
  if (!first) {
    here = static_cast<std::size_t>(std::ranges::find(items, place, &Item::original) - items.begin());
  }
  if (playing.added) {
    here = first ? 0 : here + 1;
    items.insert(at(items, here), playing);
  }
  items.insert(at(items, here + 1), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
  m_items = std::move(items);
  number();
  return here;
}

std::size_t PlayQueue::insert(const std::vector<std::string>& paths, std::size_t index) {
  std::vector<Item> items;
  for (const std::string& path : paths) {
    items.push_back({.path = path, .added = true});
  }
  const std::size_t place = std::min(index, m_items.size());
  m_items.insert(at(m_items, place), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
  if (!m_shuffled) {
    number();
  }
  return place;
}

std::size_t PlayQueue::playNext(const std::vector<std::string>& paths, std::size_t current) { return insert(paths, current + 1); }

std::size_t PlayQueue::playLast(const std::vector<std::string>& paths, std::size_t current) {
  return insert(paths, current + 1 + addedAfter(current));
}

bool PlayQueue::move(std::size_t from, std::size_t to, std::size_t current, std::optional<bool> added) {
  if (from <= current || to <= current || from >= m_items.size() || to > m_items.size()) {
    return false;
  }
  Item item = std::move(m_items[from]);
  m_items.erase(at(m_items, from));
  const std::size_t place = to > from ? to - 1 : to;
  const std::size_t border = current + 1 + addedAfter(current);
  const bool own = place < border || (place == border && added.value_or(item.added));
  const bool changed = place != from || own != item.added;
  if (m_shuffled && item.added && !own) {
    // It was not in the list: its place there is the end.
    item.original = m_items.empty() ? 0 : std::ranges::max(m_items, {}, &Item::original).original + 1;
  }
  item.added = own;
  m_items.insert(at(m_items, place), std::move(item));
  if (!m_shuffled) {
    number();
  }
  return changed;
}

bool PlayQueue::remove(std::size_t index, std::size_t current) {
  if (index <= current || index >= m_items.size()) {
    return false;
  }
  m_items.erase(at(m_items, index));
  return true;
}

void PlayQueue::clearAfter(std::size_t current) { m_items.erase(at(m_items, current + 1), m_items.end()); }

nlohmann::json PlayQueue::save(std::size_t current) const {
  nlohmann::json out{{"version", kVersion}, {"source", m_source}, {"shuffled", m_shuffled}, {"current", current}};
  auto& items = out["items"] = nlohmann::json::array();
  auto& added = out["added"] = nlohmann::json::array();
  for (std::size_t i = 0; i < m_items.size(); ++i) {
    items.push_back(storable(m_items[i].path) ? m_items[i].path : std::string());
    if (m_items[i].added) {
      added.push_back(i);
    }
  }
  if (m_shuffled) {
    auto& order = out["order"] = nlohmann::json::array();
    for (const Item& item : m_items) {
      order.push_back(item.original);
    }
  }
  return andromeda::withKeys(m_more, std::move(out));
}

bool PlayQueue::isNewer(const nlohmann::json& in) {
  const auto version = in.is_object() ? in.find("version") : in.end();
  return version != in.end() && version->is_number_integer() && version->get<std::int64_t>() > kVersion;
}

PlayQueue PlayQueue::load(const nlohmann::json& in, std::size_t& current) {
  PlayQueue out;
  current = 0;
  try {
    if (!in.is_object() || in.value("version", 0) != kVersion) {
      return out;
    }
    out.start(in.at("items").get<std::vector<std::string>>(), in.value("source", std::string()));
    // "album-gain" is the window's, written beside the queue's own keys.
    out.m_more = andromeda::unknownKeys(
        in, {"version", "source", "shuffled", "current", "items", "added", "order", "album-gain"}
    );
    for (const std::size_t index : in.at("added").get<std::vector<std::size_t>>()) {
      if (index < out.m_items.size()) {
        out.m_items[index].added = true;
      }
    }
    if (in.value("shuffled", false)) {
      const auto order = in.at("order").get<std::vector<std::uint32_t>>();
      if (order.size() == out.m_items.size()) {
        out.m_shuffled = true;
        for (std::size_t i = 0; i < order.size(); ++i) {
          out.m_items[i].original = order[i];
        }
      }
    }
    current = in.value("current", std::size_t{0});
    const auto lost = [](const Item& item) { return item.path.empty(); };
    current -= static_cast<std::size_t>(std::count_if(out.m_items.begin(), at(out.m_items, current), lost));
    std::erase_if(out.m_items, lost);
    current = std::min(current, out.m_items.empty() ? 0 : out.m_items.size() - 1);
  } catch (const nlohmann::json::exception&) {
    out.clear();
    current = 0;
  }
  return out;
}
