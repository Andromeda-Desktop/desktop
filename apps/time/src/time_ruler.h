#pragma once

#include "render/scene/node.h"
#include "time_rules.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Box;
class Label;
namespace time_parts {
  class Sheet;
}

// Where an instant stands on a page; logical px.
struct TimeAxis {
  time_rules::Span span;
  float x = 0.0F;
  float width = 0.0F;

  [[nodiscard]] float at(std::int64_t time) const noexcept {
    return x + width * static_cast<float>(static_cast<double>(time - span.from) / static_cast<double>(span.length()));
  }
  [[nodiscard]] std::int64_t timeAt(float place) const noexcept {
    return span.from
        + static_cast<std::int64_t>(static_cast<double>((place - x) / width) * static_cast<double>(span.length()));
  }
  [[nodiscard]] float hour() const noexcept {
    return width * static_cast<float>(time_rules::kHour) / static_cast<float>(span.length());
  }
  // Hours between two numbers, so that they stand `least` px apart.
  [[nodiscard]] int every(float least) const noexcept;
};

// One clock as a ruler: tall black marks while someone there is awake, short
// grey ones while they sleep, and the hours. A window of time on it is blue;
// its marks and numbers change in place.
class TimeMarks {
public:
  struct Style {
    float top = 0.0F;     // of the tallest mark
    float tall = 24.0F;   // on the hour
    float mid = 15.0F;    // between two hours
    float low = 6.0F;     // asleep
    float mark = 2.0F;    // the width
    float number = 14.0F; // from the foot of the marks to the middle of the numbers
    std::int64_t step = 15 * time_rules::kMinute;
    int every = 2; // hours between numbers
  };

  TimeMarks() = default;
  // `now`: numbers keep clear of the line there; 0: no line.
  TimeMarks(
      time_parts::Sheet& sheet, const TimeAxis& axis, const time_rules::City& city, const Style& style, std::int64_t now
  );

  // `clear`: numbers this near to the middle of the window hide, for the text
  // that stands there (px).
  void setWindow(const time_rules::Span& window, float clear);

private:
  struct Mark {
    std::int64_t at = 0;
    Box* box = nullptr;
    bool awake = false;
  };
  struct Number {
    std::int64_t at = 0;
    Label* label = nullptr;
  };
  TimeAxis m_axis;
  std::vector<Mark> m_marks;
  std::vector<Number> m_numbers;
};
