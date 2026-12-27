#include "app/safe_mode.h"

#include "config/config_service.h"
#include "config/safe_layer.h"
#include "core/files/resource_paths.h"
#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/crash_times.h"
#include "protocols/guarded_read.h"
#include "protocols/xdg_dirs.h"
#include "scripting/plugin_manifest.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "util/file_utils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace safe_mode {

  namespace {

    constexpr Logger kLog("safe-mode");
    Level gLevel = Level::Off;

    using Path = std::span<const std::string_view>;

    struct Key {
      std::array<std::string_view, 3> parts{};
      [[nodiscard]] Path path() const {
        std::size_t size = 0;
        while (size < parts.size() && !parts[size].empty()) {
          ++size;
        }
        return Path(parts).first(size);
      }
    };

    // What Safe leaves out. Each loads code, a picture, a file or an answer from the network, or starts a command.
    constexpr std::array kLeftOut{
        Key{{"bar"}},
        Key{{"widget"}},
        Key{{"desktop_widgets"}},
        Key{{"lockscreen_widgets"}},
        Key{{"plugins"}},
        Key{{"plugin_settings"}},
        Key{{"hooks"}},
        Key{{"hot_corners"}},
        Key{{"wallpaper"}},
        Key{{"weather"}},
        Key{{"calendar"}},
        Key{{"theme", "desktop_theme"}},
        Key{{"shell", "avatar_path"}},
        Key{{"shell", "panel"}},
        Key{{"shell", "session"}},
        Key{{"shell", "launcher", "dmenu"}},
        Key{{"shell", "launcher", "providers"}},
        Key{{"shell", "screenshot", "pipe_to_command"}},
        Key{{"shell", "screenshot", "pipe_command"}},
    };

    // What Bare keeps: how the user reads and types, when the computer locks, and what they keep private.
    constexpr std::array kKept{
        Key{{"accessibility"}},
        Key{{"on_screen_keyboard"}},
        Key{{"lockscreen"}},
        Key{{"idle"}},
        Key{{"storage"}},
        Key{{"theme", "mode"}},
        Key{{"shell", "lang"}},
        Key{{"shell", "time_format"}},
        Key{{"shell", "date_format"}},
        Key{{"shell", "offline_mode"}},
        Key{{"shell", "clipboard_enabled"}},
        Key{{"shell", "screen_time_enabled"}},
        Key{{"shell", "corner_radius_scale"}},
    };

    void erase(toml::table& table, Path path) {
      toml::table* at = &table;
      for (const std::string_view part : path.first(path.size() - 1)) {
        at = (*at)[part].as_table();
        if (at == nullptr) {
          return;
        }
      }
      at->erase(path.back());
    }

    void copy(const toml::table& from, toml::table& to, Path path) {
      const toml::table* source = &from;
      for (const std::string_view part : path.first(path.size() - 1)) {
        source = (*source)[part].as_table();
        if (source == nullptr) {
          return;
        }
      }
      const toml::node* value = source->get(path.back());
      if (value == nullptr) {
        return;
      }
      toml::table* target = &to;
      for (const std::string_view part : path.first(path.size() - 1)) {
        target = target->emplace<toml::table>(part).first->second.as_table();
      }
      target->insert_or_assign(path.back(), *value);
    }

    toml::table keptPart(const toml::table& user, Level level) {
      if (level == Level::Safe) {
        toml::table out = user;
        for (const Key& key : kLeftOut) {
          erase(out, key.path());
        }
        return out;
      }
      toml::table out;
      for (const Key& key : kKept) {
        copy(user, out, key.path());
      }
      return out;
    }

    // An idle step that runs the user's own command goes; without any left the built-in ones dim, blank and lock.
    void eraseIdleCommands(toml::table& settings) {
      toml::table* steps = settings.at_path("idle.behavior").as_table();
      if (steps == nullptr) {
        return;
      }
      std::vector<std::string> own;
      for (auto&& [name, node] : *steps) {
        toml::table* step = node.as_table();
        if (step == nullptr || (*step)["action"].value_or(std::string_view{}) == "command") {
          own.emplace_back(name.str());
          continue;
        }
        step->erase("command");
        step->erase("resume_command");
      }
      for (const std::string& name : own) {
        steps->erase(name);
      }
    }

    void applyLayout(toml::table& settings, std::string_view layout) {
      const desktop_layout::Snapshot defaults{.bars = {BarConfig{}}};
      for (const auto& [path, value] : desktop_layout::writes(layout, defaults)) {
        if (path.front() == "bar" || path.front() == "widget" || path.front() == "shell") {
          ConfigService::insertValue(settings, path, value);
        }
      }
    }

    // Everything a start reads of the user's files, read once in a process that may die of it.
    constexpr std::chrono::seconds kReadLimit{2};
    bool filesAreReadable() {
      return andromeda::guardedRead(
                 kReadLimit, [] {
                   const ConfigService config;
                   return std::string("ok");
                 }
      ).has_value();
    }

    // What crashed may be a saved history, so this shell reads and writes none of them (FileUtils::stateDir()).
    void setAsideHistories(const std::filesystem::path& home) {
      std::error_code ec;
      std::filesystem::remove_all(home, ec);
      std::filesystem::create_directories(home / "state", ec);
      if (ec) {
        kLog.warn("cannot make {}: {}", home.string(), ec.message());
        return;
      }
      FileUtils::setHistoryDir((home / "state").string());
    }

  } // namespace

  State parseState(std::string_view text, double now) {
    const std::size_t space = text.find(' ');
    const std::string_view name = text.substr(0, space);
    const Level level = name == "safe" ? Level::Safe : name == "bare" ? Level::Bare : Level::Off;
    double since = 0.0;
    if (level == Level::Off || space == std::string_view::npos) {
      return {};
    }
    const std::string_view time = text.substr(space + 1);
    const auto [rest, error] = std::from_chars(time.data(), time.data() + time.size(), since);
    // A time from the future is of an earlier boot.
    if (error != std::errc{} || since > now) {
      return {};
    }
    return {.level = level, .since = since};
  }

  std::string stateText(const State& state) {
    return std::format("{} {:.2f}\n", state.level == Level::Bare ? "bare" : "safe", state.since);
  }

  State decide(std::string_view crashes, const State& before, double now) {
    using andromeda::crash_times::count;
    if (before.level == Level::Off) {
      return count(crashes, now - kWindowSeconds, now) >= kCrashesToSafe ? State{.level = Level::Safe, .since = now}
                                                                         : State{};
    }
    if (before.level == Level::Safe
        && count(crashes, std::max(before.since, now - kBareWindowSeconds), now) >= kCrashesToBare) {
      return {.level = Level::Bare, .since = now};
    }
    return before;
  }

  std::filesystem::path crashFile() {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path{} : std::filesystem::path(runtime) / "andromeda-shell-crashes";
  }

  std::filesystem::path stateFile() {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path{} : std::filesystem::path(runtime) / "andromeda-safe-mode";
  }

  std::string_view layoutOf(const toml::table& user) {
    const toml::table* bars = user["bar"].as_table();
    const toml::table* first = nullptr;
    if (bars != nullptr) {
      if (const toml::array* order = (*bars)["order"].as_array(); order != nullptr && !order->empty()) {
        first = (*bars)[order->front().value_or(std::string_view{})].as_table();
      }
      for (auto at = bars->begin(); first == nullptr && at != bars->end(); ++at) {
        first = at->second.as_table();
      }
    }
    if (first != nullptr && !(*first)["islands"].value_or(true)) {
      return (*first)["position"].value_or(std::string_view{"top"}) == "bottom" ? "windows" : "macos";
    }
    return user.at_path("dock.enabled").value_or(true) ? "andromeda" : "tiling";
  }

  toml::table settings(const toml::table& user, Level level) {
    if (level == Level::Off) {
      return user;
    }
    toml::table out = keptPart(user, level);
    eraseIdleCommands(out);
    // The desktop stays where the user expects it: the built-in form of their layout.
    applyLayout(out, layoutOf(user));
    out.insert_or_assign(
        "wallpaper",
        toml::table{
            {"default", toml::table{{"path", paths::assetPath("andromeda-wallpaper.png").string()}}},
            {"transition", toml::array{}},
        }
    );
    out.insert_or_assign("desktop_widgets", toml::table{{"enabled", false}});
    out.insert_or_assign("weather", toml::table{{"enabled", false}});
    return out;
  }

  toml::table hidden(const toml::table& table, Level level) {
    toml::table out;
    if (level == Level::Safe) {
      for (const Key& key : kLeftOut) {
        copy(table, out, key.path());
      }
    } else if (level == Level::Bare) {
      out = table;
      for (const Key& key : kKept) {
        erase(out, key.path());
      }
    }
    // The card's switches choose the plugins of the next normal start.
    erase(out, Key{{"plugins", "enabled"}}.path());
    if (const toml::table* plugins = out["plugins"].as_table(); plugins != nullptr && plugins->empty()) {
      out.erase("plugins");
    }
    return out;
  }

  void begin() {
    const std::string runtime = xdg::runtimeDir();
    if (runtime.empty()) {
      return;
    }
    const double now = andromeda::crash_times::now();
    const State before = parseState(andromeda::crash_times::read(stateFile()), now);
    const State state = decide(andromeda::crash_times::read(crashFile()), before, now);
    gLevel = state.level;
    if (state.level == Level::Off) {
      return;
    }
    if (state != before) {
      (void)andromeda::writeFileReplacing(stateFile(), stateText(state), 0600);
    }
    kLog.warn(
        "safe mode{}: the shell crashed repeatedly; plugins, extras and histories are off",
        state.level == Level::Bare ? ", with the built-in settings" : ""
    );
    const std::filesystem::path home = std::filesystem::path(runtime) / "andromeda" / "safe-mode";
    setAsideHistories(home);
    std::string scratch;
    if (!filesAreReadable()) {
      kLog.warn("the user's settings stop whoever reads them; this session uses the built-in ones");
      scratch = (home / "config").string();
      // No first-run wizard.
      (void)andromeda::writeFileReplacing(home / "config" / "settings" / ".setup-complete", "", 0600, 0700);
    }
    safe_layer::set({
        .apply = [level = state.level](const toml::table& user) { return settings(user, level); },
        .hidden = [level = state.level](const toml::table& table) { return hidden(table, level); },
        .scratch = std::move(scratch),
    });
  }

  Level level() { return gLevel; }

  std::string pluginName(std::string_view id) {
    const std::string_view folder = id.substr(id.find('/') + 1);
    std::vector<std::filesystem::path> roots{std::filesystem::path(FileUtils::dataDir()) / "plugins"};
    std::error_code ec;
    const std::filesystem::path sources = std::filesystem::path(FileUtils::userStateDir()) / "plugins" / "materialized";
    for (std::filesystem::directory_iterator at(sources, ec), end; !ec && at != end; at.increment(ec)) {
      roots.push_back(at->path());
    }
    for (const std::filesystem::path& root : roots) {
      std::string error;
      const auto manifest = scripting::parsePluginManifest(root / folder / "plugin.toml", &error);
      if (manifest.has_value() && manifest->id == id && !manifest->name.empty()) {
        return manifest->name;
      }
    }
    std::string name(folder);
    std::ranges::replace(name, '-', ' ');
    std::ranges::replace(name, '_', ' ');
    if (!name.empty() && name.front() >= 'a' && name.front() <= 'z') {
      name.front() = static_cast<char>(name.front() - 'a' + 'A');
    }
    return name;
  }

  void forget() {
    std::error_code ec;
    std::filesystem::remove(crashFile(), ec);
    std::filesystem::remove(stateFile(), ec);
  }

} // namespace safe_mode
