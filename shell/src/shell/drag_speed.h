#pragma once

#include <chrono>
#include <deque>

// The speed a dragged thing leaves the hand with (rulebook 7.7): the least-squares slope of its positions over the last
// 100 ms, so equal flicks end equally whatever the last two samples were.
class DragSpeed {
public:
  using Time = std::chrono::steady_clock::time_point;

  void reset() noexcept { m_samples.clear(); }

  void push(float position, Time now) {
    m_samples.push_back({now, position});
    while (now - m_samples.front().at > kWindow) {
      m_samples.pop_front();
    }
  }

  // The last time the thing moved; only after a push().
  [[nodiscard]] Time lastAt() const { return m_samples.back().at; }
  [[nodiscard]] bool empty() const noexcept { return m_samples.empty(); }

  // Px per ms at `now`; 0 when it has rested since.
  [[nodiscard]] float at(Time now) const {
    double count = 0.0;
    double meanT = 0.0;
    double meanP = 0.0;
    for (const Sample& sample : m_samples) {
      if (now - sample.at <= kWindow) {
        ++count;
        meanT += ms(sample.at - now);
        meanP += static_cast<double>(sample.position);
      }
    }
    if (count < 2.0) {
      return 0.0F;
    }
    meanT /= count;
    meanP /= count;
    double covariance = 0.0;
    double variance = 0.0;
    for (const Sample& sample : m_samples) {
      if (now - sample.at <= kWindow) {
        const double t = ms(sample.at - now) - meanT;
        covariance += t * (static_cast<double>(sample.position) - meanP);
        variance += t * t;
      }
    }
    return variance > 0.0 ? static_cast<float>(covariance / variance) : 0.0F;
  }

private:
  struct Sample {
    Time at;
    float position;
  };

  static constexpr std::chrono::milliseconds kWindow{100};

  [[nodiscard]] static double ms(std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

  std::deque<Sample> m_samples;
};
