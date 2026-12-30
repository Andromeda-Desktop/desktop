// org.andromeda.Wallpaper1 on a private session bus: what it takes, what it writes and what it signals.
#include "async_file_wait.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/deferred_call.h"
#include "dbus/andromeda/wallpaper_bus_service.h"
#include "dbus/session_bus.h"
#include "lockscreen/lockscreen_settings.h"
#include "tests/test_check.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

  namespace wire = wallpaper_wire;

  // Runs the shell and the caller until `done`.
  void pump(SessionBus& shell, sdbus::IConnection& client, const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      shell.processPendingEvents();
      while (client.processPendingEvent()) {
      }
      for (auto& pending : DeferredCall::takePending()) {
        pending();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    TEST_CHECK(done());
  }

  // The name of the error the shell answered with; empty when it took the call.
  template <typename... Args>
  std::string
  call(SessionBus& shell, sdbus::IConnection& client, sdbus::IProxy& proxy, const char* method, Args... args) {
    std::optional<std::string> answer;
    proxy.callMethodAsync(method)
        .onInterface(wire::kInterface)
        .withArguments(args...)
        .uponReplyInvoke([&answer](std::optional<sdbus::Error> error) {
          answer = error.has_value() ? std::string(error->getName()) : std::string();
        });
    pump(shell, client, [&answer] { return answer.has_value(); });
    return answer.value_or("no answer");
  }

} // namespace

