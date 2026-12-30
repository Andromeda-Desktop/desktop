// A sample plugin's launcher rows end to end through its own script: the actions and the preview it lists, and one of
// them run, which publishes new rows.
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "launcher/plugin_launcher_provider.h"
#include "notification/notification_manager.h"
#include "notification/notifications.h"
#include "scripting/plugin_runtime_context.h"
#include "scripting/script_api_context.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

  constexpr const char* kScript = R"(
local done = {}
local last = ""
local function publish(text)
  launcher.setResults(text, {
    { id = "milk", title = done.milk and "Milk, bought" or "Milk", enter = "Copy", preview = "Two bottles",
      actions = {
        { id = "done", title = "Mark as Bought", glyph = "check", key = "pin", keepOpen = true },
        { id = "drop", title = "Take off the List", key = "delete", danger = true, confirm = true },
        { id = "", title = "No id" }, { id = "untitled" }, "not a table",
      } },
    { id = "bread", title = "Bread" },
  })
end
function onQuery(text)
  last = text
  publish(text)
end
function onAction(id, action)
  if action == "done" then
    done[id] = true
    publish(last)
  end
end
)";

  constexpr const char* kSlowScript = R"(
function onQuery(text)
  if text ~= "rows" then
    while true do end
  end
  launcher.setResults(text, { { id = "one", title = "One" } })
end
function onActivate(id)
end
)";

} // namespace

TEST_MAIN(plugin_launcher_provider) {
  i18n::Service::instance().init("en");
  const auto dir = std::filesystem::temp_directory_path() / std::format("plugin-launcher-{}", getpid());
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "list.luau") << kScript;
  {
    scripting::ScriptApiContext api;
    PluginLauncherProvider provider(
        scripting::PluginRuntimeContext{.entryId = "test/list:rows", .sourcePath = dir / "list.luau", .pluginDir = dir,
                                        .settings = {}, .scriptApi = api},
        PluginLauncherProviderOptions{.displayName = "List", .prefix = "list", .glyph = "list", .categories = {}}
    );
    int answers = 0;
    provider.setResultsChangedCallback([&answers] { ++answers; });
    provider.initialize();
    const auto wait = [&answers](int count) {
      for (int i = 0; i < 1000 && answers < count; ++i) {
        for (const auto& call : DeferredCall::takePending()) {
          call();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      TEST_CHECK(answers >= count);
    };
    (void)provider.query("x");
    wait(1);
    auto rows = provider.query("x");
    TEST_CHECK(rows.size() == 2 && rows[0].title == "Milk");
    TEST_CHECK(rows[0].preview && provider.previewText(rows[0]) == "Two bottles");
    TEST_CHECK(!rows[1].preview && provider.previewText(rows[1]).empty() && provider.actions(rows[1]).empty());

    // Enter first, by the name the script gave it; what has no id or title is left out.
    const auto actions = provider.actions(rows[0]);
    TEST_CHECK(actions.size() == 3 && actions[0].id == "open" && actions[0].title == "Copy");
    TEST_CHECK(actions[1].title == "Mark as Bought" && actions[1].key == LauncherActionKey::Pin && !actions[1].danger);
    TEST_CHECK(actions[2].key == LauncherActionKey::Delete && actions[2].danger && actions[2].askAgain);

    // The script runs the action and answers with what it changed.
    TEST_CHECK(provider.runAction(rows[0], actions[1].id) == LauncherActionOutcome::Stay);
    wait(2);
    TEST_CHECK(provider.query("x").front().title == "Milk, bought");
    TEST_CHECK(provider.runAction(rows[0], actions[2].id) == LauncherActionOutcome::Close);
    TEST_CHECK(provider.runAction(rows[0], "nobody") == LauncherActionOutcome::Ignored);
    TEST_CHECK(provider.runAction(rows[1], actions[1].id) == LauncherActionOutcome::Ignored);
  }
  {
    // A plugin that stopped responding is disabled: Enter on a row it left says so and the launcher stays open.
    std::ofstream(dir / "slow.luau") << kSlowScript;
    NotificationManager notifications;
    notify::setInstance(&notifications);
    std::vector<std::string> told;
    notifications.addEventCallback([&told](const Notification& n, NotificationEvent event) {
      if (event == NotificationEvent::Added) {
        told.push_back(n.body);
      }
    });
    scripting::ScriptApiContext api;
    PluginLauncherProvider provider(
        scripting::PluginRuntimeContext{.entryId = "test/slow:rows", .sourcePath = dir / "slow.luau", .pluginDir = dir,
                                        .settings = {}, .scriptApi = api},
        PluginLauncherProviderOptions{.displayName = "Slow", .prefix = "slow", .glyph = "list", .categories = {}}
    );
    int closes = 0;
    int answers = 0;
    provider.setActivationDoneCallback([&closes](const std::string&, bool) { ++closes; });
    provider.setResultsChangedCallback([&answers] { ++answers; });
    provider.initialize();
    const auto settle = [](const auto& done) {
      for (int i = 0; i < 1000 && !done(); ++i) {
        for (const auto& call : DeferredCall::takePending()) {
          call();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      TEST_CHECK(done());
    };
    (void)provider.query("rows");
    settle([&answers] { return answers == 1; });
    const auto rows = provider.query("rows");
    TEST_CHECK(rows.size() == 1);
    int asked = 0;
    settle([&] {
      (void)provider.query(std::format("hang {}", ++asked));
      return !told.empty();
    });
    while (!notifications.all().empty()) {
      (void)notifications.close(notifications.all().front().id);
    }
    told.clear();
    TEST_CHECK(!provider.activate(rows[0]));
    TEST_CHECK(told.size() == 1 && closes == 0);
    notify::setInstance(nullptr);
  }
  std::filesystem::remove_all(dir);
  return 0;
}
