#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

// Writes an animated GIF, one picture at a time, without a library. Only what changed since the last picture is stored,
// and up to 255 different colors in it are kept exactly.
class GifWriter {
public:
  // Takes the next bytes of the file; false ends the writing.
  using Sink = std::function<bool(std::span<const std::uint8_t> bytes)>;

  static constexpr int kMaxSize = 65535;

  // 1 to kMaxSize a side.
  GifWriter(int width, int height, Sink sink);

  // An opaque picture of width x height RGBA pixels that is shown from `at` on. Times go forward; GIF counts in
  // hundredths of a second, and the rounding does not add up. Two pictures in the same two hundredths: the later one
  // is shown. False: the sink refused, or the bytes are not a picture of this size.
  [[nodiscard]] bool add(std::span<const std::uint8_t> rgba, std::chrono::nanoseconds at);
  // Ends the file; the last picture is shown up to `end`.
  [[nodiscard]] bool finish(std::chrono::nanoseconds end);

private:
  struct Box {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
  };

  [[nodiscard]] std::optional<Box> changedBox(std::span<const std::uint8_t> rgba) const;
  [[nodiscard]] bool writePending(std::int64_t untilHundredths);
  void header();
  [[nodiscard]] bool flush();
  void put(std::uint8_t byte) { m_out.push_back(byte); }
  void put16(int value);
  void put(std::span<const std::uint8_t> bytes) { m_out.insert(m_out.end(), bytes.begin(), bytes.end()); }

  int m_width;
  int m_height;
  Sink m_sink;
  bool m_ok = true;
  bool m_started = false;
  std::int64_t m_first = 0;
  // The picture on screen in the file so far, and the one that waits until its end is known.
  std::vector<std::uint8_t> m_shown;
  std::vector<std::uint8_t> m_pending;
  std::int64_t m_pendingAt = 0;
  bool m_hasPending = false;
  bool m_hasShown = false;
  std::vector<std::uint8_t> m_out;
};
