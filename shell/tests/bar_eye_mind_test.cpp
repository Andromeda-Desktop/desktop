// The moods of the eye in the bar: what starts each one, that it gives way to the pointer, a press and a password box,
// and that an eye at rest or asleep asks for no timer.
#include "shell/bar/widgets/bar_eye_mind.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <optional>
#include <utility>
#include <vector>

namespace {

  using Face = BarEyeFace;

  // Runs the mind the way the widget does: only when it asked to be woken. Returns the faces it went through.
  std::vector<Face> runTo(BarEyeMind& mind, double& now, double until) {
    std::vector<Face> faces{mind.pose().face};
    for (int wakes = 0;; ++wakes) {
      TEST_CHECK(wakes < 100);
      const auto at = mind.wakeAt();
      if (!at.has_value() || *at > until) {
        now = until;
        return faces;
      }
      TEST_CHECK(*at >= now);
      now = *at;
      mind.advance(now);
      if (mind.pose().face != faces.back()) {
        faces.push_back(mind.pose().face);
      }
    }
  }

  bool rests(const BarEyeMind& mind) { return mind.pose().face == Face::Smile && !mind.wakeAt(); }

  // Minutes until it does something, an hour at most.
  int minutesUntilMove(BarEyeMind& mind, double& now, int hour) {
    for (int minutes = 1; minutes <= 60; ++minutes) {
      runTo(mind, now, now + 60000);
      mind.minute(hour, now);
      if (mind.pose().face != Face::Smile) {
        return minutes;
      }
    }
    return 0;
  }

  // Where it looks while a play runs, first to last.
  std::vector<float> looks(BarEyeMind& mind, double& now) {
    std::vector<float> all;
    for (int i = 0; i < 100 && mind.wakeAt(); ++i) {
      now = *mind.wakeAt();
      mind.advance(now);
      if (mind.pose().along != 0.0F && (all.empty() || all.back() != mind.pose().along)) {
        all.push_back(mind.pose().along);
      }
    }
    return all;
  }

} // namespace

