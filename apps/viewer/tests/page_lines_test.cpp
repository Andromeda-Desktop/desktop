#include "page_lines.h"

#include <cstdlib>
#include <iostream>

using namespace viewer;

namespace {
  void is(const std::string& got, const std::string& want) {
    if (got != want) {
      std::cerr << "got \"" << got << "\", not \"" << want << "\"\n";
      std::exit(1);
    }
  }
  void holds(bool ok, const char* what) {
    if (!ok) {
      std::cerr << what << '\n';
      std::exit(1);
    }
  }
} // namespace

int main() {
  using namespace std::chrono;
  is(numberExample(0, 3, 12, "Page"), "3");
  is(numberExample(1, 3, 12, "Page"), "3 / 12");
  is(numberExample(2, 3, 12, "Page"), "Page 3");
  is(numberExample(4, 3, 12, "Page"), "३ / १२");
  is(numberExample(5, 3, 12, "Page"), "पृष्ठ ३");

  is(dateText(0, 2026y / 12 / 26), "26 December 2026");
  is(dateText(1, 2026y / 1 / 5), "2026-01-05");
  is(dateText(2, 2026y / 12 / 26), "११ पुस २०८३");
  is(dateText(3, 2026y / 12 / 26), "२०८३/०९/११");
  is(dateText(2, 2026y / 4 / 14), "१ वैशाख २०८३");
  is(dateText(2, 2050y / 1 / 5), "5 January 2050");

  // The first number says what stands before all of them, and how long they are.
  PageNumbers numbers;
  setStart(numbers, "AB-000120");
  holds(numbers.first == 120 && numbers.least == 6, "AB-000120 was read wrong");
  is(numbers.lines.front().text, "AB-");
  is(startText(numbers), "AB-000120");
  is(said(numbers.lines.front(), numbers, 121, 130, {}, "Page"), "AB-000121");
  numbers.lines.front().how = 2;
  is(said(numbers.lines.front(), numbers, 121, 130, {}, "Page"), "Page AB-000121");
  setStart(numbers, "120");
  holds(numbers.least == 1 && numbers.lines.front().text.empty(), "120 was read wrong");
  setStart(numbers, "क-०७");
  holds(numbers.first == 7 && numbers.least == 2, "Nepali digits were not read");
  is(startText(numbers), "क-07");
  setStart(numbers, "0");
  holds(numbers.first == 0 && numbers.least == 1, "0 was read wrong");
  setStart(numbers, "");
  holds(numbers.first == 1, "nothing is not 1");
  setStart(numbers, "Sheet ");
  is(startText(numbers), "Sheet 1");
  setStart(numbers, "2026{n}123456789012");
  is(startText(numbers), "2026n123456789012");

  // What goes to the helper comes back as it was.
  numbers = {.lines = {{.kind = LineKind::Number, .place = 5, .how = 4, .text = "क-"}, {.kind = LineKind::Name, .place = 0},
                       {.kind = LineKind::Date, .place = 2, .how = 3, .text = dateText(3, 2026y / 12 / 26)},
                       {.kind = LineKind::Words, .place = 1, .text = "Asha {n} Rai"}},
             .size = 8.0F, .first = 7, .least = 3, .sheets = true};
  auto bytes = bytesOf(numbers, "Report", "Page");
  holds(numbersFrom(bytes, "Page") == numbers, "it came back changed");
  is(said(numbers.lines[1], numbers, 1, 1, "Report", "Page"), "Report");
  is(said(numbers.lines[3], numbers, 1, 1, "Report", "Page"), "Asha {n} Rai");
  // Words that were not typed yet are not there.
  numbers.lines.back().text = "  ";
  holds(numbersFrom(bytesOf(numbers, "Report", "Page"), "Page").lines.size() == 3, "empty words were sent");
  // Any part of it is read without going past its end.
  for (std::size_t n = 0; n < bytes.size(); ++n) {
    (void)numbersFrom(std::span(bytes).first(n), "Page");
  }
}
