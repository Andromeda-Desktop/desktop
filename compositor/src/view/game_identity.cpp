#include "view/game_identity.h"

#include "core/desktop_entry.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <functional>
#include <fstream>
#include <string>

namespace andromeda {

  namespace {

    std::string lower(std::string_view text) {
      std::string out(text);
      std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return out;
    }

    // Calls `use` with each part of `text` until it returns true; whether one did.
    bool anyPart(std::string_view text, char separator, const std::function<bool(std::string_view)>& use) {
      while (!text.empty()) {
        const std::size_t end = text.find(separator);
        if (use(text.substr(0, end))) {
          return true;
        }
        if (end == std::string_view::npos) {
          return false;
        }
        text.remove_prefix(end + 1);
      }
      return false;
    }

  } // namespace

  bool isGameLauncher(std::string_view appId) {
    static constexpr std::array kLaunchers = {
        std::string_view("steam"),
        std::string_view("com.valvesoftware.steam"),
        std::string_view("steamwebhelper"),
        std::string_view("lutris"),
        std::string_view("net.lutris.lutris"),
        std::string_view("heroic"),
        std::string_view("com.heroicgameslauncher.hgl"),
        std::string_view("bottles"),
        std::string_view("com.usebottles.bottles"),
        std::string_view("itch"),
        std::string_view("io.itch.itch"),
        std::string_view("minecraft-launcher"),
        std::string_view("com.mojang.minecraft"),
        std::string_view("prismlauncher"),
        std::string_view("org.prismlauncher.prismlauncher"),
        std::string_view("faugus-launcher"),
    };
    const std::string id = lower(appId);
    return std::ranges::find(kLaunchers, std::string_view(id)) != kLaunchers.end();
  }

  bool isGame(const GameFacts& facts) {
    if (facts.rule) {
      return *facts.rule;
    }
    if (facts.contentTypeGame) {
      return true;
    }
    if (isGameLauncher(facts.appId)) {
      return false;
    }
    // Proton names each window after its Steam app; gamescope only ever shows a game.
    const std::string id = lower(facts.appId);
    return id.starts_with("steam_app_") || id == "gamescope" || facts.launchedAsGame || facts.desktopEntryGame;
  }

  bool launchEnvironmentIsGame(std::string_view environment) {
    return anyPart(environment, '\0', [](std::string_view entry) {
      const std::size_t equals = entry.find('=');
      if (equals == std::string_view::npos) {
        return false;
      }
      const std::string_view name = entry.substr(0, equals);
      const std::string_view value = entry.substr(equals + 1);
      // Steam sets its ids to 0 for its own windows and tools.
      return !value.empty() && value != "0"
          && (name == "SteamAppId" || name == "SteamGameId" || name == "LUTRIS_GAME_UUID" || name == "HEROIC_APP_NAME"
              || name == "UMU_ID");
    });
  }

  bool categoriesAreGame(std::string_view categories) {
    return anyPart(categories, ';', [](std::string_view category) { return category == "Game"; });
  }

  bool processLaunchedAsGame(int pid) {
    if (pid <= 1) {
      return false;
    }
    std::ifstream stream(std::format("/proc/{}/environ", pid), std::ios::binary);
    // An environment is a few KB; the limit only bounds a broken one.
    std::string environment(256 * 1024, '\0');
    stream.read(environment.data(), static_cast<std::streamsize>(environment.size()));
    environment.resize(static_cast<std::size_t>(stream.gcount()));
    return launchEnvironmentIsGame(environment);
  }

  bool desktopEntryIsGame(std::string_view appId) {
    return categoriesAreGame(desktopEntryValue(appId, "Categories"));
  }

} // namespace andromeda
