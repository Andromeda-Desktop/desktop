#include "player_settings.h"

#include "core/files/directory_watcher.h"
#include "protocols/settings_defaults_check.h"
#include "protocols/settings_scopes_check.h"

#include <cstdlib>
#include <filesystem>
#include <print>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "player_settings_test: {}", what);
      ++g_failures;
    }
  }

  PlayerSettings read(std::string_view text) {
    auto parsed = parsePlayerSettings(text);
    expect(std::holds_alternative<PlayerSettings>(parsed), "the file is read");
    return std::holds_alternative<PlayerSettings>(parsed) ? std::get<PlayerSettings>(parsed) : PlayerSettings{};
  }
} // namespace

int main(int argc, char** argv) {
  const std::string scopes = settings_scopes::problems(argc > 1 ? argv[1] : "", "player", writePlayerSettings({}, ""));
  expect(scopes.empty(), scopes.c_str());
  const std::string installed =
      settings_defaults::problems(argc > 2 ? argv[2] : "", writePlayerSettings({}, ""), parsePlayerSettings);
  expect(installed.empty(), installed.c_str());

  using Style = MpvPlayer::SubtitleStyle;
  char tmpl[] = "/tmp/player-settings-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("XDG_CONFIG_HOME", root.c_str(), 1);

  DirectoryWatcher dirs;
  {
    StateStore state(root / "state.json");
    state.set("/player/subtitles/font", 2);
    state.set("/player/subtitles/size", 130);
    state.set("/player/subtitles/edge", 3);
    state.set("/player/subtitles/lift", 10);
    PlayerSettingsFile file("player", dirs, parsePlayerSettings, writePlayerSettings);
    adoptPlayerState(file, state);
    const Style& style = file.settings().subtitles;
    expect(style.font == Style::Font::Serif && style.size == 130 && style.edge == Style::Edge::Background
               && style.lift == 10,
           "the old subtitle style is taken over");
  }

  const std::string written = writePlayerSettings(
      {.subtitles = {.font = Style::Font::Mono, .size = 80, .edge = Style::Edge::Outline, .lift = -5}},
      "extra = 1\n");
  expect(written.find("'mono'") != std::string::npos && written.find("'outline'") != std::string::npos,
         "font and edge are written as names");
  expect(written.find("extra = 1") != std::string::npos, "a key the player does not know is kept");
  expect(read(written).subtitles
             == Style{.font = Style::Font::Mono, .size = 80, .edge = Style::Edge::Outline, .lift = -5},
         "a written style reads back");

  const Style partial = read("[subtitles]\nfont = 'comic'\nsize = 500\nedge = 'plain'\nlift = 'high'\n").subtitles;
  expect(partial == Style{.edge = Style::Edge::Plain}, "a bad value loses only its own key");
  expect(std::holds_alternative<SettingsFileError>(parsePlayerSettings("[subtitles\n")), "a syntax error is reported");

  std::error_code ec;
  fs::remove_all(root, ec);
  return g_failures == 0 ? 0 : 1;
}
