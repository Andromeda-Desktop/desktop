#include "chapters.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <utility>

namespace viewer::chapters {

  namespace {
    constexpr std::size_t kRow = 5 * sizeof(std::uint32_t);

    void lift(Chapters& all, std::size_t first, std::size_t last, int by) {
      for (std::size_t i = first; i < last; ++i) {
        all[i].depth = static_cast<std::uint32_t>(std::max(0, static_cast<int>(all[i].depth) + by));
      }
    }
  } // namespace

  std::optional<Chapters> read(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t pages) {
    if (count > bytes.size() / kRow) {
      return std::nullopt;
    }
    std::size_t text = count * kRow;
    Chapters out;
    out.reserve(count);
    for (std::size_t r = 0; r < count; ++r) {
      std::uint32_t v[5];
      std::memcpy(v, bytes.data() + r * kRow, sizeof(v));
      if (v[4] > bytes.size() - text) {
        return std::nullopt;
      }
      Chapter one{.id = v[0], .depth = v[1], .down = std::bit_cast<float>(v[3]),
                  .title = std::string(reinterpret_cast<const char*>(bytes.data()) + text, v[4])};
      if (v[2] < pages) {
        one.page = v[2];
      }
      text += v[4];
      // Never more than a step deeper than the one before it: whatever the file says, it can be shown as a tree.
      one.depth = std::min(one.depth, out.empty() ? 0U : out.back().depth + 1);
      out.push_back(std::move(one));
    }
    return out;
  }

  std::vector<std::uint8_t> bytes(const Chapters& all) {
    std::vector<std::uint8_t> out;
    const auto put = [&](std::uint32_t v) {
      const auto raw = std::bit_cast<std::array<std::uint8_t, 4>>(v);
      out.insert(out.end(), raw.begin(), raw.end());
    };
    put(static_cast<std::uint32_t>(all.size()));
    for (const Chapter& c : all) {
      put(c.id);
      put(c.depth);
      put(c.page ? static_cast<std::uint32_t>(*c.page) : UINT32_MAX);
      put(std::bit_cast<std::uint32_t>(c.down));
      put(static_cast<std::uint32_t>(c.title.size()));
    }
    for (const Chapter& c : all) {
      out.insert(out.end(), c.title.begin(), c.title.end());
    }
    return out;
  }

  std::size_t end(const Chapters& all, std::size_t at) {
    std::size_t next = at + 1;
    while (next < all.size() && all[next].depth > all[at].depth) {
      ++next;
    }
    return next;
  }

  std::optional<std::size_t> over(const Chapters& all, std::size_t at) {
    for (std::size_t i = at; i-- > 0;) {
      if (all[i].depth < all[at].depth) {
        return i;
      }
    }
    return std::nullopt;
  }

  std::optional<std::size_t> at(const Chapters& all, std::size_t page, float down) {
    std::optional<std::size_t> best;
    const auto place = [](const Chapter& c) { return std::pair(*c.page, std::max(0.0F, c.down)); };
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (all[i].page && place(all[i]) <= std::pair(page, down) && (!best || place(all[i]) >= place(all[*best]))) {
        best = i;
      }
    }
    return best;
  }

  bool canMoveIn(const Chapters& all, std::size_t at) {
    return at > 0 && at < all.size() && all[at - 1].depth >= all[at].depth && all[at].depth < kDeepest;
  }

  bool canMoveOut(const Chapters& all, std::size_t at) { return at < all.size() && all[at].depth > 0; }

  bool moveIn(Chapters& all, std::size_t at) {
    if (!canMoveIn(all, at)) {
      return false;
    }
    lift(all, at, end(all, at), 1);
    return true;
  }

  bool moveOut(Chapters& all, std::size_t at) {
    if (!canMoveOut(all, at)) {
      return false;
    }
    lift(all, at, end(all, at), -1);
    return true;
  }

  void remove(Chapters& all, std::size_t at) {
    if (at < all.size()) {
      lift(all, at + 1, end(all, at), -1);
      all.erase(all.begin() + static_cast<std::ptrdiff_t>(at));
    }
  }

  std::size_t add(Chapters& all, Chapter one) {
    const auto before = at(all, one.page.value_or(0), one.down);
    const std::size_t place = before ? *before + 1 : 0;
    // What follows is under the one before it when it is deeper: the new one is the first of those.
    one.depth = before ? std::max(all[*before].depth, place < all.size() ? all[place].depth : 0) : 0;
    all.insert(all.begin() + static_cast<std::ptrdiff_t>(place), std::move(one));
    return place;
  }

  Depths depths(const Chapters& all, std::size_t moving, std::size_t gap) {
    const std::size_t last = moving < all.size() ? end(all, moving) : moving;
    if (gap > moving && gap < last) {
      gap = last;
    }
    // The neighbours that stay.
    std::optional<std::size_t> before;
    if (const std::size_t at = gap == last ? moving : gap; at > 0) {
      before = at - 1;
    }
    const std::size_t after = gap == moving ? last : gap;
    Depths out;
    out.most = before ? std::min(all[*before].depth + 1, kDeepest) : 0;
    out.least = after < all.size() ? std::min(all[after].depth, out.most) : 0;
    return out;
  }

  std::optional<std::size_t> move(Chapters& all, std::size_t from, std::size_t gap, std::uint32_t depth) {
    if (from >= all.size() || gap > all.size()) {
      return std::nullopt;
    }
    const std::size_t last = end(all, from);
    if (gap > from && gap < last) {
      gap = last;
    }
    const auto [least, most] = depths(all, from, gap);
    depth = std::clamp(depth, least, most);
    const bool stays = gap == from || gap == last;
    if (stays && depth == all[from].depth) {
      return std::nullopt;
    }
    lift(all, from, last, static_cast<int>(depth) - static_cast<int>(all[from].depth));
    if (stays) {
      return from;
    }
    const auto it = [&](std::size_t i) { return all.begin() + static_cast<std::ptrdiff_t>(i); };
    if (gap < from) {
      std::rotate(it(gap), it(from), it(last));
      return gap;
    }
    std::rotate(it(from), it(last), it(gap));
    return gap - (last - from);
  }

  std::optional<std::size_t> step(Chapters& all, std::size_t at, bool up) {
    if (at >= all.size()) {
      return std::nullopt;
    }
    const std::uint32_t depth = all[at].depth;
    if (up) {
      for (std::size_t i = at; i-- > 0;) {
        if (all[i].depth <= depth) {
          return all[i].depth == depth ? move(all, at, i, depth) : std::nullopt;
        }
      }
      return std::nullopt;
    }
    const std::size_t next = end(all, at);
    return next < all.size() && all[next].depth == depth ? move(all, at, end(all, next), depth) : std::nullopt;
  }

} // namespace viewer::chapters
