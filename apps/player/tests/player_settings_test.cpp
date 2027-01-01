#include "per_file_state.h"
#include "player_settings.h"

#include "core/files/directory_watcher.h"
#include "protocols/settings_defaults_check.h"
#include "protocols/settings_scopes_check.h"

#include <cstdlib>
#include <filesystem>
#include <format>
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

  {
    // One entry per film or song: null takes it away, and past the limit the ones used longest ago go.
    StateStore state(root / "per-file.json");
    const auto none = [] { return WatchedAt{}; };
    state.set("/subtitle-delay/old", nullptr);
    keepPerFile(state, "/subtitle-delay/film", 1.5, none);
    keepPerFile(state, "/subtitle-delay/film", nullptr, none);
    expect(state.data().at("subtitle-delay").empty(), "a cleared entry stays as null");

    for (std::size_t i = 0; i < kMostPerFile; ++i) {
      const std::string file = std::format("f{:04}", i);
      state.set("/resume/" + file, {{"pos", 90}, {"at", 1000 + i}});
      state.set("/lyrics-shift/" + file, 0.5);
    }
    const auto resumed = [&state](const char* file) { return state.data().at("resume").contains(file); };
    // The history knows f0000 as watched last, so the next oldest goes.
    keepPerFile(state, "/resume/new", {{"pos", 1}, {"at", 5}}, [] { return WatchedAt{{"f0000", 9000}}; });
    expect(state.data().at("resume").size() == kMostPerFile, "the resume places grow without end");
    expect(resumed("new"), "the place written now is dropped");
    expect(resumed("f0000") && !resumed("f0001") && resumed("f0002"), "not the place used longest ago is dropped");

    // A lyrics shift has no time of its own: the resume place of its file or the history gives one.
    state.set("/resume/f0001", {{"pos", 90}, {"at", 1001}});
    state.erase("/resume/f0500");
    keepPerFile(state, "/lyrics-shift/zzz", 1.0, none);
    const auto& shifts = state.data().at("lyrics-shift");
    expect(shifts.size() == kMostPerFile && shifts.contains("zzz"), "the lyrics shifts grow without end");
    expect(!shifts.contains("f0500") && shifts.contains("f0000"), "a file nothing knows of is not dropped first");
  }

  std::error_code ec;
  fs::remove_all(root, ec);
  return g_failures == 0 ? 0 : 1;
}
