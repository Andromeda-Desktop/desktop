#include "shell/settings/android_info.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <iterator>
#include <nlohmann/json.hpp>
#include <ranges>

namespace android {
  namespace {

    using nlohmann::json;

    // A value of another type than expected reads as absent.
    std::string text(const json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    bool flag(const json& object, const char* key, bool otherwise) {
      const auto it = object.find(key);
      return it != object.end() && it->is_boolean() ? it->get<bool>() : otherwise;
    }

    std::uint64_t number(const json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_number_unsigned() ? it->get<std::uint64_t>() : 0;
    }

    const json& list(const json& object, const char* key) {
      static const json kNone = json::array();
      const auto it = object.find(key);
      return it != object.end() && it->is_array() ? *it : kNone;
    }

    std::vector<std::string> texts(const json& values) {
      std::vector<std::string> out;
      for (const json& value : values) {
        if (value.is_string()) {
          out.push_back(value.get<std::string>());
        }
      }
      return out;
    }

    // Objects of two texts: what is set, and how it is shown.
    std::vector<std::pair<std::string, std::string>>
    named(const json& values, const char* id, const char* name = "name") {
      std::vector<std::pair<std::string, std::string>> out;
      for (const json& value : values) {
        if (value.is_object() && !text(value, id).empty()) {
          out.emplace_back(text(value, id), text(value, name));
        }
      }
      return out;
    }

    App readApp(const json& object) {
      App app{
          .package = text(object, "package"),
          .name = text(object, "name"),
          .version = text(object, "version"),
          .desktopId = text(object, "app_id"),
          .running = flag(object, "running", false),
          .appBytes = number(object, "app_bytes"),
          .dataBytes = number(object, "data_bytes"),
          .cacheBytes = number(object, "cache_bytes"),
          .window = text(object, "window"),
          .keepSize = flag(object, "keep_size", true),
          .keepRunning = flag(object, "keep_running", false),
          .language = text(object, "language"),
          .languages = named(list(object, "languages"), "tag"),
          .look = text(object, "look"),
          .openLinks = flag(object, "open_links", true),
          .fingerMouse = flag(object, "finger_mouse", false),
          .keys = flag(object, "keys", false),
          .keysBound = static_cast<std::uint32_t>(number(object, "keys_bound")),
          .memory = static_cast<std::uint32_t>(number(object, "memory")),
      };
      if (app.name.empty()) {
        app.name = app.package;
      }
      for (const json& may : list(object, "may_use")) {
        if (may.is_object() && !text(may, "key").empty()) {
          app.mayUse.push_back({
              .key = text(may, "key"),
              .value = text(may, "value"),
              .choices = texts(list(may, "choices")),
          });
        }
      }
      if (const auto it = object.find("size"); it != object.end() && it->is_number()) {
        app.size = it->get<double>();
      }
      if (const auto it = object.find("sharpness"); it != object.end()) {
        app.sharpness = it->is_number() ? it->get<double>() : 0.0;
      }
      if (const auto it = object.find("internet"); it != object.end() && it->is_boolean()) {
        app.internet = it->get<bool>();
      }
      for (const json& mb : list(object, "memory_choices")) {
        if (mb.is_number_unsigned()) {
          app.memoryChoices.push_back(mb.get<std::uint32_t>());
        }
      }
      if (const auto it = object.find("trouble"); it != object.end() && it->is_object()) {
        app.trouble = Trouble{
            .why = text(*it, "why"),
            .time = static_cast<std::int64_t>(number(*it, "time")),
            .log = text(*it, "log"),
        };
      }
      app.cgroup = text(object, "cgroup");
      if (object.contains("connects_to")) {
        app.reached.emplace();
        for (const json& place : list(object, "connects_to")) {
          if (place.is_object() && !text(place, "name").empty()) {
            app.reached->push_back({
                .name = text(place, "name"),
                .time = static_cast<std::int64_t>(number(place, "time")),
                .blocked = flag(place, "blocked", false),
            });
          }
        }
      }
      if (object.contains("install_apps")) {
        app.installApps = flag(object, "install_apps", false);
      }
      if (object.contains("full_access")) {
        app.fullAccess = flag(object, "full_access", false);
      }
      if (object.contains("device")) {
        app.device = text(object, "device");
      }
      app.vpn = flag(object, "vpn", false);
      app.powers = text(object, "powers");
      app.paused = flag(object, "paused", false);
      return app;
    }

    EveryApp readEvery(const json& object) {
      EveryApp every{
          .firstAnswer = text(object, "first_answer"),
          .place = text(object, "place"),
          .places = texts(list(object, "places")),
          .keepSize = flag(object, "keep_size", true),
          .keepRunning = flag(object, "keep_running", true),
          .backSwipe = flag(object, "back_swipe", false),
          .passwordApp = text(object, "password_app"),
          .passwordApps = named(list(object, "password_apps"), "id"),
          .blocked = texts(list(object, "blocked")),
          .fullLogs = flag(object, "full_logs", false),
          .recordConnections = flag(object, "record_connections", false),
          .httpProxy = text(object, "http_proxy"),
          .socksProxy = text(object, "socks_proxy"),
          .onlyProxy = flag(object, "only_proxy", true),
          .device = text(object, "device"),
          .devices = named(list(object, "devices"), "key"),
          .drawWith = text(object, "draw_with"),
      };
      if (const auto it = object.find("folders"); it != object.end() && it->is_object()) {
        for (const auto& [key, seen] : it->items()) {
          if (seen.is_boolean()) {
            every.folders[key] = seen.get<bool>();
          }
        }
      }
      if (object.contains("keep_closed")) {
        every.keepClosed = flag(object, "keep_closed", true);
      }
      if (object.contains("own_root")) {
        every.ownRoot = flag(object, "own_root", false);
      }
      if (object.contains("developer")) {
        every.developer = flag(object, "developer", false);
      }
      return every;
    }

    std::string trimmed(std::string_view text) {
      constexpr std::string_view kSpace = " \t\r\n";
      const auto from = text.find_first_not_of(kSpace);
      return from == std::string_view::npos ? std::string()
                                            : std::string(text.substr(from, text.find_last_not_of(kSpace) - from + 1));
    }

    bool nameChar(char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
    }

  } // namespace

