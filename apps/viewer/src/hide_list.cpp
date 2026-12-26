#include "hide_list.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <utility>

namespace viewer {

  namespace {
    float size(const RectF& r) { return std::max(0.0F, r.x1 - r.x0) * std::max(0.0F, r.y1 - r.y0); }

    float shared(const RectF& a, const RectF& b) {
      return size({std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)});
    }

    // Two readings of the same words differ a little at the edges.
    bool alike(const RectF& a, const RectF& b) { return shared(a, b) > 0.5F * std::max(1.0F, std::min(size(a), size(b))); }

    bool same(const HidePlace& a, const HidePlace& b) {
      return a.page == b.page && !a.areas.empty() && !b.areas.empty() && alike(a.areas.front(), b.areas.front());
    }

    void put(std::vector<std::uint8_t>& out, std::uint32_t v) {
      for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
      }
    }
  } // namespace

  std::size_t HideRow::hidden() const {
    return static_cast<std::size_t>(std::ranges::count_if(places, &HidePlace::hidden));
  }

  std::string HideRow::spelled() const {
    const auto it = std::ranges::find_if(places, &HidePlace::spelled);
    return it == places.end() ? std::string{} : it->text;
  }

  std::vector<HidePlace> readFinds(std::size_t page, std::size_t count, std::span<const std::uint8_t> bytes) {
    constexpr std::size_t kHead = 3 * sizeof(std::uint32_t);
    std::vector<HidePlace> out;
    if (count > bytes.size() / kHead) {
      return out;
    }
    std::vector<std::array<std::uint32_t, 3>> heads(count);
    std::memcpy(heads.data(), bytes.data(), count * kHead);
    std::size_t areas = 0;
    std::size_t text = 0;
    for (const auto& [kind, lines, length] : heads) {
      areas += lines;
      text += length;
    }
    if (count * kHead + areas * sizeof(RectF) + text != bytes.size()) {
      return out;
    }
    const std::uint8_t* rects = bytes.data() + count * kHead;
    const auto* said = reinterpret_cast<const char*>(rects + areas * sizeof(RectF));
    for (const auto& [kind, lines, length] : heads) {
      HidePlace place{.page = page, .areas = std::vector<RectF>(lines), .text = std::string(said, length), .kind = kind};
      std::memcpy(place.areas.data(), rects, lines * sizeof(RectF));
      rects += lines * sizeof(RectF);
      said += length;
      if (lines > 0) {
        out.push_back(std::move(place));
      }
    }
    return out;
  }

  std::string wordsToHide(std::string_view text) {
    std::string out;
    for (const char c : text) {
      const bool blank = static_cast<unsigned char>(c) <= ' ';
      if (!blank) {
        out.push_back(c);
      } else if (!out.empty() && out.back() != ' ') {
        out.push_back(' ');
      }
    }
    constexpr std::string_view kAround = " .,;:!?\"'()[]";
    const std::size_t from = out.find_first_not_of(kAround);
    if (from == std::string::npos) {
      return {};
    }
    return out.substr(from, out.find_last_not_of(kAround) - from + 1);
  }

  void HideList::place(HideRow& row, HidePlace find) {
    find.hidden = row.all;
    for (const Box& b : m_before) {
      find.hidden = find.hidden || (b.words && b.page == find.page && alike(b.area, find.areas.front()));
    }
    if (const auto it = std::ranges::find_if(row.places, [&](const HidePlace& p) { return same(p, find); }); it != row.places.end()) {
      find.hidden = find.hidden || it->hidden;
      *it = std::move(find);
      return;
    }
    const auto after = std::ranges::find_if(row.places, [&](const HidePlace& p) { return p.page > find.page; });
    row.places.insert(after, std::move(find));
  }

  bool HideList::addKinds(std::vector<HidePlace> finds) {
    bool names = false;
    for (HidePlace& found : finds) {
      if (found.kind == find::Name || found.kind == find::Capitals) {
        const std::string words = wordsToHide(found.text);
        if (found.kind == find::Capitals && ++m_capitals[words] < 2) {
          continue;
        }
        const auto some = std::ranges::count_if(m_rows, [](const HideRow& r) { return r.what == HideRow::What::Words && !r.asked; });
        const bool known = std::ranges::any_of(m_rows, [&](const HideRow& r) {
          return r.what == HideRow::What::Words && (r.words == words || std::ranges::any_of(r.places, [&](const HidePlace& p) { return p.spelled && p.text == words; }));
        });
        if (!known && !words.empty() && static_cast<std::size_t>(some) < kMostNames) {
          ask(words, false, false);
          names = true;
        }
        continue;
      }
      auto row = std::ranges::find_if(m_rows, [&](const HideRow& r) { return r.what == HideRow::What::Kind && r.kind == found.kind; });
      if (row == m_rows.end()) {
        const auto before = std::ranges::find_if(m_rows, [&](const HideRow& r) {
          return r.what == HideRow::What::Parts || (r.what == HideRow::What::Kind && r.kind > found.kind);
        });
        row = m_rows.insert(before, HideRow{.what = HideRow::What::Kind, .kind = found.kind});
      }
      place(*row, std::move(found));
    }
    return names;
  }

  void HideList::addWords(std::string_view words, std::vector<HidePlace> finds) {
    const std::string name(words);
    const auto rowOf = [&](HideRow::What what) {
      return std::ranges::find_if(m_rows, [&](const HideRow& r) { return r.what == what && r.words == name; });
    };
    if (rowOf(HideRow::What::Words) == m_rows.end()) {
      return;
    }
    for (HidePlace& found : finds) {
      const std::uint32_t kind = std::exchange(found.kind, 0);
      if ((kind & find::Maybe) != 0) {
        auto row = rowOf(HideRow::What::Maybe);
        if (row == m_rows.end()) {
          row = m_rows.insert(rowOf(HideRow::What::Words) + 1, HideRow{.what = HideRow::What::Maybe, .words = name});
        }
        place(*row, std::move(found));
        continue;
      }
      found.spelled = (kind & find::Spelled) != 0;
      if (found.spelled) {
        // The document may have told the same name in both scripts: one row is enough.
        const std::string other = wordsToHide(found.text);
        if (std::ranges::any_of(m_rows, [&](const HideRow& r) {
              return r.what == HideRow::What::Words && !r.asked && r.words == other && other != name && r.hidden() == 0;
            })) {
          dropWords(other);
        }
      }
      place(*rowOf(HideRow::What::Words), std::move(found));
    }
  }

  std::size_t HideList::ask(const std::string& words, bool asked, bool all) {
    auto row = std::ranges::find_if(m_rows, [&](const HideRow& r) { return r.what == HideRow::What::Words && r.words == words; });
    if (row == m_rows.end()) {
      const auto after = std::ranges::find_if(m_rows, [&](const HideRow& r) {
        return r.what > HideRow::What::Maybe || (asked && r.what == HideRow::What::Words && !r.asked);
      });
      row = m_rows.insert(after, HideRow{.words = words, .asked = asked});
    }
    row->asked = row->asked || asked;
    const auto index = static_cast<std::size_t>(row - m_rows.begin());
    if (all) {
      setAll(index, true);
    }
    return index;
  }

  void HideList::hideWords(const std::string& words, std::size_t page, std::vector<RectF> areas) {
    HideRow& row = m_rows[ask(words, true, false)];
    HidePlace now{.page = page, .areas = std::move(areas), .text = words};
    place(row, now);
    for (HidePlace& p : row.places) {
      p.hidden = p.hidden || same(p, now);
    }
  }

  void HideList::hidePart(std::size_t page, const RectF& area) {
    auto row = std::ranges::find(m_rows, HideRow::What::Parts, &HideRow::what);
    if (row == m_rows.end()) {
      row = m_rows.insert(m_rows.end(), HideRow{.what = HideRow::What::Parts});
    }
    row->places.push_back({.page = page, .areas = {area}, .text = {}, .hidden = true});
  }

  void HideList::setAll(std::size_t row, bool hidden) {
    if (row >= m_rows.size()) {
      return;
    }
    HideRow& r = m_rows[row];
    if (r.what == HideRow::What::Parts && !hidden) {
      drop(row);
      return;
    }
    r.all = hidden && r.what != HideRow::What::Parts;
    for (HidePlace& p : r.places) {
      p.hidden = hidden;
    }
  }

  void HideList::toggle(std::size_t row, std::size_t place) {
    if (row >= m_rows.size() || place >= m_rows[row].places.size()) {
      return;
    }
    HideRow& r = m_rows[row];
    if (r.what == HideRow::What::Parts) {
      r.places.erase(r.places.begin() + static_cast<std::ptrdiff_t>(place));
      if (r.places.empty()) {
        drop(row);
      }
      return;
    }
    r.places[place].hidden = !r.places[place].hidden;
    r.all = r.all && r.places[place].hidden;
  }

  void HideList::dropWords(const std::string& words) {
    std::erase_if(m_rows, [&](const HideRow& r) { return r.what <= HideRow::What::Maybe && r.words == words; });
  }

  void HideList::drop(std::size_t row) {
    if (row < m_rows.size() && m_rows[row].what == HideRow::What::Words) {
      dropWords(std::string(m_rows[row].words));
    } else if (row < m_rows.size()) {
      m_rows.erase(m_rows.begin() + static_cast<std::ptrdiff_t>(row));
    }
  }

  void HideList::again() {
    m_before = boxes();
    m_capitals.clear();
    std::erase_if(m_rows, [](const HideRow& r) { return r.what == HideRow::What::Maybe || (r.what == HideRow::What::Kind && !r.all); });
    for (HideRow& r : m_rows) {
      if (r.what != HideRow::What::Parts) {
        r.places.clear();
      }
    }
  }

  std::optional<HideList::At> HideList::at(std::size_t page, float x, float y) const {
    std::optional<At> out;
    float least = 0.0F;
    for (std::size_t r = 0; r < m_rows.size(); ++r) {
      for (std::size_t p = 0; p < m_rows[r].places.size(); ++p) {
        const HidePlace& place = m_rows[r].places[p];
        for (const RectF& a : place.areas) {
          if (place.page != page || x < a.x0 || x > a.x1 || y < a.y0 || y > a.y1) {
            continue;
          }
          // What is hidden comes before what is only found there.
          const float is = size(a) + (place.hidden ? 0.0F : 1e9F);
          if (!out || is < least) {
            out = At{.row = r, .place = p};
            least = is;
          }
        }
      }
    }
    return out;
  }

  std::vector<HideList::Box> HideList::boxes() const {
    std::vector<Box> all;
    for (const HideRow& row : m_rows) {
      for (const HidePlace& place : row.places) {
        for (const RectF& area : place.areas) {
          if (place.hidden) {
            all.push_back({.page = place.page, .area = area, .words = row.what != HideRow::What::Parts});
          }
        }
      }
    }
    std::ranges::stable_sort(all, {}, &Box::page);
    std::vector<Box> out;
    for (auto page = all.begin(); page != all.end();) {
      const auto end = std::ranges::find_if(page, all.end(), [&](const Box& b) { return b.page != page->page; });
      for (auto box = page; box != end; ++box) {
        const float own = size(box->area);
        // Words in a part of the page still go by themselves: the part does not know what else says them.
        const bool covered = std::any_of(page, end, [&](const Box& other) {
          const float larger = size(other.area);
          return &other != &*box && box->words == other.words && (own < larger || (own == larger && &other < &*box))
              && shared(box->area, other.area) > 0.9F * own;
        });
        if (!covered) {
          out.push_back(*box);
        }
      }
      page = end;
    }
    return out;
  }

  std::vector<std::uint8_t> hideBody(const std::vector<HideList::Box>& boxes, std::uint32_t flags) {
    std::vector<std::uint8_t> out;
    out.reserve(4 + boxes.size() * 24);
    put(out, flags);
    for (const HideList::Box& b : boxes) {
      put(out, static_cast<std::uint32_t>(b.page));
      put(out, b.words ? 1 : 0);
      for (const float v : {b.area.x0, b.area.y0, b.area.x1, b.area.y1}) {
        put(out, std::bit_cast<std::uint32_t>(v));
      }
    }
    return out;
  }

} // namespace viewer
