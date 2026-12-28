#include "check.h"
#include "view/game_identity.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>

using namespace andromeda;
using namespace std::string_view_literals;

ANDROMEDA_TEST(aWindowRuleHasTheLastWord) {
  CHECK(!isGame({.rule = false, .contentTypeGame = true, .appId = "steam_app_620", .launchedAsGame = true}));
  CHECK(isGame({.rule = true, .appId = "steam"}));
}

ANDROMEDA_TEST(eachSignalAloneMakesAGame) {
  CHECK(!isGame({.appId = "org.mozilla.firefox"}));
  CHECK(!isGame({}));
  CHECK(isGame({.contentTypeGame = true, .appId = "anything"}));
  CHECK(isGame({.appId = "steam_app_620"}));
  CHECK(isGame({.appId = "gamescope"}));
  CHECK(isGame({.appId = "hl2_linux", .launchedAsGame = true}));
  CHECK(isGame({.appId = "supertuxkart", .desktopEntryGame = true}));
}

ANDROMEDA_TEST(storesAndLaunchersAreNoGames) {
  // Each has the Game category, and Steam's Big Picture fills the screen.
  for (const std::string_view id :
       {"steam", "Steam", "com.valvesoftware.Steam", "net.lutris.Lutris", "heroic", "com.usebottles.bottles"}) {
    CHECK(isGameLauncher(id));
    CHECK(!isGame({.appId = id, .launchedAsGame = true, .desktopEntryGame = true}));
  }
  CHECK(!isGameLauncher("steam_app_620"));
}

ANDROMEDA_TEST(theLaunchEnvironmentNamesAGame) {
  CHECK(launchEnvironmentIsGame("HOME=/home/a\0SteamAppId=620\0LANG=C\0"sv));
  CHECK(launchEnvironmentIsGame("LUTRIS_GAME_UUID=5b8a"sv));
  CHECK(launchEnvironmentIsGame("HEROIC_APP_NAME=Quail\0"sv));
  CHECK(launchEnvironmentIsGame("UMU_ID=umu-default\0"sv));
  // Steam's own windows and tools carry a zero id.
  CHECK(!launchEnvironmentIsGame("SteamAppId=0\0SteamGameId=0\0"sv));
  CHECK(!launchEnvironmentIsGame("SteamAppId=\0"sv));
  // The name must be the whole name, at the start of an entry.
  CHECK(!launchEnvironmentIsGame("NOTE=SteamAppId=620\0MySteamAppId=1\0SteamAppIdOld=2\0"sv));
  CHECK(!launchEnvironmentIsGame(""sv));
  CHECK(!processLaunchedAsGame(-1));
}

ANDROMEDA_TEST(theDesktopEntryNamesAGame) {
  CHECK(categoriesAreGame("Game;ActionGame;"));
  CHECK(categoriesAreGame("Qt;Game"));
  CHECK(!categoriesAreGame("GameTools;Utility;"));
  CHECK(!categoriesAreGame(""));

  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() / ("game-identity-" + std::to_string(::getpid()));
  fs::create_directories(root / "applications");
  const auto entry = [&](const char* name, const char* text) { std::ofstream(root / "applications" / name) << text; };
  entry("kart.desktop", "[Desktop Entry]\nName=Kart\nCategories=Game;\n");
  entry("editor.desktop", "[Desktop Entry]\nCategories=Utility;\n[Desktop Action x]\nCategories=Game;\n");
  ::setenv("XDG_DATA_HOME", root.c_str(), 1);
  ::setenv("XDG_DATA_DIRS", "/nonexistent", 1);
  CHECK(desktopEntryIsGame("kart"));
  // X11 classes are often capitalized where the file is not.
  CHECK(desktopEntryIsGame("Kart"));
  CHECK(!desktopEntryIsGame("editor"));
  CHECK(!desktopEntryIsGame("missing"));
  CHECK(!desktopEntryIsGame("../applications/kart"));
  // A Flatpak files its entry under a long name, and its window goes by the class the entry names.
  entry("net.example.Racer.desktop", "[Desktop Entry]\nCategories=Game;\nStartupWMClass=ExampleRacer\n");
  CHECK(desktopEntryIsGame("exampleracer"));
  // Nix keeps every time fixed: a new profile is another directory behind the same path.
  const auto profile = [&](const char* name, const char* wmClass) {
    const fs::path dir = root / name / "applications";
    fs::create_directories(dir);
    std::ofstream(dir / "net.example.Game.desktop")
        << "[Desktop Entry]\nCategories=Game;\nStartupWMClass=" << wmClass << "\n";
    fs::last_write_time(dir, fs::file_time_type{});
    return root / name;
  };
  fs::create_directory_symlink(profile("first", "FirstGame"), root / "current");
  ::setenv("XDG_DATA_HOME", (root / "current").c_str(), 1);
  CHECK(desktopEntryIsGame("firstgame"));
  fs::remove(root / "current");
  fs::create_directory_symlink(profile("second", "SecondGame"), root / "current");
  CHECK(desktopEntryIsGame("secondgame"));
  fs::remove_all(root);
}

int main() { return RUN_TESTS(); }
