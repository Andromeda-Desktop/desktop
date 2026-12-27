#pragma once

#include "cut_view.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Writes parts of videos, one after another, into a new file. A picture that a part keeps is copied as it is: only the
// ones between a cut and the next place where the stream begins anew are made again, in high quality. Nothing outside of
// the parts is in the new file. Sound is made again throughout, so that a cut is where it was put and has no click.
// A video that is only turned is copied too, with a note of how to hold it, where players go by that note. One that is
// cropped is made again: what was left out must not stay hidden in the file.
namespace video_cut {

  struct Part {
    std::filesystem::path file;
    double from = 0.0; // seconds in the file; the picture shown at `to` is the first one left out
    double to = 0.0;
    View view;
    bool operator==(const Part&) const = default;
  };

  enum class Error : std::uint8_t { None, Stopped, Unreadable, NoEncoder, NoRoom, Failed };

  struct Result {
    Error error = Error::None;
    std::string detail;  // for the log
    double copied = 0.0; // seconds of the picture that are as they were
    double made = 0.0;   // seconds that were made again
  };

  // Blocking, for a worker. `progress` gets 0 to 1 on that thread. The file at `to` is replaced once all of the new one is
  // written; until then it grows beside it under another name.
  [[nodiscard]] Result write(const std::vector<Part>& parts, const std::filesystem::path& to,
                             const std::function<void(double)>& progress, const std::atomic<bool>& stop);

  // The name of the copy's kind: the one of the first part's file where that can hold any picture and sound, else .mp4.
  [[nodiscard]] std::string extensionFor(const std::filesystem::path& first);

  // The times at which the pictures around `at` are shown: a cut stands on one of them. `at` itself when there is none.
  [[nodiscard]] double nearestPicture(const std::filesystem::path& file, double at);

  // The time of the picture after the one at `at`, or of the one before it; `at` itself when there is none.
  [[nodiscard]] double nextPicture(const std::filesystem::path& file, double at, bool forward);

  struct Facts {
    double length = 0.0; // seconds; 0: not a video that can be cut
    int width = 0;       // as it is seen: turned, and with the shape of its pixels
    int height = 0;
    int storedWidth = 0;
    int storedHeight = 0;
    int storedTurns = 0; // quarters clockwise that the file asks for
  };
  [[nodiscard]] Facts look(const std::filesystem::path& file);

  struct Picture {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels; // RGBA; empty when there is none
  };
  // Small pictures of a view for a strip, one for each of `times`, which rise. One may be `slack` seconds early: a place that is
  // quick to get at.
  [[nodiscard]] std::vector<Picture> pictures(const std::filesystem::path& file, const View& view, const std::vector<double>& times,
                                              double slack, int width, int height, const std::atomic<bool>& stop);

} // namespace video_cut
