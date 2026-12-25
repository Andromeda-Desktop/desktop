#include "capture/recording_timeline.h"

#include <algorithm>

namespace recording {

  void Timeline::pause(Time at) {
    if (paused()) {
      return;
    }
    const Time earliest = m_gaps.empty() ? m_begin : *m_gaps.back().to;
    m_gaps.push_back({.from = std::max(at, earliest), .to = std::nullopt});
  }

  void Timeline::resume(Time at) {
    if (paused()) {
      m_gaps.back().to = std::max(at, m_gaps.back().from);
    }
  }

  std::optional<Timeline::Time> Timeline::place(Time at) const {
    // One nanosecond of sound at that time follows the same rule.
    const std::vector<Part> parts = cut(at, at + Time(1));
    return parts.empty() ? std::nullopt : std::optional(parts.front().at);
  }

  std::vector<Timeline::Part> Timeline::cut(Time from, Time to) const {
    std::vector<Part> parts;
    Time left = m_begin; // where the current recorded stretch begins
    Time lost = m_begin; // capture time that is not in the video, up to `left`
    const auto keep = [&](Time right) {
      const Time start = std::max(from, left);
      const Time end = std::min(to, right);
      if (start < end) {
        parts.push_back({.from = start, .to = end, .at = start - lost});
      }
    };
    for (const Gap& gap : m_gaps) {
      keep(gap.from);
      if (!gap.to.has_value()) {
        return parts;
      }
      left = *gap.to;
      lost += *gap.to - gap.from;
    }
    keep(Time::max());
    return parts;
  }

  Timeline::Time Timeline::length(Time now) const {
    Time total{};
    for (const Part& part : cut(m_begin, std::max(now, m_begin))) {
      total += part.to - part.from;
    }
    return total;
  }

} // namespace recording