  const App* Runner::find(std::string_view package) const {
    const auto it = std::ranges::find(apps, package, &App::package);
    return it == apps.end() ? nullptr : &*it;
  }

  const Part* Runner::part(std::string_view key) const {
    const auto it = std::ranges::find(parts, key, &Part::key);
    return it == parts.end() ? nullptr : &*it;
  }

  bool Runner::hasPart(std::string_view key) const {
    const Part* found = part(key);
    return found != nullptr && found->added;
  }

  std::optional<Runner> parseRunner(std::string_view source) {
    const json root = json::parse(source, nullptr, false);
    if (!root.is_object() || !root.contains("apps")) {
      return std::nullopt;
    }
    Runner runner;
    for (const json& app : list(root, "apps")) {
      if (app.is_object() && validPackage(text(app, "package"))) {
        runner.apps.push_back(readApp(app));
      }
    }
    for (const json& helper : list(root, "helpers")) {
      if (helper.is_object() && validPackage(text(helper, "package"))) {
        runner.helpers.push_back({
            .package = text(helper, "package"),
            .name = text(helper, "name"),
            .cgroup = text(helper, "cgroup"),
        });
      }
    }
    if (const auto it = root.find("every_app"); it != root.end() && it->is_object()) {
      runner.every = readEvery(*it);
    }
    for (const json& part : list(root, "parts")) {
      if (part.is_object()) {
        runner.parts.push_back({
            .key = text(part, "key"),
            .added = flag(part, "added", false),
            .downloadBytes = number(part, "download_bytes"),
            .update = flag(part, "update", false),
            .push = flag(part, "push", false),
            .deviceCheck = flag(part, "device_check", false),
        });
      }
    }
    return runner;
  }

