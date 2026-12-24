#include "time_ruler.h"

#include "time_parts.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>

using namespace time_rules;

int TimeAxis::every(float least) const noexcept {
  for (const int hours : {1, 2, 3, 4, 6}) {
    if (hour() * static_cast<float>(hours) >= least) {
      return hours;
    }
  }
  return 12;
}

TimeMarks::TimeMarks(
    time_parts::Sheet& sheet, const TimeAxis& axis, const City& city, const Style& style, std::int64_t now
)
    : m_axis(axis) {
  const std::vector<Span> spans = awake(city, {.from = axis.span.from, .to = axis.span.to + 1});
  const ColorSpec black = time_parts::ink();
  const ColorSpec grey = colorSpecFromRole(ColorRole::Label3, 0.62F);
  const float foot = style.top + style.tall;
  // Marks stand on the clock of the city: a day in Kathmandu starts at a
  // quarter past in London.
  const std::int64_t past = (axis.span.from + offsetAt(city.zone, axis.span.from)) % style.step;
  for (std::int64_t at = axis.span.from + (past == 0 ? 0 : style.step - past); at <= axis.span.to; at += style.step) {
    // The mark at the end of a day awake is black too: it closes the block.
    const bool on = std::ranges::any_of(spans, [&](const Span& span) { return at >= span.from && at <= span.to; });
    const auto hour = hourAt(city.zone, at);
    const float height = !on ? style.low : hour.has_value() ? style.tall : style.mid;
    const float x = axis.at(at);
    Box& box =
        sheet.box(x - style.mark / 2.0F, foot - height, style.mark, height, style.mark / 2.0F, on ? black : grey);
    m_marks.push_back({.at = at, .box = &box, .awake = on});
    if (!hour.has_value() || *hour % style.every != 0) {
      continue;
    }
    constexpr float kWidth = 24.0F;
    // Whole numbers at both ends of the ruler, clear of the line at now.
    if (now != 0 && std::abs(axis.at(now) - x) < kWidth / 2.0F + 2.0F) {
      continue;
    }
    const float middle = std::clamp(x, axis.x + 5.0F, axis.x + axis.width - 7.0F);
    Label& number = sheet.text(
        middle, foot + style.number, std::to_string(*hour),
        {.size = Tokens::typeFootnote.size,
         .weight = on ? FontWeight::SemiBold : FontWeight::Normal,
         .color = colorSpecFromRole(on ? ColorRole::Label1 : ColorRole::Label2)},
        kWidth, TextAlign::Center
    );
    m_numbers.push_back({.at = at, .label = &number});
  }
}

void TimeMarks::setWindow(const Span& window, float clear) {
  const ColorSpec blue = colorSpecFromRole(ColorRole::Accent);
  const ColorSpec black = time_parts::ink();
  for (const Mark& mark : m_marks) {
    if (mark.awake) {
      mark.box->setFill(mark.at >= window.from && mark.at <= window.to ? blue : black);
    }
  }
  const float middle = (m_axis.at(window.from) + m_axis.at(window.to)) / 2.0F;
  for (const Number& number : m_numbers) {
    number.label->setVisible(std::abs(m_axis.at(number.at) - middle) >= clear);
  }
}
