#pragma once

#include <chrono>
#include <optional>
#include <vector>

// Takes the pauses out of a recording. Picture and sound are placed by the same rule from the time they were captured,
// so they stay together after any number of pauses, also when a buffer from before a pause arrives late.
//
// Not thread safe: the recorder guards it, since the capture threads place buffers while the main thread pauses.
namespace recording {

  class Timeline {
  public:
    using Time = std::chrono::nanoseconds;

    // The time that is second 0 of the video.
    explicit Timeline(Time begin) : m_begin(begin) {}

    // Times that go back are taken as the last one: nothing already placed moves.
    void pause(Time at);
    void resume(Time at);
    [[nodiscard]] bool paused() const { return !m_gaps.empty() && !m_gaps.back().to.has_value(); }

    // Where a picture captured at `at` goes in the video; nothing while paused or before the begin.
    [[nodiscard]] std::optional<Time> place(Time at) const;

    // The part of captured sound [from, to) that is kept.
    struct Part {
      Time from; // captured
      Time to;
      Time at; // in the video
      bool operator==(const Part&) const = default;
    };
    // In order, without a gap or an overlap in the video between parts of sound that was captured without one.
    [[nodiscard]] std::vector<Part> cut(Time from, Time to) const;

    // The length of the video at `now`.
    [[nodiscard]] Time length(Time now) const;

  private:
    struct Gap {
      Time from;
      std::optional<Time> to; // nothing: still paused
    };
    Time m_begin;
    std::vector<Gap> m_gaps;
  };

} // namespace recording