TEST_MAIN(bar_eye_mind) {
  {
    // Turned off it is the eye of before: a smile that opens under the pointer, whatever happens.
    BarEyeMind mind(false);
    double now = 0;
    mind.pointer(1.0F, now);
    mind.resting(true, now);
    mind.notice(1.0F, 1.0F, now);
    mind.prompt(true, now);
    mind.done(now);
    TEST_CHECK(rests(mind) && minutesUntilMove(mind, now, 12) == 0);
    mind.hover(true, now);
    TEST_CHECK(mind.pose().face == Face::Open && !mind.wakeAt());
    mind.hover(false, now);
    TEST_CHECK(rests(mind));
  }
  {
    // It looks each way every 5 to 8 minutes, blinks once and goes back to rest, where it asks for nothing.
    BarEyeMind mind(true);
    double now = 0;
    TEST_CHECK(rests(mind));
    for (int round = 0; round < 8; ++round) {
      const int minutes = minutesUntilMove(mind, now, 14);
      TEST_CHECK(minutes >= 5 && minutes <= 8);
      const auto blinks = mind.pose().blinks;
      TEST_CHECK((looks(mind, now) == std::vector<float>{-1.0F, 1.0F}));
      TEST_CHECK(rests(mind) && mind.pose().blinks == blinks + 1);
    }
  }
  {
    // In a corner it looks into the screen and never off it.
    for (const auto& [place, inward] : {std::pair{BarEyePlace::Start, 1.0F}, std::pair{BarEyePlace::End, -1.0F}}) {
      BarEyeMind mind(true);
      double now = 0;
      mind.setPlace(place);
      TEST_CHECK(minutesUntilMove(mind, now, 14) > 0);
      TEST_CHECK(looks(mind, now) == std::vector<float>{inward});
      TEST_CHECK(rests(mind));
    }
    TEST_CHECK(barEyePlace(20.0F, 2240.0F) == BarEyePlace::Start);
    TEST_CHECK(barEyePlace(1120.0F, 2240.0F) == BarEyePlace::Middle);
    TEST_CHECK(barEyePlace(2220.0F, 2240.0F) == BarEyePlace::End);
  }
  {
    // From 11 PM to 5 AM it nods off instead, and is itself again after it.
    for (const int hour : {23, 0, 4}) {
      BarEyeMind mind(true);
      double now = 0;
      TEST_CHECK(minutesUntilMove(mind, now, hour) > 0);
      const auto faces = runTo(mind, now, now + 10000);
      TEST_CHECK(
          (faces
           == std::vector<Face>{
               Face::Open, Face::Sleepy, Face::Heavy, Face::Asleep, Face::Sleepy, Face::Heavy, Face::Asleep, Face::Smile
           })
      );
      TEST_CHECK(rests(mind));
    }
  }
  {
    // Two minutes without a touch and it sleeps, with no timer; it wakes up when the user is back.
    BarEyeMind mind(true);
    double now = 0;
    mind.resting(true, now);
    runTo(mind, now, 118000);
    TEST_CHECK(mind.pose().face == Face::Smile);
    runTo(mind, now, 125000);
    TEST_CHECK(mind.pose().face == Face::Asleep && !mind.wakeAt());
    mind.notice(1.0F, 1.0F, now);
    TEST_CHECK(minutesUntilMove(mind, now, 14) == 1 && mind.pose().face == Face::Asleep);
    mind.resting(false, now);
    TEST_CHECK(mind.pose().face == Face::Wide);
    // The pointer that woke it does not cut that short.
    mind.pointer(0.4F, now);
    TEST_CHECK(mind.pose().face == Face::Wide);
    const auto blinks = mind.pose().blinks;
    runTo(mind, now, now + 1500);
    TEST_CHECK(mind.pose().face == Face::Open && mind.pose().blinks == blinks + 2);
    runTo(mind, now, now + 5000);
    TEST_CHECK(rests(mind));
    // A short rest is no sleep and needs no waking.
    mind.resting(true, now);
    runTo(mind, now, now + 60000);
    mind.resting(false, now);
    TEST_CHECK(rests(mind));
  }
  {
    // It watches a pointer on the bar, leaves a look around for it, and stops when the pointer rests or goes.
    BarEyeMind mind(true);
    double now = 0;
    TEST_CHECK(minutesUntilMove(mind, now, 14) > 0);
    mind.pointer(-0.7F, now);
    TEST_CHECK(mind.pose().face == Face::Open && mind.pose().along == -0.7F);
    runTo(mind, now, now + 3900);
    TEST_CHECK(mind.pose().along == -0.7F);
    runTo(mind, now, now + 200);
    TEST_CHECK(rests(mind));
    mind.pointer(1.0F, now);
    mind.pointerLeft(now);
    TEST_CHECK(rests(mind));
    // Near means ahead, and a move along the bar turns the eye in a few steps.
    TEST_CHECK(barEyeAim(10.0F, 1.0F) == 0.0F && barEyeAim(-900.0F, 1.0F) == -1.0F);
    std::vector<float> turns;
    for (int x = -1100; x <= 1100; x += 5) {
      if (const float turn = barEyeAim(static_cast<float>(x), 1.0F); turns.empty() || turns.back() != turn) {
        turns.push_back(turn);
      }
    }
    TEST_CHECK(turns.size() == 7);
  }
  {
    // A notification turns it once for a handful of them; something good comes first.
    BarEyeMind mind(true);
    double now = 0;
    mind.notice(1.0F, 0.6F, now);
    TEST_CHECK(mind.pose().along == 1.0F && mind.pose().inward == 0.6F);
    runTo(mind, now, now + 2000);
    TEST_CHECK(mind.pose().along == 0.0F);
    mind.notice(1.0F, 0.6F, now);
    TEST_CHECK(mind.pose().along == 0.0F);
    mind.done(now);
    TEST_CHECK(mind.pose().face == Face::Happy);
    mind.notice(1.0F, 0.6F, now);
    TEST_CHECK(mind.pose().face == Face::Happy);
    runTo(mind, now, now + 3000);
    TEST_CHECK(rests(mind));
  }
  {
    // Its eyes are shut as long as a password box is open, and nothing opens them but the pointer on the eye.
    BarEyeMind mind(true);
    double now = 0;
    mind.prompt(true, now);
    mind.pointer(1.0F, now);
    mind.notice(1.0F, 1.0F, now);
    mind.done(now);
    TEST_CHECK(mind.pose().face == Face::Shut);
    runTo(mind, now, now + 600000);
    TEST_CHECK(mind.pose().face == Face::Shut && !mind.wakeAt());
    mind.hover(true, now);
    TEST_CHECK(mind.pose().face == Face::Open);
    mind.hover(false, now);
    TEST_CHECK(mind.pose().face == Face::Shut);
    mind.prompt(false, now);
    TEST_CHECK(mind.pose().face == Face::Open);
    runTo(mind, now, now + 1000);
    TEST_CHECK(rests(mind));
  }
  {
    // The pointer on the eye opens it at once in every mood.
    const auto open = [](auto&& mood) {
      BarEyeMind mind(true);
      mood(mind);
      mind.hover(true, 130000);
      return mind.pose().face == Face::Open && mind.pose().along == 0.0F && !mind.wakeAt();
    };
    TEST_CHECK(open([](BarEyeMind& mind) { mind.notice(1.0F, 1.0F, 129000); }));
    TEST_CHECK(open([](BarEyeMind& mind) { mind.done(129000); }));
    TEST_CHECK(open([](BarEyeMind& mind) {
      double now = 0;
      mind.resting(true, now);
      runTo(mind, now, 129000);
      mind.resting(false, now);
    }));
  }
  {
    // A quiet desktop stops it on the spot, and nothing starts until that is over.
    BarEyeMind mind(true);
    double now = 0;
    mind.notice(1.0F, 1.0F, now);
    mind.setStill(true, now);
    TEST_CHECK(rests(mind));
    mind.notice(1.0F, 1.0F, now);
    mind.pointer(1.0F, now);
    mind.done(now);
    mind.prompt(true, now);
    TEST_CHECK(rests(mind) && minutesUntilMove(mind, now, 14) == 0);
    mind.prompt(false, now);
    TEST_CHECK(rests(mind));
    mind.setStill(false, now);
    mind.done(now);
    TEST_CHECK(mind.pose().face == Face::Happy);
  }
  return 0;
}
