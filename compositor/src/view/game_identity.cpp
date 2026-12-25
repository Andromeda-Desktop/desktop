#include "view/game_identity.h"

#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <functional>
#include <fstream>
#include <string>
#include <vector>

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

    // The value of `key` in the entry's first group, or empty.
    std::string entryValue(const std::string& path, std::string_view key) {
      std::ifstream in(path);
      bool inGroup = false;
      for (std::string line; std::getline(in, line);) {
        if (line.starts_with('[')) {
          if (inGroup) {
            break;
          }
          inGroup = true;
        } else if (inGroup && line.size() > key.size() && line.starts_with(key) && line[key.size()] == '=') {
          return line.substr(key.size() + 1);
        }
      }
      return {};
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
    // The id comes from the client: only a plain file name may reach the path.
    if (appId.empty() || appId.contains('/') || appId.starts_with('.')) {
      return false;
    }
    std::vector<std::string> dirs = {xdg::dataHome()};
    for (const std::string& dir : xdg::dataDirs()) {
      dirs.push_back(dir);
    }
    for (const std::string& name : {std::string(appId), lower(appId)}) {
      for (const std::string& dir : dirs) {
        if (const std::string categories = entryValue(std::format("{}/applications/{}.desktop", dir, name), "Categories");
            !categories.empty()) {
          return categoriesAreGame(categories);
        }
      }
    }
    return false;
  }

} // namespace andromeda
