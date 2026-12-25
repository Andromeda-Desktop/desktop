#pragma once

#include "capture/recording_state.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace recording {

  // Caps a GIF at `maxRate` pictures a second. One that comes too early waits for its turn, and a newer one replaces
  // it, so the last change before the screen stands still is always shown.
  class GifFrameGate {
  public:
    explicit GifFrameGate(int maxRate) : m_step(Time(std::chrono::seconds(1)) / maxRate) {}

    template <class Write> bool add(std::span<const std::uint8_t> pixels, Time at, const Write& write) {
      const Time next = m_shownAt.has_value() ? *m_shownAt + m_step : Time::zero();
      if (!m_waiting.empty() && at > next) {
        const bool ok = write(m_waiting, next);
        m_waiting.clear();
        m_shownAt = next;
        return ok && add(pixels, at, write);
      }
      if (at < next) {
        m_waiting.assign(pixels.begin(), pixels.end());
        return true;
      }
      m_waiting.clear();
      m_shownAt = at;
      return write(pixels, at);
    }

    template <class Write> bool finish(Time end, const Write& write) {
      if (!m_waiting.empty() && m_shownAt.has_value()) {
        const Time next = *m_shownAt + m_step;
        const bool ok = next >= end || write(m_waiting, next);
        m_waiting.clear();
        return ok;
      }
      return true;
    }

  private:
    Time m_step;
    std::vector<std::uint8_t> m_waiting;
    std::optional<Time> m_shownAt;
  };

} // namespace recording

// Saves a part of a recording again, as a video or a GIF. The recording itself is only read.
//
// The part is encoded anew: copying it would leave up to two seconds from before it in the file, unseen but there.
// Runs like RecordingPipeline: on the main thread, with pollFd() and dispatch().
class RecordingExport {
public:
  struct Setup {
    recording::Id id = 0;
    std::string from;
    std::string to; // replaced when it exists
    recording::Range range;
    recording::ExportFormat format = recording::ExportFormat::Video;
    // A GIF is made smaller to fit, and shows at most this many pictures a second.
    int gifMaxSize = 960;
    int gifMaxRate = 15;
    // Always on the processor, for tests.
    bool software = false;
  };

  explicit RecordingExport(Setup setup);
  // Ends it; the caller removes an unfinished file.
  ~RecordingExport();
  RecordingExport(const RecordingExport&) = delete;
  RecordingExport& operator=(const RecordingExport&) = delete;

  // An error message, empty when it runs. ExportDone or ExportFailed follows.
  [[nodiscard]] std::string start();
  [[nodiscard]] int pollFd() const;
  [[nodiscard]] std::vector<recording::Event> dispatch();
  [[nodiscard]] const std::string& file() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