  void choose(Runner& runner, std::string_view package, std::string_view key, std::string_view value) {
    const bool on = value == "yes";
    const std::string chosen(value == "default" ? std::string_view{} : value);
    if (package.empty()) {
      EveryApp& every = runner.every;
      if (key == "first_answer") {
        every.firstAnswer = value;
      } else if (key == "place") {
        every.place = value;
      } else if (key == "keep_size") {
        every.keepSize = on;
      } else if (key == "keep_running") {
        every.keepRunning = on;
      } else if (key == "back_swipe") {
        every.backSwipe = on;
      } else if (key == "full_logs") {
        every.fullLogs = on;
      } else if (key == "keep_closed") {
        every.keepClosed = on;
      } else if (key == "own_root") {
        every.ownRoot = on;
      } else if (key == "developer") {
        every.developer = on;
      } else if (key == "record_connections") {
        every.recordConnections = on;
      } else if (key == "http_proxy") {
        every.httpProxy = chosen;
      } else if (key == "socks_proxy") {
        every.socksProxy = chosen;
      } else if (key == "only_proxy") {
        every.onlyProxy = on;
      } else if (key == "device") {
        every.device = value;
      } else if (key == "draw_with") {
        every.drawWith = value;
      } else if (key == "password_app") {
        every.passwordApp = chosen;
      } else if (key == "google.push" || key == "google.device-check") {
        if (const auto it = std::ranges::find(runner.parts, "google", &Part::key); it != runner.parts.end()) {
          (key == "google.push" ? it->push : it->deviceCheck) = on;
        }
      } else if (key == "blocked") {
        every.blocked.clear();
        for (const auto part : std::views::split(value, ' ')) {
          if (!part.empty()) {
            every.blocked.emplace_back(std::string_view(part));
          }
        }
      } else if (key.starts_with("folder.")) {
        if (const auto it = every.folders.find(std::string(key.substr(7))); it != every.folders.end()) {
          it->second = on;
        }
      }
      return;
    }
    const auto found = std::ranges::find(runner.apps, package, &App::package);
    if (found == runner.apps.end()) {
      return;
    }
    App& app = *found;
    const auto number = [value](auto& into) {
      std::from_chars(value.data(), value.data() + value.size(), into);
    };
    if (key == "window") {
      app.window = value;
    } else if (key == "keep_size") {
      app.keepSize = on;
    } else if (key == "size") {
      app.size.reset();
      if (value != "default") {
        double size = 1.0;
        number(size);
        app.size = size;
      }
    } else if (key == "sharpness") {
      double times = 0.0;
      number(times);
      app.sharpness = times;
    } else if (key == "internet") {
      app.internet = on;
    } else if (key == "install_apps") {
      app.installApps = on;
    } else if (key == "full_access") {
      app.fullAccess = on;
    } else if (key == "vpn") {
      app.vpn = on;
    } else if (key == "powers") {
      app.powers = chosen;
    } else if (key == "paused") {
      app.paused = on;
    } else if (key == "device") {
      app.device = chosen;
    } else if (key == "keep_running") {
      app.keepRunning = on;
    } else if (key == "language") {
      app.language = chosen;
    } else if (key == "look") {
      app.look = chosen;
    } else if (key == "open_links") {
      app.openLinks = on;
    } else if (key == "finger_mouse") {
      app.fingerMouse = on;
    } else if (key == "keys") {
      app.keys = on;
    } else if (key == "memory") {
      number(app.memory);
    } else if (const auto may = std::ranges::find(app.mayUse, key, &MayUse::key); may != app.mayUse.end()) {
      may->value = value;
    }
  }

  bool validPackage(std::string_view name) {
    return name.size() <= 255 && name.contains('.') && !name.starts_with('.') && !name.ends_with('.')
        && !name.contains("..") && std::ranges::all_of(name, nameChar);
  }

  bool validApkName(std::string_view name) {
    return name.size() <= 200 && name.ends_with(".apk") && !name.starts_with('.')
        && std::ranges::all_of(name, [](char c) { return nameChar(c) || c == '-'; });
  }

