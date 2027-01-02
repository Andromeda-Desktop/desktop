#pragma once

#include "dbus/link/phone_apps.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What the Android runner (`droiduin settings`, docs/settings-page.md there) and a phone's Link (/Apps/.index.json)
// say about apps, as the Android apps page shows it. Both are read as data from outside: anything odd is left out.
namespace android {

  // One thing an app may use, as "camera", with the answer as it stands and those on offer.
  struct MayUse {
    std::string key;
    std::string value;
    std::vector<std::string> choices;
    std::int64_t used = 0; // seconds since 1970; 0: the app never had the real thing

    bool operator==(const MayUse&) const = default;
  };

  // How an app's last run went wrong.
  struct Trouble {
    std::string why;
    std::int64_t time = 0;
    std::string log;

    bool operator==(const Trouble&) const = default;
  };

  // Somewhere an app connected to.
  struct Place {
    std::string name;
    std::int64_t time = 0;
    bool blocked = false;

    bool operator==(const Place&) const = default;
  };

  struct App {
    std::string package;
    std::string name;
    std::string version;
    std::string desktopId; // without ".desktop"
    bool running = false;
    std::uint64_t appBytes = 0;
    std::uint64_t dataBytes = 0;
    std::uint64_t cacheBytes = 0;
    std::vector<MayUse> mayUse;
    std::string window; // auto, resizable, ratio:<w>:<h> or size:<w>x<h>
    bool keepSize = true;
    std::optional<double> size;      // of text and buttons; unset: like the desktop
    std::optional<double> sharpness; // times the window's pixels it draws; 0: as every app, unset: an older runner
    std::optional<bool> internet;    // unset: it never asks for it
    bool keepRunning = false;
    std::string language;                                       // empty: like the desktop
    std::vector<std::pair<std::string, std::string>> languages; // tag, name
    std::string look;                                           // light, dark, or empty
    bool openLinks = true;
    bool fingerMouse = false;
    std::optional<bool> fullRate; // only a game has it
    bool keys = false;
    std::uint32_t keysBound = 0;
    std::uint32_t memory = 0; // MB
    std::vector<std::uint32_t> memoryChoices;
    std::optional<Trouble> trouble;
    std::string cgroup;                        // of its own scope while it runs in one, else empty
    std::optional<std::vector<Place>> reached; // in the last day, latest first; unset: an older runner
    std::optional<bool> installApps;           // these four are unset with an older runner
    std::optional<bool> fullAccess;
    std::optional<std::string> device; // a key of EveryApp::devices, or empty: as for every app
    bool vpn = false;
    std::string powers; // over the other Android apps: "allow", "ask" or "no"; empty: it never asked
    bool paused = false;

    bool operator==(const App&) const = default;
  };

  // One of the runner's own apps that runs now, such as Google sign-in.
  struct Helper {
    std::string package;
    std::string name;
    std::string cgroup;

    bool operator==(const Helper&) const = default;
  };

  struct EveryApp {
    std::string firstAnswer; // ask, stand-in or no
    std::string place;
    std::vector<std::string> places;
    bool keepSize = true;
    bool keepRunning = true;
    bool backSwipe = false;
    std::map<std::string, bool> folders;
    std::string passwordApp;                                       // its id, or empty
    std::vector<std::pair<std::string, std::string>> passwordApps; // id, name
    std::vector<std::string> blocked;
    bool fullLogs = false;
    bool recordConnections = false;
    std::string httpProxy;  // host:port, or empty
    std::string socksProxy; // host:port, or empty
    bool onlyProxy = true;
    std::string device;                                       // a key of `devices`
    std::vector<std::pair<std::string, std::string>> devices; // key, name; empty: an older runner
    std::string drawWith;                                     // auto, vulkan, gl or raster; empty: an older runner

    std::optional<bool> keepClosed; // a closed app sleeps where the user left it; unset: an older runner
    std::optional<bool> ownRoot;    // apps that look for root find one of their own; unset: an older runner
    std::optional<bool> developer;  // Android Studio and adb reach the apps; unset: an older runner

    bool operator==(const EveryApp&) const = default;
  };

  struct Part {
    std::string key;
    bool added = false;
    std::uint64_t downloadBytes = 0; // 0: not known
    // Of `google`, once added.
    bool update = false; // adding it again brings a newer one
    bool push = false;
    bool deviceCheck = false;

    bool operator==(const Part&) const = default;
  };

  struct Runner {
    std::vector<App> apps;
    std::vector<Helper> helpers;
    EveryApp every;
    std::vector<Part> parts;

    [[nodiscard]] const App* find(std::string_view package) const;
    [[nodiscard]] const Part* part(std::string_view key) const;
    [[nodiscard]] bool hasPart(std::string_view key) const;
    bool operator==(const Runner&) const = default;
  };

  // Nothing for a text that is no such object.
  [[nodiscard]] std::optional<Runner> parseRunner(std::string_view json);

  // Puts the choice `settings set` takes as `key` `value`, of one app or (empty package) of every app, into `runner`.
  void choose(Runner& runner, std::string_view package, std::string_view key, std::string_view value);

  // What `droiduin inspect` says of an app file.
  struct Inspected {
    std::string package;
    std::string label;
    std::string version;
    std::string installedVersion; // empty: it is not here yet
    bool refused = false;         // it can't be installed
    bool phoneOnly = false;       // refused, but not with the part for apps made only for phones
    bool unsignedFile = false;    // nobody signed it, or it was changed after that
    bool otherSigner = false;     // the installed one is by someone else

    bool operator==(const Inspected&) const = default;
  };
  [[nodiscard]] Inspected parseInspected(std::string_view text);

  // A check of `droiduin doctor --json` that isn't fine.
  struct Problem {
    std::string kind; // the check's id, such as "pipewire"
    bool fixable = false;

    bool operator==(const Problem&) const = default;
  };
  [[nodiscard]] std::optional<std::vector<Problem>> parseDoctor(std::string_view json);

  // "366 MB", "1.2 GB"; less than one is "Under 1 MB" from the caller's words, so 0 comes back empty.
  [[nodiscard]] std::string megabytes(std::uint64_t bytes);
  // The last line of what the runner said, without its name in front.
  [[nodiscard]] std::string reason(std::string_view output);

  // An app's last use of something of the user's. `now`: it has it at this moment.
  struct Used {
    const App* app = nullptr;
    std::string key; // MayUse::key
    std::int64_t when = 0;
    bool now = false;
  };
  // Newest first, those in use now before all. `recording`: pairs of app name and key that PipeWire shows right now.
  [[nodiscard]] std::vector<Used>
  recentlyUsed(const Runner& runner, const std::vector<std::pair<std::string, std::string>>& recording);

} // namespace android
