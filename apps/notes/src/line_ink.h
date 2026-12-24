#pragma once

#include "notes/note.h"
#include "ui/palette.h"

#include <chrono>
#include <string>

class Box;
class Glyph;
class Label;
class Renderer;

// How a line's check, time chip and highlight look, on a note's page and on the cards of Key Points.
namespace notes {

  // "16:00", "Today", "Fri", "3 Jan" or "3 Jan 09:30".
  [[nodiscard]] std::string timeText(const desk::notes::When& when, std::chrono::year_month_day today);

  [[nodiscard]] float chipWidth(Renderer& renderer, const std::string& text, float scale);
  // The chip's back and words, `width` wide; the caller places them.
  void paintChip(Renderer& renderer, Box& back, Label& label, const std::string& text, bool due, float width, float scale);
  // The check's ring and tick, componentCheckSize wide, the tick placed in the ring's frame.
  void paintCheck(Renderer& renderer, Box& ring, Glyph& tick, bool done, float scale);
  [[nodiscard]] ColorSpec highlightFill();

} // namespace notes
