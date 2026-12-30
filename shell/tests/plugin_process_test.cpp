#include "core/process/async_process_manager.h"
#include "core/process/process.h"
#include "protocols/toml.h"
#include "render/core/color.h"
#include "scripting/luau_host.h"
#include "scripting/script_api_context.h"
#include "ui/palette.h"
#include "tests/test_main.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <utility>

namespace {

  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "plugin_process_test: {}", message);
    }
    return condition;
  }

} // namespace

TEST_MAIN(plugin_process) {
  scripting::ScriptApiContext api;
  api.setConfigSnapshot(std::make_shared<const toml::table>(toml::parse("[shell]\noffline_mode = true")));
  api.setWallpaperPaths({{"DP-1", "/tmp/wallpaper.png"}});
  LuauHost host(api, "test/plugin:service");

  std::mutex mutex;
  std::condition_variable ready;
  std::optional<process::RunResult> result;
  int callbackRef = 0;
  host.setAsyncCommandResultHandler([&](std::uint64_t /*hostId*/, int ref, process::RunResult commandResult) {
    {
      std::scoped_lock lock(mutex);
      callbackRef = ref;
      result = std::move(commandResult);
    }
    ready.notify_one();
  });

  const bool denied = host.exec("=denied", R"(
local ok, err = pcall(andromeda.runAsync, { "true" })
assert(not ok and string.find(err, "process", 1, true), err)
)");
  if (!expect(denied, "runAsync without the process permission should be denied")) {
    return 1;
  }
  host.setPermissions({.process = true, .environment = true});
  const bool hostGlobalIgnored = host.exec("=host-global", R"(
__noctalia_host = nil
assert(noctalia == andromeda)
assert(andromeda.getenv("HOME"))
)");
  if (!expect(hostGlobalIgnored, "a script global must not replace the host the permission gate reads")) {
    return 1;
  }

  constexpr auto source = R"(
assert(not andromeda.runAsync(""))
assert(andromeda.runAsync(
  { "printf", "%s", "owner/repo; printf injected" },
  function(_) end,
  5000
))
assert(andromeda.getSetting("shell.offline_mode"))
assert(andromeda.wallpaperPath("DP-1") == "/tmp/wallpaper.png")
assert(andromeda.wallpaperPath("missing") == nil)
assert(type(andromeda.getColor("primary")) == "string")
assert(string.len(andromeda.getColor("primary")) == 7)
assert(string.sub(andromeda.getColor("primary"), 1, 1) == "#")
assert(andromeda.getColor("surface") ~= nil)
assert(andromeda.getColor("on_surface") ~= nil)
assert(andromeda.getColor("missing_role") == nil)
andromeda.setWallpaperMask("DP-1", {
  path = "/tmp/mask.png",
  wallpaperPath = "/tmp/wallpaper.png",
})
andromeda.setWallpaperMask("DP-1", nil)
)";
  if (!expect(host.exec("=direct-argv", source), "argv call should be accepted")) {
    return 1;
  }

  std::unique_lock lock(mutex);
  // No main loop here: spend this thread's time dispatching the process manager.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!result.has_value() && std::chrono::steady_clock::now() < deadline) {
    lock.unlock();
    process::AsyncProcessManager::instance().pumpOnce(std::chrono::milliseconds(20));
    lock.lock();
  }
  const bool completed = result.has_value();
  if (!expect(completed, "argv process should complete")) {
    return 1;
  }
  process::RunResult commandResult = std::move(*result);
  const int ref = callbackRef;
  lock.unlock();

  bool ok = true;
  ok = expect(commandResult.exitCode == 0, "argv process should exit successfully") && ok;
  ok = expect(
           commandResult.out == "owner/repo; printf injected", "shell metacharacters must remain inside one argv value"
       )
      && ok;
  ok = expect(commandResult.err.empty(), "argv process should not write stderr") && ok;
  ok = expect(
           host.callAsyncCommandCallback(ref, commandResult, std::chrono::milliseconds(50)),
           "result callback should receive the completed process"
       )
      && ok;

  // getColor tracks active palette updates and returns nil for unknown roles
  const Palette originalPalette = palette;
  Palette testPalette = originalPalette;
  testPalette.accent = rgba(1.0F, 0.0F, 0.0F, 1.0F);
  setPalette(testPalette);
  ok = expect(
           host.exec("=get-color", "assert(andromeda.getColor('primary') == '#FF0000')\n"),
           "getColor should return updated color from active palette"
       )
      && ok;
  setPalette(originalPalette);
  ok = expect(
           host.exec(
               "=get-color-restored",
               "assert(andromeda.getColor('primary') ~= '#FF0000')\n"
               "assert(andromeda.getColor('invalid_role') == nil)\n"
           ),
           "getColor should track restored palette and return nil for invalid roles"
       )
      && ok;

  return ok ? 0 : 1;
}