  std::optional<std::vector<PhoneApp>> parsePhoneApps(std::string_view source) {
    const json root = json::parse(source, nullptr, false);
    if (!root.is_object() || !root.contains("apps")) {
      return std::nullopt;
    }
    std::vector<PhoneApp> apps;
    for (const json& object : list(root, "apps")) {
      if (!object.is_object() || !validPackage(text(object, "package"))) {
        continue;
      }
      PhoneApp app{
          .package = text(object, "package"),
          .name = trimmed(text(object, "name")),
          .version = text(object, "version"),
          .versionCode = number(object, "version_code"),
          .bytes = number(object, "bytes"),
      };
      if (app.name.empty()) {
        app.name = app.package;
      }
      if (const auto code = object.find("code"); code != object.end() && code->is_object()) {
        for (const auto& [chip, libraries] : code->items()) {
          if (libraries.is_array() && !libraries.empty()) {
            app.chips.push_back(chip);
          }
        }
      }
      apps.push_back(std::move(app));
    }
    std::ranges::sort(apps, [](const PhoneApp& a, const PhoneApp& b) {
      return std::ranges::lexicographical_compare(a.name, b.name, {}, ::tolower, ::tolower);
    });
    return apps;
  }

  bool runsHere(const PhoneApp& app, bool phoneOnlyPart) {
    const auto made = [&app](std::string_view chip) { return std::ranges::contains(app.chips, chip); };
    return app.chips.empty() || made("x86_64") || (phoneOnlyPart && made("arm64-v8a"));
  }

  Inspected parseInspected(std::string_view source) {
    Inspected out;
    for (const auto part : std::views::split(source, '\n')) {
      const std::string_view line(part);
      const auto space = line.find(' ');
      const std::string_view key = line.substr(0, space);
      const std::string value = space == std::string_view::npos ? std::string() : trimmed(line.substr(space + 1));
      if (key == "package") {
        out.package = value;
      } else if (key == "label") {
        out.label = value;
      } else if (key == "version-name") {
        out.version = value;
      } else if (key == "installed-version-name") {
        out.installedVersion = value;
      } else if (key == "refused") {
        out.refused = true;
      } else if (key == "native-code") {
        out.phoneOnly = value == "needs-arm-translation";
      } else if (key == "signature") {
        out.unsignedFile = true;
      } else if (key == "signers-differ") {
        out.otherSigner = true;
      }
    }
    if (out.label.empty()) {
      out.label = out.package;
    }
    return out;
  }

  std::optional<std::vector<Problem>> parseDoctor(std::string_view source) {
    const json root = json::parse(source, nullptr, false);
    if (!root.is_object() || !root.contains("checks")) {
      return std::nullopt;
    }
    std::vector<Problem> problems;
    for (const json& check : list(root, "checks")) {
      if (!check.is_object()) {
        continue;
      }
      const std::string status = text(check, "status");
      const std::string kind = text(check, "id");
      if (kind == "hub" || kind == "path") {
        continue; // the runner's own window and its use in a terminal: Settings needs neither
      }
      if (status == "warn" || status == "error" || flag(check, "fixable", false)) {
        problems.push_back({
            .kind = kind,
            .fixable = flag(check, "fixable", false),
        });
      }
    }
    return problems;
  }

  std::string megabytes(std::uint64_t bytes) {
    constexpr double kMb = 1024.0 * 1024.0;
    const double mb = static_cast<double>(bytes) / kMb;
    if (mb < 1.0) {
      return {};
    }
    return mb < 1000.0 ? std::format("{:.0f} MB", mb) : std::format("{:.1f} GB", mb / 1024.0);
  }

  std::string reason(std::string_view output) {
    std::string last;
    for (const auto part : std::views::split(output, '\n')) {
      if (std::string line = trimmed(std::string_view(part)); !line.empty()) {
        last = std::move(line);
      }
    }
    constexpr std::string_view kName = "droiduin: ";
    return last.starts_with(kName) ? last.substr(kName.size()) : last;
  }

} // namespace android
