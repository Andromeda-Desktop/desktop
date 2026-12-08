#include "terminal_interactions.h"

#include <iostream>

static_assert(term::pasteLineCount("") == 0);
static_assert(term::pasteLineCount("one") == 1);
static_assert(term::pasteLineCount("one\ntwo\nthree") == 3);
static_assert(term::pasteLineCount("one\rtwo\rthree") == 3);
static_assert(term::pasteLineCount("one\r\ntwo\r\nthree") == 3);
static_assert(term::pasteLineCount("one\r\ntwo\rthree\n") == 3);
static_assert(term::pasteLineCount("\r\n\r\n") == 2);

int main() {
  {
    term::SelectionClicks clicks;
    if (clicks.press(100, 10, 10) != 1 || clicks.press(290, 17, 11) != 2
        || clicks.press(480, 18, 12) != 3 || clicks.press(500, 18, 12) != 1) {
      std::cerr << "a triple click should allow normal drift, then start a fresh sequence\n";
      return 1;
    }
    if (clicks.press(901, 18, 12) != 1 || clicks.press(920, 29, 12) != 1 ||
        clicks.press(940, 31, 12) != 2) {
      std::cerr << "a pause or distance should break a click sequence\n";
      return 1;
    }
    clicks.reset();
    if (clicks.press(0xfffffff0U, 30, 10) != 1 || clicks.press(32, 30, 10) != 2
        || term::SelectionClicks::dragStarted(4, 3, 3, 3)
        || !term::SelectionClicks::dragStarted(8, 3, 3, 3)) {
      std::cerr << "event times wrap and a nudge is not a drag\n";
      return 1;
    }
  }

  auto view = std::make_shared<bool>(true);
  int shown = 0;
  int raised = 0;
  int button = -1;
  const auto show = [&](const std::string& token) { shown += token == "token"; };
  const auto raise = [&](const std::string& token) { raised += token == "token"; };
  const auto action = [&](int number) { button = number; };
  const auto focusClick = term::makeNoticeClickHandler(view, true, show, raise, action);
  const auto noFocusClick = term::makeNoticeClickHandler(view, false, show, raise, action);

  focusClick("token", 1);
  if (shown != 1 || raised != 0 || button != 1) {
    std::cerr << "a live view should be shown and receive the action\n";
    return 1;
  }
  noFocusClick("token", 2);
  if (shown != 1 || raised != 0 || button != 2) {
    std::cerr << "a no-focus action must not raise the window\n";
    return 1;
  }
  view.reset();
  focusClick("token", 3);
  noFocusClick("token", 4);
  if (shown != 1 || raised != 1 || button != 2) {
    std::cerr << "a closed view must not receive actions; only a focus click may raise its window\n";
    return 1;
  }
}
