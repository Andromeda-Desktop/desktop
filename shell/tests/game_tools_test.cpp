// The game's part of the stats card: the frame limits it offers, the stutters it marks, what it says holds the frame
// rate, and whose volume its sliders move.

#include "system/game_tools.h"
#include "system/throttle_watch.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(game_tools) {
  using namespace game_tools;
  using Steps = std::vector<int>;
  using Ids = std::vector<std::uint32_t>;

  TEST_CHECK(limitSteps(120.0, 0.0) == (Steps{120, 60, 40}));
  TEST_CHECK(limitSteps(144.0, 0.0) == (Steps{144, 72, 48}));
  TEST_CHECK(limitSteps(60.0, 0.0) == (Steps{60, 30}));
  TEST_CHECK(limitSteps(59.94, 0.0) == (Steps{60, 30}));
  TEST_CHECK(limitSteps(240.0, 0.0) == (Steps{120, 80, 60}));
  TEST_CHECK(limitSteps(75.0, 0.0) == (Steps{75})); // 37.5 is no whole number
  TEST_CHECK(limitSteps(0.0, 0.0) == (Steps{60, 30}));
  TEST_CHECK(limitSteps(60.0, 45.0) == (Steps{60, 45, 30})); // from a window rule
  TEST_CHECK(limitSteps(120.0, 58.0) == (Steps{120, 58, 40}));

  auto kept = keepLimit({}, "steam_app_7", "60");
  kept = keepLimit(kept, "steam_app_70", "off");
  TEST_CHECK(keptLimit(kept, "steam_app_7") == "60" && keptLimit(kept, "steam_app_70") == "off");
  TEST_CHECK(!keptLimit(kept, "steam_app_").has_value());
  kept = keepLimit(kept, "steam_app_7", "30");
  TEST_CHECK(kept.size() == 2 && keptLimit(kept, "steam_app_7") == "30");

  std::vector<float> times(100, 10.0F);
  TEST_CHECK(frameLine(times).stutters.empty());
  times[40] = 45.0F;
  times[70] = 18.0F; // within 8 ms
  Line line = frameLine(times);
  TEST_CHECK(line.values.size() == 100);
  TEST_CHECK(line.stutters == std::vector<std::size_t>{40});
  TEST_CHECK(line.values[40] > line.values[39] && line.values[40] <= 1.0F);
  times[41] = 50.0F;
  TEST_CHECK(frameLine(times).stutters == std::vector<std::size_t>{41}); // one stutter, not two
  std::vector<float> young(100, 0.0F);
  TEST_CHECK(frameLine(young).values.empty());
  young[98] = 10.0F;
  TEST_CHECK(frameLine(young).values.size() == 2); // only what there is

  TEST_CHECK(whatHolds(60.0, 60.0, 144.0, 40.0) == Holds::Limit);
  TEST_CHECK(whatHolds(112.0, 0.0, 144.0, 98.0) == Holds::Graphics);
  TEST_CHECK(whatHolds(144.0, 0.0, 144.0, 60.0) == Holds::Display);
  TEST_CHECK(whatHolds(80.0, 0.0, 144.0, 55.0) == Holds::Processor);
  TEST_CHECK(!whatHolds(80.0, 0.0, 144.0, std::nullopt).has_value()); // no reading, no guess
  TEST_CHECK(!whatHolds(80.0, 0.0, 144.0, 90.0).has_value());
  TEST_CHECK(!whatHolds(0.0, 60.0, 60.0, 99.0).has_value());
  // Heat is said of a slow game whatever the graphics card does; another app only while the card waits for work.
  TEST_CHECK(whatHolds(40.0, 0.0, 144.0, 98.0, true, true) == Holds::Heat);
  TEST_CHECK(whatHolds(40.0, 0.0, 144.0, 55.0, false, true) == Holds::Busy);
  TEST_CHECK(whatHolds(40.0, 0.0, 144.0, 98.0, false, true) == Holds::Graphics);
  TEST_CHECK(!whatHolds(40.0, 0.0, 144.0, std::nullopt, false, true).has_value());
  TEST_CHECK(whatHolds(144.0, 0.0, 144.0, 60.0, true, true) == Holds::Display);
  TEST_CHECK(whatHolds(60.0, 60.0, 144.0, 40.0, true, true) == Holds::Limit);

  const std::vector<Stream> streams{
      {.id = 1, .pid = 100, .names = {"Hollow Vale"}},
      {.id = 2, .pid = 200, .names = {"Discord"}},
      {.id = 3, .pid = 300, .names = {"Firefox"}},
      {.id = 4, .pid = 0, .names = {"HollowVale.exe"}},
  };
  TEST_CHECK(streamsOf(streams, 100, "steam_app_7", "Other") == Ids{1});
  TEST_CHECK(streamsOf(streams, 999, "steam_app_7", "Hollow Vale") == (Ids{1, 4}));
  TEST_CHECK(streamsOf(streams, 999, "steam_app_7", "Unknown").empty());
  const Ids game{1};
  const Ids listening{100, 200};
  TEST_CHECK(voiceStreams(streams, game, listening) == Ids{2}); // the game's own voice chat is the game's volume
  TEST_CHECK(voiceStreams(streams, game, Ids{}).empty());

  using Kept = std::vector<std::string>;
  const Kept limits = keepLimit(keepLimit({}, "hl2", "off"), "steam_app_7", "60");
  TEST_CHECK(dropLimit(limits, "hl2") == Kept{"60 steam_app_7"});
  TEST_CHECK(dropLimit(limits, "steam_app") == limits); // the whole id, not its start
  Kept played = keepPlayed(keepPlayed({}, "steam_app_7", "Hollow Vale"), "hl2", "");
  TEST_CHECK(played == (Kept{"hl2 hl2", "steam_app_7 Hollow Vale"})); // the last one first; without a title its id
  played = keepPlayed(played, "steam_app_7", "Hollow Vale 2");
  TEST_CHECK(playedGames(played).front().title == "Hollow Vale 2" && playedGames(played).size() == 2);
  TEST_CHECK(keepPlayed(played, "two words", "No") == played);
  TEST_CHECK(dropPlayed(played, "steam_app_7") == Kept{"hl2 hl2"});
  for (int i = 0; i < 40; ++i) {
    played = keepPlayed(played, "game" + std::to_string(i), "Game");
  }
  TEST_CHECK(played.size() == 24 && played.front() == "game39 Game");

  using std::chrono::seconds;
  const ThrottleWatch::Clock::time_point start{};
  ThrottleWatch short_spells;
  TEST_CHECK(!short_spells.sample(start, 0, 0, 95.0));
  TEST_CHECK(short_spells.sample(start + seconds(2), 500, 3, 95.0));
  TEST_CHECK(!short_spells.sample(start + seconds(40), 500, 3, 95.0));
  // One long spell: counted when it starts, timed only when it ends.
  ThrottleWatch spell;
  TEST_CHECK(!spell.sample(start, 0, 0, std::nullopt));
  TEST_CHECK(!spell.sample(start + seconds(20), 0, 1, std::nullopt)); // nobody reads the temperature
  TEST_CHECK(spell.sample(start + seconds(60), 0, 1, 97.0));
  TEST_CHECK(spell.sample(start + seconds(62), 61000, 1, 97.0));
  TEST_CHECK(!spell.sample(start + seconds(72), 61000, 1, 97.0));
  // A start too short to add time never ends; a cool processor has none running.
  ThrottleWatch blip;
  TEST_CHECK(!blip.sample(start, 0, 0, 95.0));
  TEST_CHECK(blip.sample(start + seconds(2), 0, 1, 95.0));
  TEST_CHECK(blip.sample(start + seconds(4), 0, 1, 80.0)); // what was felt stands a little
  TEST_CHECK(!blip.sample(start + seconds(20), 0, 1, 95.0));
  // A millisecond apart and nothing new is no throttling.
  ThrottleWatch twice;
  TEST_CHECK(!twice.sample(start, 7, 1, 95.0));
  TEST_CHECK(!twice.sample(start + std::chrono::microseconds(900), 7, 1, 95.0));
  return 0;
}
