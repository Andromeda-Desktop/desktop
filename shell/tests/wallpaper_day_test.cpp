// The parts of the day around the sun, and the picture each shows.
#include "shell/wallpaper/wallpaper_day.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "wallpaper/wallpaper_settings.h"

using wallpaper::DayPart;

TEST_MAIN(wallpaper_day) {
  constexpr day_night_schedule::SunTimes kSun{.sunrise = 6 * 60 + 50, .sunset = 17 * 60 + 15};
  const auto part = [&](int hour, int minute) { return wallpaper::dayTime(hour * 60 + minute, kSun).part; };
  TEST_CHECK(part(6, 19) == DayPart::Night && part(6, 20) == DayPart::Morning);
  TEST_CHECK(part(8, 49) == DayPart::Morning && part(8, 50) == DayPart::Day);
  TEST_CHECK(part(15, 44) == DayPart::Day && part(15, 45) == DayPart::Evening);
  TEST_CHECK(part(17, 59) == DayPart::Evening && part(18, 0) == DayPart::Night);
  TEST_CHECK(part(0, 0) == DayPart::Night && part(23, 59) == DayPart::Night);

  // The minutes left lead to the next part, from any minute, wherever the sun rises: also over midnight (a clock far
  // from the sun's), and on days of a few minutes or almost 24 hours.
  for (const auto sun :
       {kSun, day_night_schedule::SunTimes{.sunrise = 23 * 60 + 50, .sunset = 13 * 60},
        day_night_schedule::SunTimes{.sunrise = 10, .sunset = 23 * 60 + 55},
        day_night_schedule::SunTimes{.sunrise = 700, .sunset = 703},
        day_night_schedule::SunTimes{.sunrise = 650, .sunset = 800}}) {
    for (int minute = 0; minute < 24 * 60; ++minute) {
      const auto now = wallpaper::dayTime(minute, sun);
      TEST_CHECK(now.minutesLeft >= 1 && now.minutesLeft <= 24 * 60);
      TEST_CHECK(wallpaper::dayTime((minute + now.minutesLeft - 1) % (24 * 60), sun).part == now.part);
      TEST_CHECK(wallpaper::dayTime((minute + now.minutesLeft) % (24 * 60), sun).part != now.part);
    }
  }
  // A winter day too short for a middle part goes from morning to evening at noon.
  constexpr day_night_schedule::SunTimes kShort{.sunrise = 650, .sunset = 800};
  TEST_CHECK(
      wallpaper::dayTime(724, kShort).part == DayPart::Morning
      && wallpaper::dayTime(725, kShort).part == DayPart::Evening
  );

  WallpaperAutomationConfig pictures;
  std::string gone;
  const auto picture = [&](DayPart at) {
    return wallpaper::dayPicture(pictures, at, [&gone](const std::string& path) { return path != gone; });
  };
  TEST_CHECK(picture(DayPart::Morning).empty() && picture(DayPart::Night).empty());
  // Two pictures are enough: one by day, one by night.
  pictures.day = "day";
  pictures.night = "night";
  TEST_CHECK(
      picture(DayPart::Morning) == "day" && picture(DayPart::Day) == "day" && picture(DayPart::Evening) == "day"
  );
  TEST_CHECK(picture(DayPart::Night) == "night");
  pictures.morning = "morning";
  pictures.evening = "evening";
  TEST_CHECK(picture(DayPart::Morning) == "morning" && picture(DayPart::Evening) == "evening");
  // A picture that was moved away is as one not set.
  gone = "night";
  TEST_CHECK(picture(DayPart::Night) == "evening");

  // What was shown before a login counts until that part ends, and while its picture is the same. So a wallpaper picked
  // by hand since is left alone.
  const std::string kept = wallpaper::keepShown(DayPart::Evening, 5000, "/home/me/two words.jpg");
  TEST_CHECK(wallpaper::wasShown(kept, DayPart::Evening, 4999, "/home/me/two words.jpg"));
  TEST_CHECK(!wallpaper::wasShown(kept, DayPart::Evening, 5000, "/home/me/two words.jpg")); // the next evening
  TEST_CHECK(!wallpaper::wasShown(kept, DayPart::Night, 4999, "/home/me/two words.jpg"));
  TEST_CHECK(!wallpaper::wasShown(kept, DayPart::Evening, 4999, "/home/me/other.jpg"));
  TEST_CHECK(wallpaper::wasShown(wallpaper::keepShown(DayPart::Day, 9, ""), DayPart::Day, 8, ""));
  for (const char* broken : {"", "2", "2 ", "2 5000", "2 soon /home/me/two words.jpg", " 5000 /home/me/two words.jpg"}) {
    TEST_CHECK(!wallpaper::wasShown(broken, DayPart::Evening, 1, "/home/me/two words.jpg"));
  }

  // Pictures on a timer: the first at once, the next an interval later.
  std::int64_t last = -1;
  TEST_CHECK(wallpaper::rotationDue(last, 9000, 600));
  last = 9000;
  TEST_CHECK(!wallpaper::rotationDue(last, 9599, 600) && wallpaper::rotationDue(last, 9600, 600));
  // The clock went back by two hours: the next picture is one interval away, not two hours and one interval.
  last = 9000;
  TEST_CHECK(!wallpaper::rotationDue(last, 1800, 600));
  TEST_CHECK(!wallpaper::rotationDue(last, 2399, 600) && wallpaper::rotationDue(last, 2400, 600));
  return 0;
}
