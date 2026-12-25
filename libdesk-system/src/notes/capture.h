#pragma once

#include "notes/index.h"
#include "notes/phrase.h"
#include "notes/store.h"

#include <chrono>
#include <ctime>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Quick capture: what was typed becomes lines of a note. The writes block, so they run on a worker thread.
namespace desk::notes {

  // One typed line: its words without the time phrase, and the time.
  struct CaptureLine {
    std::string words;
    std::optional<When> when;
  };

  // The lines of the typed text, without the blank ones around it, a list mark with nothing behind it being blank too;
  // `phrase` is taken out of its line unless nothing else is in it.
  [[nodiscard]] std::vector<CaptureLine> captureLines(std::string_view text, const std::optional<Phrase>& phrase);

  // The note of a day, which says `day: 2026-12-24` in its front matter.
  struct DayNote {
    std::chrono::year_month_day day;
    std::string title; // of the note when it is made
  };

  struct NewNote {};

  // The note of the local day at `now`, titled by the date in `titleFormat` (strftime).
  [[nodiscard]] DayNote dayNoteAt(std::time_t now, std::string_view titleFormat);

  using CaptureTarget = std::variant<std::filesystem::path, DayNote, NewNote>;

  struct Capture {
    CaptureTarget target;
    std::vector<CaptureLine> lines;
    bool keyPoint = true;
  };

  // Writes the lines and names the note. A day without a note gets one; of two, the older one is written. Refused
  // when there is no line.
  [[nodiscard]] std::expected<std::filesystem::path, Failure>
  capture(const Index& index, Store& store, const Capture& what);

} // namespace desk::notes
