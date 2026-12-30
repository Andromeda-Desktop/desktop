// Hiding one player hides that one: every bus name has "MediaPlayer2" in it, and one player is called "Player".

#include "dbus/mpris/mpris_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

TEST_MAIN(mpris_blacklist) {
  const MprisPlayerInfo ours{
      .busName = "org.mpris.MediaPlayer2.andromeda.Player", .identity = "Player", .desktopEntry = "dev.andromeda.Player"
  };
  const MprisPlayerInfo spotify{
      .busName = "org.mpris.MediaPlayer2.spotify", .identity = "Spotify", .desktopEntry = "spotify"
  };
  const MprisPlayerInfo tab{
      .busName = "org.mpris.MediaPlayer2.chromium.instance4711", .identity = "Chromium", .desktopEntry = ""
  };

  // What Settings writes down for each, and what it wrote for ours until now.
  for (const std::string token : {mprisPlayerBlacklistToken(ours), std::string("player")}) {
    TEST_CHECK(mprisPlayerBlacklisted({token}, ours));
    TEST_CHECK(!mprisPlayerBlacklisted({token}, spotify) && !mprisPlayerBlacklisted({token}, tab));
  }
  TEST_CHECK(mprisPlayerBlacklisted({mprisPlayerBlacklistToken(spotify)}, spotify));
  TEST_CHECK(!mprisPlayerBlacklisted({mprisPlayerBlacklistToken(spotify)}, ours));
  TEST_CHECK(mprisPlayerBlacklisted({mprisPlayerBlacklistToken(tab)}, tab));
  TEST_CHECK(!mprisPlayerBlacklisted({mprisPlayerBlacklistToken(tab)}, spotify));

  // By hand: the whole name, or a part of a player's own.
  TEST_CHECK(mprisPlayerBlacklisted({" ORG.mpris.MediaPlayer2.spotify "}, spotify));
  TEST_CHECK(mprisPlayerBlacklisted({"chrom"}, tab));
  TEST_CHECK(mprisPlayerBlacklisted({"org.mpris.MediaPlayer2.chromium"}, tab));
  TEST_CHECK(!mprisPlayerBlacklisted({"org.mpris.MediaPlayer2.chromium"}, spotify));
  TEST_CHECK(!mprisPlayerBlacklisted({"org.mpris.MediaPlayer2."}, spotify));
  TEST_CHECK(!mprisPlayerBlacklisted({"mpris"}, spotify) && !mprisPlayerBlacklisted({""}, spotify));
  return 0;
}