int main() {
  // The user's own settings stay out of it.
  const auto root = std::filesystem::temp_directory_path() / std::format("andromeda-wallpaper-bus-test-{}", ::getpid());
  std::filesystem::create_directories(root / "pictures");
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("ANDROMEDA_DATA_HOME", (root / "data").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  const std::string first = (root / "pictures" / "first.png").string();
  const std::string second = (root / "pictures" / "second.png").string();
  std::ofstream(first) << "first";
  std::ofstream(second) << "second";

  SessionBus shell;
  ConfigService config;
  const WallpaperChoices& choices = wallpaperChoices(config);
  std::vector<WaylandOutput> outputs(2);
  outputs[0].connectorName = "DP-1";
  outputs[1].connectorName = "HDMI-A-1";
  WallpaperBusService service(
      shell, config, [&outputs]() -> const std::vector<WaylandOutput>& { return outputs; }, [] { return true; }
  );

  auto client = sdbus::createSessionBusConnection();
  auto proxy = sdbus::createProxy(
      *client, sdbus::ServiceName{shell.connection().getUniqueName()}, sdbus::ObjectPath{wire::kPath}
  );
  std::vector<std::string> signalled;
  proxy->uponSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .call([&signalled](
                const std::string&, const std::map<std::string, sdbus::Variant>& changed, const std::vector<std::string>&
            ) {
        for (const auto& [property, value] : changed) {
          signalled.push_back(property);
        }
      });
  const auto told = [&signalled](const char* property) { return std::ranges::contains(signalled, property); };

  client->requestName(sdbus::ServiceName{wire::kApp});
  pump(shell, *client, [&service] { return service.appRunning(); });

  const auto ask = [&](const char* method, auto... args) { return call(shell, *client, *proxy, method, args...); };

  // One output, then all of them.
  TEST_CHECK(ask(wire::kApply, std::string("DP-1"), first, false).empty());
  TEST_CHECK(choices.getWallpaperPath("DP-1") == first);
  TEST_CHECK(choices.getWallpaperPath("HDMI-A-1") != first);
  pump(shell, *client, [&told] { return told(wire::kOutputs); });
  TEST_CHECK(ask(wire::kApply, std::string(), second, false).empty());
  TEST_CHECK(choices.getWallpaperPath("DP-1") == second && choices.getWallpaperPath("HDMI-A-1") == second);
  TEST_CHECK(choices.getDefaultWallpaperPath() == second);

  // Refused input changes nothing.
  TEST_CHECK(ask(wire::kApply, std::string("DP-9"), first, false) == wire::kUnknownOutput);
  TEST_CHECK(ask(wire::kApply, std::string(), std::string("first.png"), false) == wire::kBadPath);
  TEST_CHECK(ask(wire::kApply, std::string(), (root / "gone.png").string(), false) == wire::kBadPath);
  TEST_CHECK(ask(wire::kApply, std::string(), (root / "pictures").string(), false) == wire::kBadPath);
  TEST_CHECK(ask(wire::kApply, std::string(), std::string("color:blue-ish"), false) == wire::kBadColor);
  TEST_CHECK(ask(wire::kApply, std::string(), "/" + std::string(wire::kMaxPathBytes, 'a'), false) == wire::kTooLong);
  TEST_CHECK(choices.getDefaultWallpaperPath() == second);
  TEST_CHECK(ask(wire::kApply, std::string(), std::string("color:#102030"), false).empty());
  TEST_CHECK(choices.getDefaultWallpaperPath() == "color:#102030");

  signalled.clear();
  TEST_CHECK(ask(wire::kAddFavorite, std::string(), first).empty());
  TEST_CHECK(choices.isWallpaperFavorite(first));
  // Not the current wallpaper, so it brings no theme.
  TEST_CHECK(!choices.wallpaperFavorite(first)->themeMode.has_value());
  pump(shell, *client, [&told] { return told(wire::kFavorites); });
  std::filesystem::remove(first);
  TEST_CHECK(ask(wire::kRemoveFavorite, first).empty());
  TEST_CHECK(!choices.isWallpaperFavorite(first));

  // A choice that is already the default is not written.
  TEST_CHECK(ask(wire::kSetView, std::string("name_asc"), false).empty());
  TEST_CHECK(!config.stateString("wallpaper_panel", "sort").has_value());
  TEST_CHECK(!config.stateBool("wallpaper_panel", "flatten").has_value());
  TEST_CHECK(ask(wire::kSetView, std::string("date_desc"), true).empty());
  TEST_CHECK(config.stateString("wallpaper_panel", "sort") == "date_desc");
  TEST_CHECK(config.stateBool("wallpaper_panel", "flatten") == true);
  TEST_CHECK(ask(wire::kSetView, std::string("by_size"), true) == wire::kBadValue);

  TEST_CHECK(ask(wire::kSetFillMode, std::string("fit")).empty());
  TEST_CHECK(wallpaperSettings(config.config()).fillMode == WallpaperFillMode::Fit);
  TEST_CHECK(ask(wire::kSetFillMode, std::string("tile")) == wire::kBadValue);

  // The lock screen has a picture and a folder of its own; the empty value is the desktop's again.
  const auto lock = [&config]() -> const LockscreenConfig& { return lockscreenSettings(config.config()); };
  TEST_CHECK(config.setOverride({"lockscreen", "wallpaper_outputs", "DP-1"}, second));
  signalled.clear();
  TEST_CHECK(ask(wire::kApply, std::string(wire::kLockScreen), second, true).empty());
  TEST_CHECK(lock().wallpaper == second);
  TEST_CHECK(lock().wallpaperOutputs.at("DP-1").empty());
  TEST_CHECK(choices.getDefaultWallpaperPath() == "color:#102030");
  pump(shell, *client, [&told] { return told(wire::kLock); });
  TEST_CHECK(ask(wire::kApply, std::string(wire::kLockScreen), (root / "gone.png").string(), false) == wire::kBadPath);
  TEST_CHECK(ask(wire::kApply, std::string(wire::kLockScreen), std::string(), false).empty());
  TEST_CHECK(lock().wallpaper.empty());

  const std::string pictures = (root / "pictures").string();
  const std::string night = (root / "night").string();
  std::filesystem::create_directories(night);
  TEST_CHECK(ask(wire::kSetFolder, std::string(), pictures).empty());
  TEST_CHECK(wallpaperSettings(config.config()).directory == pictures);
  TEST_CHECK(ask(wire::kSetFolder, std::string(wire::kLockScreen), night).empty());
  TEST_CHECK(lock().wallpaperDirectory == night);
  // The desktop's own folder is not written down, so the lock screen follows it when it changes.
  TEST_CHECK(ask(wire::kSetFolder, std::string(wire::kLockScreen), pictures).empty());
  TEST_CHECK(lock().wallpaperDirectory.empty());
  TEST_CHECK(ask(wire::kSetFolder, std::string(), second) == wire::kBadPath);
  TEST_CHECK(ask(wire::kSetFolder, std::string("DP-9"), pictures) == wire::kUnknownOutput);

  removeTree(root);
  return 0;
}
