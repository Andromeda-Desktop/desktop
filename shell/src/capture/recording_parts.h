#pragma once

#include <cstdint>
#include <span>
#include <vector>

// Makes the parts of an unfinished recording readable. mp4mux (GStreamer 1.28) can write a part whose last sample has
// neither a size nor a length: when several samples of a track followed each other and the last one stands alone with
// the size of the first. Silence does that all the time, a still picture now and then. ffmpeg, and with it mpv and
// most players, then refuses the whole file. A recording that was ended properly is not affected.
//
// Changes boxes in place and never their size, so nothing in the file moves.
class RecordingParts {
public:
  // Whole boxes on their way to the file. Looks at the header (moov) and at the index of a part (moof) only.
  void complete(std::span<std::uint8_t> written);

private:
  struct Track {
    std::uint32_t id = 0;
    std::uint32_t flags = 0; // what a sample is when nothing else is said about it
  };
  std::vector<Track> m_tracks;

  void header(std::span<std::uint8_t> moov);
  void part(std::span<std::uint8_t> traf) const;
};
