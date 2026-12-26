#include "page_words.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace viewer {

  namespace {
    constexpr std::size_t kMostSteps = 200;

    std::u32string decoded(const std::string& text) {
      std::u32string out;
      for (std::size_t i = 0; i < text.size();) {
        const auto b = static_cast<unsigned char>(text[i]);
        const std::size_t n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
        char32_t c = n == 1 ? b : b & (0xFFU >> (n + 1));
        for (std::size_t k = 1; k < n && i + k < text.size(); ++k) {
          c = c << 6U | (static_cast<unsigned char>(text[i + k]) & 0x3FU);
        }
        out.push_back(c);
        i += n;
      }
      return out;
    }

    void encode(char32_t c, std::string& out) {
      if (c < 0x80) {
        out.push_back(static_cast<char>(c));
      } else if (c < 0x800) {
        out.push_back(static_cast<char>(0xC0U | c >> 6U));
        out.push_back(static_cast<char>(0x80U | (c & 0x3FU)));
      } else if (c < 0x10000) {
        out.push_back(static_cast<char>(0xE0U | c >> 12U));
        out.push_back(static_cast<char>(0x80U | (c >> 6U & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (c & 0x3FU)));
      } else {
        out.push_back(static_cast<char>(0xF0U | c >> 18U));
        out.push_back(static_cast<char>(0x80U | (c >> 12U & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (c >> 6U & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (c & 0x3FU)));
      }
    }

    bool space(char32_t c) { return c == U' ' || c == U'\n' || c == U'\t' || c == 0xA0 || c == 0x2028; }

    bool sign(char32_t c) {
      return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E)
          || (c >= 0x2010 && c <= 0x2027) || c == 0x0964 || c == 0x0965;
    }

    // A mark that belongs to the letter before it.
    bool joins(char32_t c) {
      return (c >= 0x300 && c <= 0x36F) || (c >= 0x591 && c <= 0x5C7) || (c >= 0x64B && c <= 0x65F) || c == 0x670
          || (c >= 0x900 && c <= 0x903) || (c >= 0x93A && c <= 0x94F && c != 0x93D) || (c >= 0x962 && c <= 0x963) || c == 0x200D
          || c == 0x200C || (c >= 0xFE00 && c <= 0xFE0F);
    }

    template <typename T>
    std::optional<T> read(std::span<const std::uint8_t>& bytes) {
      if (bytes.size() < sizeof(T)) {
        return std::nullopt;
      }
      T out{};
      std::memcpy(&out, bytes.data(), sizeof(T));
      bytes = bytes.subspan(sizeof(T));
      return out;
    }

    void put(std::vector<std::uint8_t>& out, std::uint32_t v) {
      const std::size_t at = out.size();
      out.resize(at + 4);
      std::memcpy(out.data() + at, &v, 4);
    }

    float dot(annot::Point a, annot::Point b) { return a.x * b.x + a.y * b.y; }
  } // namespace

  std::optional<WordPlaces> readPlaces(std::span<const std::uint8_t>& bytes) {
    WordPlaces out;
    const auto box = read<RectF>(bytes);
    const auto touched = read<RectF>(bytes);
    const auto standIn = read<std::uint32_t>(bytes);
    const auto count = read<std::uint32_t>(bytes);
    constexpr std::size_t kStop = 4 + 4 * sizeof(float);
    if (!box || !touched || !standIn || !count || bytes.size() / kStop < *count) {
      return std::nullopt;
    }
    out.box = *box;
    out.touched = *touched;
    out.standIn = *standIn != 0;
    out.stops.reserve(*count);
    for (std::uint32_t i = 0; i < *count; ++i) {
      const std::uint32_t at = read<std::uint32_t>(bytes).value_or(0);
      const annot::Point foot = read<annot::Point>(bytes).value_or(annot::Point{});
      const annot::Point head = read<annot::Point>(bytes).value_or(annot::Point{});
      out.stops.push_back({.at = at, .foot = foot, .head = head});
    }
    return out;
  }

  std::optional<WordBlock> readWords(std::span<const std::uint8_t> bytes) {
    WordBlock out;
    auto places = readPlaces(bytes);
    const auto align = read<std::uint32_t>(bytes);
    const auto count = read<std::uint32_t>(bytes);
    if (!places || !align || !count) {
      return std::nullopt;
    }
    out.places = std::move(*places);
    out.align = static_cast<WordAlign>(std::min(*align, 3U));
    for (std::uint32_t i = 0; i < *count; ++i) {
      const auto letters = read<float>(bytes);
      const auto rgb = read<std::uint32_t>(bytes);
      const auto font = read<std::uint32_t>(bytes);
      const auto flags = read<std::uint32_t>(bytes);
      const auto family = read<std::uint32_t>(bytes);
      if (!family || *family > bytes.size() || !std::isfinite(*letters)) {
        return std::nullopt;
      }
      const annot::Look look{.size = *letters, .rgb = *rgb & 0xFFFFFF, .font = *font, .bold = (*flags & 1) != 0, .italic = (*flags & 2) != 0,
                             .family = {bytes.begin(), bytes.begin() + *family}};
      bytes = bytes.subspan(*family);
      const auto under = read<std::uint32_t>(bytes);
      const auto size = read<std::uint32_t>(bytes);
      if (!under || !size || *size > bytes.size()) {
        return std::nullopt;
      }
      const auto text = bytes.first(*size);
      out.pieces.push_back({.text = {text.begin(), text.end()}, .look = look, .under = *under != 0});
      bytes = bytes.subspan(*size);
    }
    for (std::uint32_t i = read<std::uint32_t>(bytes).value_or(0); i > 0; --i) {
      const auto id = read<std::uint32_t>(bytes);
      const auto size = read<std::uint32_t>(bytes);
      if (!id || !size || *size > bytes.size()) {
        break;
      }
      const auto name = bytes.first(*size);
      out.fonts[*id] = {name.begin(), name.end()};
      bytes = bytes.subspan(*size);
    }
    return out;
  }

  PageWords::PageWords(const std::vector<WordPiece>& pieces, WordAlign align) {
    for (const WordPiece& piece : pieces) {
      const std::uint16_t look = lookIndex(piece.look);
      for (const char32_t c : decoded(piece.text)) {
        m_letters.push_back({.c = c, .look = look, .under = piece.under});
      }
    }
    m_state = {.letters = m_letters, .align = align};
    if (!pieces.empty()) {
      m_next = pieces.front().look;
    }
  }

  std::uint16_t PageWords::lookIndex(const annot::Look& look) {
    if (const auto it = std::ranges::find(m_looks, look); it != m_looks.end()) {
      return static_cast<std::uint16_t>(it - m_looks.begin());
    }
    m_looks.push_back(look);
    return static_cast<std::uint16_t>(m_looks.size() - 1);
  }

  std::vector<WordPiece> PageWords::pieces() const {
    std::vector<WordPiece> out;
    const Letter* last = nullptr;
    for (const Letter& letter : m_letters) {
      if (last == nullptr || last->look != letter.look || last->under != letter.under) {
        out.push_back({.text = {}, .look = m_looks[letter.look], .under = letter.under});
      }
      encode(letter.c, out.back().text);
      last = &letter;
    }
    return out;
  }

  std::vector<std::uint8_t> PageWords::body() const {
    std::vector<std::uint8_t> out;
    const std::vector<WordPiece> all = pieces();
    put(out, static_cast<std::uint32_t>(m_state.align));
    put(out, static_cast<std::uint32_t>(all.size()));
    for (const WordPiece& piece : all) {
      const std::vector<std::uint8_t> look = annot::lookBytes(piece.look);
      out.insert(out.end(), look.begin(), look.end());
      put(out, piece.under ? 1 : 0);
      put(out, static_cast<std::uint32_t>(piece.text.size()));
      out.insert(out.end(), piece.text.begin(), piece.text.end());
    }
    return out;
  }

  std::string PageWords::text(std::size_t a, std::size_t z) const {
    std::string out;
    for (std::size_t i = a; i < std::min(z, m_letters.size()); ++i) {
      encode(m_letters[i].c, out);
    }
    return out;
  }

  bool PageWords::changed() const { return m_letters != m_state.letters || !m_undo.empty(); }

  // Changes and the way back.

  void PageWords::keepState(bool typing) {
    if (!(typing && m_typing && !m_undo.empty())) {
      m_undo.push_back(state());
      if (m_undo.size() > kMostSteps) {
        m_undo.erase(m_undo.begin());
      }
    }
    m_redo.clear();
    m_typing = typing;
    m_goal.reset();
  }

  void PageWords::take(State&& state) {
    m_letters = std::move(state.letters);
    m_caret = state.caret;
    m_anchor = state.anchor;
    m_state.align = state.align;
    m_typing = false;
    m_goal.reset();
  }

  PageWords::State PageWords::state() const { return {.letters = m_letters, .caret = m_caret, .anchor = m_anchor, .align = m_state.align}; }

  void PageWords::restore(State state) {
    m_preview = 0;
    while (!m_undo.empty() && m_undo.back().letters == state.letters && m_undo.back().align == state.align) {
      m_undo.pop_back();
    }
    m_redo.clear();
    take(std::move(state));
  }

  bool PageWords::trim() {
    std::size_t end = m_letters.size();
    for (std::size_t i = end; i > 0 && space(m_letters[i - 1].c); --i) {
      if (m_letters[i - 1].c == U'\n' || m_letters[i - 1].c == 0x2028) {
        end = i - 1;
      }
    }
    if (end == m_letters.size() || end == 0) {
      return false;
    }
    m_letters.resize(end);
    m_caret = std::min(m_caret, end);
    m_anchor = std::min(m_anchor, end);
    return true;
  }

  bool PageWords::undo() {
    preview({});
    if (m_undo.empty()) {
      return false;
    }
    m_redo.push_back(state());
    State last = std::move(m_undo.back());
    m_undo.pop_back();
    take(std::move(last));
    return true;
  }

  bool PageWords::redo() {
    preview({});
    if (m_redo.empty()) {
      return false;
    }
    m_undo.push_back(state());
    State last = std::move(m_redo.back());
    m_redo.pop_back();
    take(std::move(last));
    return true;
  }

  void PageWords::eraseRange(std::size_t a, std::size_t z) {
    if (a < z) {
      if (a == 0 && z == m_letters.size()) {
        m_next = m_looks[m_letters.front().look];
        m_nextUnder = m_letters.front().under;
      }
      m_letters.erase(m_letters.begin() + static_cast<std::ptrdiff_t>(a), m_letters.begin() + static_cast<std::ptrdiff_t>(z));
    }
    m_caret = m_anchor = a;
  }

  annot::Look PageWords::look() const {
    if (m_letters.empty()) {
      return m_next;
    }
    // Typed letters go on like the one before; at the start of a word like that word.
    std::size_t i = selected() ? from() : m_caret > 0 ? m_caret - 1 : 0;
    if (!selected() && m_caret < m_letters.size() && space(m_letters[i].c) && !space(m_letters[m_caret].c)) {
      i = m_caret;
    }
    return m_looks[m_letters[std::min(i, m_letters.size() - 1)].look];
  }

  bool PageWords::under() const {
    if (m_letters.empty()) {
      return m_nextUnder;
    }
    const std::size_t i = selected() ? from() : m_caret > 0 ? m_caret - 1 : 0;
    return m_letters[std::min(i, m_letters.size() - 1)].under;
  }

  void PageWords::insert(const std::string& text) {
    preview({});
    const std::u32string all = decoded(text);
    if (all.empty()) {
      return;
    }
    // A word at a time comes back with undo.
    const bool typing = all.size() == 1 && !selected() && !space(all.front());
    keepState(typing);
    const std::uint16_t look = lookIndex(this->look());
    const bool under = this->under();
    eraseRange(from(), to());
    std::vector<Letter> letters;
    for (const char32_t c : all) {
      if (c == U'\r' || (c < 0x20 && c != U'\n' && c != U'\t')) {
        continue;
      }
      letters.push_back({.c = c == U'\t' ? U' ' : c, .look = look, .under = under});
    }
    m_letters.insert(m_letters.begin() + static_cast<std::ptrdiff_t>(m_caret), letters.begin(), letters.end());
    m_caret = m_anchor = m_caret + letters.size();
    m_typing = typing || (all.size() == 1 && space(all.front()));
  }

  void PageWords::preview(const std::string& text) {
    if (m_preview > 0) {
      eraseRange(m_caret - m_preview, m_caret);
      m_preview = 0;
    }
    const std::u32string all = decoded(text);
    if (all.empty()) {
      return;
    }
    if (selected()) {
      keepState(false);
    }
    const std::uint16_t look = lookIndex(this->look());
    eraseRange(from(), to());
    for (const char32_t c : all) {
      m_letters.insert(m_letters.begin() + static_cast<std::ptrdiff_t>(m_caret), {.c = c, .look = look, .under = true});
      ++m_caret;
    }
    m_anchor = m_caret;
    m_preview = all.size();
  }

  std::size_t PageWords::wordFrom(std::size_t at, bool left) const {
    const auto kind = [&](std::size_t i) { return space(m_letters[i].c) ? 0 : sign(m_letters[i].c) ? 1 : 2; };
    if (left) {
      while (at > 0 && kind(at - 1) == 0) {
        --at;
      }
      if (at > 0) {
        const int k = kind(at - 1);
        while (at > 0 && kind(at - 1) == k) {
          --at;
        }
      }
      return at;
    }
    if (at < m_letters.size() && kind(at) != 0) {
      const int k = kind(at);
      while (at < m_letters.size() && kind(at) == k) {
        ++at;
      }
    }
    while (at < m_letters.size() && kind(at) == 0) {
      ++at;
    }
    return at;
  }

  void PageWords::erase(bool back, Step step) {
    preview({});
    if (selected()) {
      keepState(false);
      eraseRange(from(), to());
      return;
    }
    std::size_t other = m_caret;
    if (step == Step::Word) {
      other = wordFrom(m_caret, back);
    } else if (back && m_caret > 0) {
      other = m_caret - 1; // a sign over a letter goes by itself
    } else if (!back && m_caret < m_letters.size()) {
      other = m_caret + 1;
      while (other < m_letters.size() && joins(m_letters[other].c)) {
        ++other;
      }
    }
    if (other == m_caret) {
      return;
    }
    keepState(step == Step::Letter);
    eraseRange(std::min(m_caret, other), std::max(m_caret, other));
    m_typing = step == Step::Letter;
  }

  void PageWords::setAlign(WordAlign align) {
    if (align != m_state.align) {
      keepState(false);
      m_state.align = align;
    }
  }

  // Places.

  PageWords::Axes PageWords::axes() const {
    for (const CaretStop& stop : m_places.stops) {
      const float x = stop.foot.x - stop.head.x;
      const float y = stop.foot.y - stop.head.y;
      const float long_ = std::hypot(x, y);
      if (long_ > 0.1F) {
        const annot::Point down{.x = x / long_, .y = y / long_};
        return {.along = {.x = down.y, .y = -down.x}, .down = down};
      }
    }
    return {};
  }

  std::vector<std::pair<std::size_t, std::size_t>> PageWords::lines() const {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    const Axes a = axes();
    const auto& stops = m_places.stops;
    for (std::size_t i = 0; i < stops.size(); ++i) {
      if (!out.empty()) {
        const CaretStop& last = stops[out.back().second];
        const float tall = std::max(1.0F, dot(last.foot, a.down) - dot(last.head, a.down));
        if (std::abs(dot(stops[i].foot, a.down) - dot(last.foot, a.down)) < 0.5F * tall) {
          out.back().second = i;
          continue;
        }
      }
      out.emplace_back(i, i);
    }
    return out;
  }

  std::size_t PageWords::stopOf(std::size_t at) const {
    const auto& stops = m_places.stops;
    const auto it = std::ranges::upper_bound(stops, at, {}, &CaretStop::at);
    return it == stops.begin() ? 0 : static_cast<std::size_t>(it - stops.begin()) - 1;
  }

  std::optional<CaretStop> PageWords::placeOf(std::size_t at) const {
    return m_places.stops.empty() ? std::nullopt : std::optional(m_places.stops[stopOf(at)]);
  }

  std::optional<CaretStop> PageWords::caretPlace() const { return placeOf(m_caret); }

  void PageWords::move(bool left, Step step, bool keep) {
    preview({});
    m_typing = false;
    m_goal.reset();
    if (step == Step::All) {
      m_caret = left ? 0 : m_letters.size();
    } else if (!keep && selected() && step == Step::Letter) {
      m_caret = left ? from() : to();
    } else if (step == Step::Word) {
      m_caret = wordFrom(m_caret, left);
    } else if (const auto& stops = m_places.stops; !stops.empty()) {
      const std::size_t now = stopOf(m_caret);
      const Axes a = axes();
      if (step == Step::Line) {
        for (const auto& [first, last] : lines()) {
          if (now >= first && now <= last) {
            // A line that goes on in the next one ends before the space there.
            std::size_t end = last;
            m_caret = stops[left ? first : end].at;
            break;
          }
        }
      } else {
        const auto x = [&](std::size_t i) { return dot(stops[i].foot, a.along); };
        const auto same = [&](std::size_t i) {
          return std::abs(dot(stops[i].foot, a.down) - dot(stops[now].foot, a.down)) < 1.0F;
        };
        // Words that run from right to left: the arrow goes the way it points.
        bool back = left;
        if (now + 1 < stops.size() && same(now + 1) && x(now + 1) < x(now) - 0.01F) {
          back = !left;
        } else if (now > 0 && same(now - 1) && x(now - 1) > x(now) + 0.01F) {
          back = !left;
        }
        if (back) {
          m_caret = m_caret > stops[now].at ? stops[now].at : now > 0 ? stops[now - 1].at : 0;
        } else {
          m_caret = now + 1 < stops.size() ? stops[now + 1].at : m_letters.size();
        }
      }
    }
    m_caret = std::min(m_caret, m_letters.size());
    if (!keep) {
      m_anchor = m_caret;
    }
  }

  void PageWords::moveLine(bool up, bool keep) {
    preview({});
    m_typing = false;
    const auto& stops = m_places.stops;
    if (stops.empty()) {
      return;
    }
    const Axes a = axes();
    const auto all = lines();
    const std::size_t now = stopOf(m_caret);
    const float x = m_goal.value_or(dot(stops[now].foot, a.along));
    std::size_t line = 0;
    while (line + 1 < all.size() && all[line].second < now) {
      ++line;
    }
    if ((up && line == 0) || (!up && line + 1 == all.size())) {
      m_caret = up ? 0 : m_letters.size();
    } else {
      const auto [first, last] = all[up ? line - 1 : line + 1];
      std::size_t best = first;
      for (std::size_t i = first; i <= last; ++i) {
        if (std::abs(dot(stops[i].foot, a.along) - x) < std::abs(dot(stops[best].foot, a.along) - x)) {
          best = i;
        }
      }
      m_caret = stops[best].at;
    }
    m_goal = x;
    if (!keep) {
      m_anchor = m_caret;
    }
  }

  void PageWords::moveTo(annot::Point at, bool keep) {
    preview({});
    m_typing = false;
    m_goal.reset();
    const auto& stops = m_places.stops;
    if (stops.empty()) {
      return;
    }
    const Axes a = axes();
    const float x = dot(at, a.along);
    const float y = dot(at, a.down);
    std::size_t best = 0;
    float least = 1e9F;
    for (std::size_t i = 0; i < stops.size(); ++i) {
      const float top = dot(stops[i].head, a.down);
      const float foot = dot(stops[i].foot, a.down);
      // Which line comes first, then how far along it.
      const float off = std::max({0.0F, top - y, y - foot});
      const float away = off * 1000.0F + std::abs(dot(stops[i].foot, a.along) - x);
      if (away < least) {
        least = away;
        best = i;
      }
    }
    m_caret = std::min(stops[best].at, m_letters.size());
    if (!keep) {
      m_anchor = m_caret;
    }
  }

  void PageWords::selectWord() {
    std::size_t a = m_caret;
    std::size_t z = m_caret;
    const auto letter = [&](std::size_t i) { return !space(m_letters[i].c) && !sign(m_letters[i].c); };
    while (a > 0 && letter(a - 1)) {
      --a;
    }
    while (z < m_letters.size() && letter(z)) {
      ++z;
    }
    m_anchor = a;
    m_caret = z;
  }

  void PageWords::selectLine() {
    const std::size_t now = stopOf(m_caret);
    for (const auto& [first, last] : lines()) {
      if (now >= first && now <= last) {
        m_anchor = m_places.stops[first].at;
        m_caret = std::min(m_places.stops[last].at, m_letters.size());
        return;
      }
    }
  }

  void PageWords::selectAll() {
    preview({});
    m_anchor = 0;
    m_caret = m_letters.size();
  }

  std::vector<RectF> PageWords::selection() const {
    std::vector<RectF> out;
    if (!selected()) {
      return out;
    }
    const auto& stops = m_places.stops;
    for (const auto& [first, last] : lines()) {
      std::optional<RectF> box;
      for (std::size_t i = first; i <= last; ++i) {
        if (stops[i].at < from() || stops[i].at > to()) {
          continue;
        }
        const auto [ax, bx] = std::minmax(stops[i].foot.x, stops[i].head.x);
        const auto [ay, by] = std::minmax(stops[i].foot.y, stops[i].head.y);
        box = box ? RectF{std::min(box->x0, ax), std::min(box->y0, ay), std::max(box->x1, bx), std::max(box->y1, by)} : RectF{ax, ay, bx, by};
      }
      if (box && (box->x1 - box->x0 > 0.1F && box->y1 - box->y0 > 0.1F)) {
        out.push_back(*box);
      }
    }
    return out;
  }

} // namespace viewer
