#include "input/large_text.h"

#include "check.h"

#include <cstdint>
#include <string>
#include <utility>

using andromeda::LargeText;
using Key = andromeda::LargeText::Key;
using Place = andromeda::LargeText::Place;

namespace {

  struct Bench {
    LargeText text;
    uint64_t now = 5000;
    std::string told; // "ask " and "end " in order
    uint32_t serial = 0;
    Place place = Place::Window;

    Bench() { text.moved(100, 100, now); }

    void tell(const LargeText::Change& change) {
      if (change.end) {
        told += "end ";
      }
      if (change.ask != 0) {
        told += "ask ";
        serial = change.ask;
      }
    }
    // Runs the clock on, waking where the caller's timer would.
    void wait(uint64_t ms) {
      const uint64_t until = now + ms;
      for (auto wake = text.wake(); wake && *wake <= until; wake = text.wake()) {
        now = std::max(now, *wake);
        tell(text.expired(now, place));
      }
      now = until;
    }
    void press(uint32_t code, Key key) { tell(text.key(1, code, key, true, now)); }
    void release(uint32_t code, Key key) { tell(text.key(1, code, key, false, now)); }
    void superDown() { press(125, Key::Super); }
    void controlDown() { press(29, Key::Control); }
    void hold() {
      superDown();
      controlDown();
    }
    void move(int x, int y) { text.moved(x, y, now); }
    void answer(bool shown) { text.answer(serial, shown, place); }
    std::string take() { return std::exchange(told, {}); }
  };

} // namespace

ANDROMEDA_TEST(theTextIsAskedForOnceBothKeysAreHeldAndThePointerRests) {
  Bench bench;
  bench.hold();
  bench.wait(149);
  CHECK_EQ(bench.take(), std::string());
  bench.wait(1);
  CHECK_EQ(bench.take(), std::string("ask "));
  bench.answer(true);
  bench.wait(2000);
  CHECK_EQ(bench.take(), std::string());
  CHECK(!bench.text.magnified());
  bench.release(29, Key::Control);
  CHECK_EQ(bench.take(), std::string("end "));
}

ANDROMEDA_TEST(eachNewRestingPlaceIsAskedAboutAfterThePointerStops) {
  Bench bench;
  bench.hold();
  bench.wait(150);
  bench.answer(true);
  bench.take();
  for (int x = 101; x <= 140; ++x) {
    bench.move(x, 100);
    bench.wait(10);
  }
  CHECK_EQ(bench.take(), std::string());
  bench.wait(40);
  CHECK_EQ(bench.take(), std::string("ask "));
}

ANDROMEDA_TEST(anUnansweredOrDeclinedQuestionMagnifiesThePicture) {
  Bench unanswered;
  unanswered.hold();
  unanswered.wait(249);
  CHECK(!unanswered.text.magnified());
  unanswered.wait(1);
  CHECK(unanswered.text.magnified());

  Bench declined;
  declined.hold();
  declined.wait(150);
  declined.answer(false);
  CHECK(declined.text.magnified());
  // The next place keeps the lens until its answer says the shell shows the text.
  declined.move(300, 300);
  declined.wait(60);
  CHECK(declined.text.magnified());
  declined.answer(true);
  CHECK(!declined.text.magnified());
}

ANDROMEDA_TEST(withAPasswordFieldFocusedTheShellIsAskedAndThePictureNeverMagnified) {
  Bench unanswered;
  unanswered.place = Place::TextOnly;
  unanswered.hold();
  unanswered.wait(150);
  CHECK_EQ(unanswered.take(), std::string("ask "));
  unanswered.wait(1000);
  CHECK(!unanswered.text.magnified());

  Bench declined;
  declined.place = Place::TextOnly;
  declined.hold();
  declined.wait(150);
  declined.answer(false);
  CHECK(!declined.text.magnified());
  declined.release(29, Key::Control);
  CHECK_EQ(declined.take(), std::string("ask end "));

  // The field takes the focus between the question and its answer, or before the answer is due.
  Bench between;
  between.hold();
  between.wait(150);
  between.place = Place::TextOnly;
  between.answer(false);
  CHECK(!between.text.magnified());

  Bench late;
  late.hold();
  late.wait(150);
  late.place = Place::TextOnly;
  late.wait(1000);
  CHECK(!late.text.magnified());

  // A lens already up goes at the next resting place.
  Bench lens;
  lens.hold();
  lens.wait(300);
  CHECK(lens.text.magnified());
  lens.place = Place::TextOnly;
  lens.move(300, 300);
  lens.wait(60);
  CHECK(!lens.text.magnified());
}

ANDROMEDA_TEST(anAnswerToAnOlderQuestionIsIgnored) {
  Bench bench;
  bench.hold();
  bench.wait(150);
  const uint32_t first = bench.serial;
  bench.move(300, 300);
  bench.wait(60);
  CHECK(bench.serial != first);
  bench.text.answer(first, false, Place::Window);
  CHECK(!bench.text.magnified());
}

ANDROMEDA_TEST(anyOtherKeyOrButtonEndsItUntilEverythingIsLetGo) {
  Bench bench;
  bench.hold();
  bench.wait(300);
  CHECK(bench.text.magnified());
  bench.take();
  bench.press(105, Key::Other); // Super+Ctrl+Left
  CHECK_EQ(bench.take(), std::string("end "));
  CHECK(!bench.text.magnified());
  bench.release(105, Key::Other);
  bench.move(400, 400);
  bench.wait(1000);
  CHECK_EQ(bench.take(), std::string());

  bench.release(29, Key::Control);
  bench.release(125, Key::Super);
  bench.hold();
  bench.wait(150);
  CHECK_EQ(bench.take(), std::string("ask "));
  bench.tell(bench.text.button(2, 272, true, bench.now));
  CHECK_EQ(bench.take(), std::string("end "));
  bench.tell(bench.text.button(2, 272, false, bench.now));
  bench.wait(1000);
  CHECK_EQ(bench.take(), std::string());
}

ANDROMEDA_TEST(aThirdKeyOrAScrollBeforeTheTimeAsksNothing) {
  Bench shift;
  shift.press(42, Key::Other);
  shift.hold();
  shift.wait(1000);
  CHECK_EQ(shift.take(), std::string());

  Bench scroll;
  scroll.hold();
  scroll.wait(100);
  scroll.tell(scroll.text.otherInput());
  scroll.wait(1000);
  CHECK_EQ(scroll.take(), std::string());

  Bench alone;
  alone.superDown();
  alone.wait(1000);
  CHECK_EQ(alone.take(), std::string());
}

ANDROMEDA_TEST(aBlockedPlaceShowsNothingAndAPlaceWithoutAClientOnlyThePicture) {
  Bench bench;
  bench.hold();
  bench.wait(150);
  bench.answer(true);
  bench.take();
  bench.place = Place::Blocked;
  bench.move(200, 200);
  bench.wait(500);
  CHECK_EQ(bench.take(), std::string("end "));
  CHECK(!bench.text.magnified());
  bench.place = Place::Picture;
  bench.move(210, 200);
  bench.wait(500);
  CHECK_EQ(bench.take(), std::string());
  CHECK(bench.text.magnified());
}

ANDROMEDA_TEST(lockingForgetsTheHeldKeys) {
  Bench bench;
  bench.hold();
  bench.wait(150);
  bench.take();
  bench.tell(bench.text.reset());
  CHECK_EQ(bench.take(), std::string("end "));
  CHECK(!bench.text.wake());
}

int main() { return RUN_TESTS(); }
