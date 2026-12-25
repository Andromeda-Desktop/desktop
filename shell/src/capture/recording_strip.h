#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Small pictures from along a recording, for the film strip it is shortened with. Read on a thread of its own, and
// delivered on the main thread with pollFd() and dispatch().
class RecordingStrip {
public:
  struct Picture {
    int index = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba; // rows without gaps
  };

  // `count` pictures of `height` pixels, each from the middle of its share of the recording.
  RecordingStrip(std::string file, std::chrono::nanoseconds length, int count, int height);
  // Ends the reading; waits for no picture that is still to come.
  ~RecordingStrip();
  RecordingStrip(const RecordingStrip&) = delete;
  RecordingStrip& operator=(const RecordingStrip&) = delete;

  [[nodiscard]] int pollFd() const;
  [[nodiscard]] std::vector<Picture> dispatch();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
