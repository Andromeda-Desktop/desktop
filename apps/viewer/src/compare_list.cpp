#include "compare_list.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace viewer {

  namespace {
    constexpr std::uint32_t kNone = UINT32_MAX;

    struct Reader {
      std::span<const std::uint8_t> bytes;
      bool good = true;

      template <typename T> T take() {
        T out{};
        if (bytes.size() < sizeof(T)) {
          good = false;
          return out;
        }
        std::memcpy(&out, bytes.data(), sizeof(T));
        bytes = bytes.subspan(sizeof(T));
        return out;
      }
      std::string text(std::size_t length) {
        if (length > bytes.size()) {
          good = false;
          return {};
        }
        std::string out(reinterpret_cast<const char*>(bytes.data()), length);
        bytes = bytes.subspan(length);
        return out;
      }
    };

    bool sound(const RectF& r) { return std::isfinite(r.x0) && std::isfinite(r.y0) && std::isfinite(r.x1) && std::isfinite(r.y1); }
  } // namespace

  std::optional<CompareList> CompareList::read(std::uint32_t changes, std::uint32_t lines, std::uint32_t pairs, std::span<const std::uint8_t> bytes) {
    CompareList out;
    Reader in{bytes};
    for (std::uint32_t i = 0; i < changes && in.good; ++i) {
      Difference d;
      d.kind = in.take<std::uint32_t>() == 1 ? Difference::Kind::Moved : Difference::Kind::Words;
      for (std::size_t side = 0; side < 2 && in.good; ++side) {
        const auto count = in.take<std::uint32_t>();
        const auto length = in.take<std::uint32_t>();
        for (std::uint32_t k = 0; k < count && in.good; ++k) {
          const auto page = in.take<std::uint32_t>();
          const auto area = in.take<RectF>();
          in.good = in.good && sound(area);
          d.places[side].push_back({.page = page, .area = area});
        }
        d.said[side] = in.text(length);
      }
      out.m_all.push_back(std::move(d));
    }
    for (std::uint32_t i = 0; i < lines && in.good; ++i) {
      std::array<Spot, 2> line;
      for (Spot& s : line) {
        s.page = in.take<std::uint32_t>();
        s.y = in.take<float>();
      }
      out.m_lines.push_back(line);
    }
    for (std::uint32_t i = 0; i < pairs && in.good; ++i) {
      std::array<std::optional<std::size_t>, 2> pair;
      for (auto& page : pair) {
        const auto v = in.take<std::uint32_t>();
        page = v == kNone ? std::nullopt : std::optional<std::size_t>(v);
      }
      out.m_pairs.push_back(pair);
    }
    if (!in.good || !in.bytes.empty()) {
      return std::nullopt;
    }
    // The helper tells what stands at the edge of all pages last.
    std::ranges::stable_sort(out.m_all, [&](const Difference& a, const Difference& b) { return !(out.spot(b) <= out.spot(a)); });
    return out;
  }

  CompareList::Spot CompareList::spot(const Difference& d) const {
    if (!d.places[1].empty()) {
      return {.page = d.places[1].front().page, .y = d.places[1].front().area.y0};
    }
    if (!d.places[0].empty()) {
      const auto [page, y] = across(0, d.places[0].front().page, d.places[0].front().area.y0);
      return {.page = page, .y = y};
    }
    return {};
  }

  std::size_t CompareList::addLooks(std::size_t pair, std::uint32_t count, std::span<const std::uint8_t> bytes, std::size_t current) {
    if (pair >= m_pairs.size() || bytes.size() != count * 2 * sizeof(RectF)) {
      return current;
    }
    Reader in{bytes};
    for (std::uint32_t i = 0; i < count; ++i) {
      Difference d{.kind = Difference::Kind::Look, .places = {}, .said = {}};
      for (std::size_t side = 0; side < 2; ++side) {
        const auto area = in.take<RectF>();
        if (m_pairs[pair][side] && sound(area) && area.x1 > area.x0 && area.y1 > area.y0) {
          d.places[side].push_back({.page = *m_pairs[pair][side], .area = area});
        }
      }
      if (d.places[0].empty() && d.places[1].empty()) {
        continue;
      }
      const auto at = std::ranges::find_if(m_all, [&, here = spot(d)](const Difference& o) { return !(spot(o) <= here); });
      const auto index = static_cast<std::size_t>(at - m_all.begin());
      m_all.insert(at, std::move(d));
      current += index <= current && m_all.size() > 1 ? 1 : 0;
    }
    return current;
  }

  bool CompareList::upTo(const Difference& d, std::size_t pair) const {
    for (std::size_t i = 0; i <= pair && i < m_pairs.size(); ++i) {
      for (std::size_t side = 0; side < 2; ++side) {
        if (!d.places[side].empty() && m_pairs[i][side] == d.places[side].front().page) {
          return true;
        }
      }
    }
    return false;
  }

  std::pair<std::size_t, float> CompareList::across(std::size_t side, std::size_t page, float y) const {
    const std::size_t other = 1 - side;
    const Spot here{.page = page, .y = y};
    const auto after = std::ranges::partition_point(m_lines, [&](const auto& l) { return l[side] <= here; });
    if (after != m_lines.begin()) {
      const auto& before = *std::prev(after);
      // On from the last line they share, as far as here, but not past the next one.
      if (before[side].page == page) {
        float down = y - before[side].y;
        if (after != m_lines.end() && (*after)[side].page == page && (*after)[other].page == before[other].page) {
          const float mine = (*after)[side].y - before[side].y;
          const float theirs = (*after)[other].y - before[other].y;
          down = mine > 0.0F ? down * theirs / mine : 0.0F;
        }
        return {before[other].page, before[other].y + down};
      }
    }
    if (after != m_lines.end() && (*after)[side].page == page) {
      return {(*after)[other].page, std::max(0.0F, (*after)[other].y - ((*after)[side].y - y))};
    }
    // No line of this page is on the other side: the page beside it, or the one before that has one.
    const auto pair = std::ranges::find_if(m_pairs, [&](const auto& p) { return p[side] == page; });
    for (auto it = pair; it != m_pairs.end();) {
      if ((*it)[other]) {
        return {*(*it)[other], it == pair ? y : 1e6F};
      }
      if (it == m_pairs.begin()) {
        break;
      }
      --it;
    }
    return {0, 0.0F};
  }

} // namespace viewer
