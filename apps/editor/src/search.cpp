#include "search.h"

#include "util/safe_regex.h"

namespace editor {
  namespace {
    constexpr std::size_t kChunk = 1U << 20;
    constexpr std::size_t kContext = 1U << 16;

    std::size_t down(const Snapshot& text, std::size_t at) {
      at = std::min(at, text.size());
      while (!text.boundary(at)) --at;
      return at;
    }

    std::size_t up(const Snapshot& text, std::size_t at) {
      at = std::min(at, text.size());
      while (!text.boundary(at)) ++at;
      return at;
    }

    // Start reading at a line start so anchors and word boundaries see their real neighbours.
    std::size_t contextStart(const Snapshot& text, std::size_t at) {
      const auto line = text.lineStart(text.lineAt(at));
      return at - line <= kContext ? line : up(text, at - kContext);
    }

    std::size_t chunkEnd(const Snapshot& text, std::size_t at, std::size_t to) {
      auto end = up(text, std::min(at + kChunk, to));
      if (end < text.size()) {
        const auto next = text.lineStart(text.lineAt(end) + 1);
        if (next - end <= kContext) end = std::max(end, std::min(next, to));
      }
      return end;
    }

    // One regex per chunk: SafeRegex budgets a whole instance, and a long document must not exhaust it.
    template<class Visit>
    Found matches(const Snapshot& text, const Pattern& pattern, std::size_t begin, std::size_t end, Visit visit) {
      const auto re = SafeRegex::compile(pattern.source, pattern.caseless);
      if (!re) return Found::Limit;
      const auto buffer = text.read(begin, end - begin);
      return re->forEachMatch(buffer, [&](std::size_t a, std::size_t b) { visit(begin + a, begin + b); })
                 ? Found::Hit : Found::Limit;
    }

    // Visits matches starting in [from, to) in order until visit returns true.
    template<class Visit>
    Found forward(const Snapshot& text, const Pattern& pattern, std::size_t from, std::size_t to, const Stop& stop,
                  Visit visit) {
      for (auto at = from; at < to;) {
        if (stop()) return Found::Stopped;
        const auto end = chunkEnd(text, at, to);
        const auto begin = contextStart(text, at);
        bool done = false;
        const auto state = matches(text, pattern, begin, down(text, std::min(text.size(), end + kContext)),
                                   [&](std::size_t a, std::size_t b) {
                                     if (!done && a >= at && a < end) done = visit(a, b);
                                   });
        if (state != Found::Hit) return state;
        if (done) return Found::Hit;
        at = end;
      }
      return Found::None;
    }

    // The last match inside [0, limit) that starts at or after `lowest`.
    Hit backward(const Snapshot& text, const Pattern& pattern, std::size_t lowest, std::size_t limit,
                 const Stop& stop) {
      for (auto end = limit; end > lowest;) {
        if (stop()) return {Found::Stopped, {}};
        const auto first = std::max(lowest, end > kChunk ? end - kChunk : 0);
        auto begin = up(text, first);
        if (begin > end) begin = end;
        const auto lineStart = text.lineStart(text.lineAt(begin));
        if (begin - lineStart <= kContext && lineStart >= lowest) begin = lineStart;
        Hit best;
        const auto state = matches(text, pattern, contextStart(text, begin),
                                   down(text, std::min(limit, end + kContext)), [&](std::size_t a, std::size_t b) {
                                     if (a >= begin && a < end && b <= limit) best = {Found::Hit, {a, b}};
                                   });
        if (state != Found::Hit) return {state, {}};
        if (best.state == Found::Hit) return best;
        end = begin;
      }
      return {};
    }
  }

  Hit findNext(const Snapshot& text, const Pattern& pattern, Selection selected, bool reverse, bool includeSelected,
               const Stop& stop) {
    const auto size = text.size();
    if (reverse) {
      auto hit = backward(text, pattern, 0, down(text, selected.start()), stop);
      if (hit.state != Found::None) return hit;
      return backward(text, pattern, 0, size, stop);
    }
    Hit hit;
    const auto accept = [&](std::size_t a, std::size_t b) {
      if (a < selected.end() && !(includeSelected && a == selected.start() && b == selected.end())) return false;
      hit = {Found::Hit, {a, b}};
      return true;
    };
    const auto from = std::min(includeSelected ? selected.start() : selected.end(), size);
    if (const auto state = forward(text, pattern, from, size, stop, accept); state != Found::None) {
      if (state == Found::Hit) return hit;
      return {state, {}};
    }
    const auto state = forward(text, pattern, 0, std::min(selected.end(), size), stop, [&](std::size_t a, std::size_t b) {
      hit = {Found::Hit, {a, b}};
      return true;
    });
    if (state == Found::Hit) return hit;
    return {state, {}};
  }

  All findAll(const Snapshot& text, const Pattern& pattern, std::size_t limit, const Stop& stop) {
    All all;
    const auto state = forward(text, pattern, 0, text.size(), stop, [&](std::size_t a, std::size_t b) {
      all.ranges.push_back({a, b});
      return all.ranges.size() > limit;
    });
    all.state = state == Found::None && !all.ranges.empty() ? Found::Hit : state;
    return all;
  }

  float heightOf(const Snapshot& text, std::size_t byte) {
    return static_cast<float>(text.lineAt(byte))/static_cast<float>(std::max<std::size_t>(text.lines(),1));
  }

  std::vector<float> scrollMarks(const Snapshot& text, const std::vector<Selection>& ranges) {
    constexpr float kApart=1.0F/400.0F;
    std::vector<float> marks;
    for (const auto& range : ranges) {
      const auto at=heightOf(text,range.start());
      if (marks.empty() || at-marks.back()>=kApart) marks.push_back(at);
    }
    return marks;
  }

  std::size_t ordinal(const std::vector<Selection>& ranges, Selection selected) {
    const auto it = std::ranges::lower_bound(ranges, selected.start(), {}, &Selection::start);
    return it != ranges.end() && it->start() == selected.start() && it->end() == selected.end()
        ? static_cast<std::size_t>(it - ranges.begin()) + 1 : 0;
  }
}
