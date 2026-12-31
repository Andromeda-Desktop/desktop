#include "cut_pictures.h"

#include "core/blocking_pool.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
  constexpr std::size_t kAtOnce = 4;  // so that the first ones show soon
  constexpr std::size_t kMost = 240;  // of some 100 KB each

  std::int64_t stampOf(double time) { return std::llround(time * 1000.0); }
} // namespace

const CutPictures::Known* CutPictures::known(const Source& source) const {
  const auto found = std::ranges::find(m_known, source, &Known::source);
  return found != m_known.end() ? &*found : nullptr;
}

CutPictures::Found CutPictures::find(const Source& source, double time) const {
  const Known* of = known(source);
  if (of == nullptr) {
    return {};
  }
  const std::int64_t stamp = stampOf(time);
  const auto& pictures = of->pictures;
  auto best = pictures.lower_bound(stamp);
  if (best == pictures.end() || (best != pictures.begin() && stamp - std::prev(best)->first < best->first - stamp)) {
    if (best == pictures.begin()) {
      return {};
    }
    --best;
  }
  return {.picture = &best->second, .stamp = best->first};
}

void CutPictures::want(std::vector<Wanted> wanted) {
  std::erase_if(wanted, [this](const Wanted& item) {
    const Known* of = known(item.source);
    return of != nullptr && of->pictures.contains(stampOf(item.time));
  });
  m_wanted = std::move(wanted);
  read();
}

void CutPictures::read() {
  if (m_reading || m_wanted.empty()) {
    return;
  }
  const Wanted first = m_wanted.front();
  std::vector<double> times;
  std::erase_if(m_wanted, [&](const Wanted& item) {
    if (times.size() >= kAtOnce || item.source != first.source || item.width != first.width || item.height != first.height) {
      return false;
    }
    times.push_back(item.time);
    return true;
  });
  std::ranges::sort(times);
  m_reading = true;
  BlockingPool::instance().run<std::vector<video_cut::Picture>>(
      first.source.file, m_alive,
      [first, times, stop = m_stop] { return video_cut::pictures(first.source.file, first.source.view, times, first.slack, first.width, first.height, *stop); },
      [this, source = first.source, times](std::vector<video_cut::Picture> pictures) {
        m_reading = false;
        if (m_count + pictures.size() > kMost) {
          m_known.clear(); // what is on the strip is asked for again
          m_count = 0;
        }
        auto of = std::ranges::find(m_known, source, &Known::source);
        if (of == m_known.end()) {
          of = m_known.insert(of, {.source = source});
        }
        for (std::size_t i = 0; i < pictures.size(); ++i) {
          // One that can't be read is kept empty: it isn't asked for again.
          m_count += of->pictures.insert_or_assign(stampOf(times[i]), std::move(pictures[i])).second ? 1 : 0;
        }
        m_changed();
        read();
      });
}
