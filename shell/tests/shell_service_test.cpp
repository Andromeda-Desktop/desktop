// SearchWeb and ReadText of org.andromeda.Shell1, on a private session bus: who may call and what is taken.
#include "alarm/alarm_service.h"
#include "calculator/calculator_service.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "countdown/countdown_service.h"
#include "dbus/andromeda/shell_service.h"
#include "dbus/session_bus.h"
#include "dbus/shell1/shell_text_client.h"
#include "notification/notification_manager.h"
#include "async_file_wait.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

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
  std::string call(
      SessionBus& shell, sdbus::IConnection& client, sdbus::IProxy& proxy, const char* method, const std::string& text
  ) {
    std::optional<std::string> answer;
    auto invoker = proxy.callMethodAsync(method);
    invoker.onInterface("org.andromeda.Shell1");
    if (std::string_view(method) == "SearchWeb") {
      invoker.withArguments(text, std::string());
    } else {
      invoker.withArguments(text);
    }
    invoker.uponReplyInvoke([&answer](std::optional<sdbus::Error> error) {
      answer = error.has_value() ? std::string(error->getName()) : std::string();
    });
    pump(shell, client, [&answer] { return answer.has_value(); });
    return answer.value_or("no answer");
  }

} // namespace

int main() {
  // The user's own settings and timers stay out of it.
  const auto root = std::filesystem::temp_directory_path() / std::format("andromeda-shell-service-test-{}", ::getpid());
  ::setenv("ANDROMEDA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
  SessionBus shell;
  NotificationManager notifications;
  CalculatorService calculator(nullptr, nullptr, {});
  ConfigService config;
  CountdownService timers(config, notifications);
  AlarmService alarms(config, notifications);
  std::vector<std::pair<std::string, std::string>> searched; // text, activation token
  std::vector<std::string> read;
  bool speech = true;
  AndromedaShellService service(
      shell, notifications, calculator, timers, alarms, [](bool) { return true; }, [] { return false; },
      [] { return true; },
      {
          .searchWeb =
              [&](const std::string& text, const std::string& token) {
                searched.emplace_back(text, token);
                return true;
              },
          .readText =
              [&](const std::string& text) {
                read.push_back(text);
                return speech;
              },
      }
  );

  auto client = sdbus::createSessionBusConnection();
  auto proxy = sdbus::createProxy(
      *client, sdbus::ServiceName{"org.andromeda.Shell1"}, sdbus::ObjectPath{"/org/andromeda/Shell1"}
  );

  const auto ask = [&](const char* method, const std::string& text) {
    return call(shell, *client, *proxy, method, text);
  };

  TEST_CHECK(ask("SearchWeb", "winter menu") == "org.freedesktop.DBus.Error.AccessDenied");
  TEST_CHECK(ask("ReadText", "winter menu") == "org.freedesktop.DBus.Error.AccessDenied");
  TEST_CHECK(searched.empty() && read.empty());

  client->requestName(sdbus::ServiceName{"dev.andromeda.Viewer"});
  TEST_CHECK(ask("SearchWeb", "winter menu").empty());
  TEST_CHECK(ask("SearchWeb", std::string(2000, 'a')).empty());
  TEST_CHECK(ask("SearchWeb", std::string(2001, 'a')) == "org.andromeda.Shell1.Error.TooLong");
  TEST_CHECK(ask("SearchWeb", " \n ") == "org.andromeda.Shell1.Error.Empty");
  TEST_CHECK(searched.size() == 2 && searched.front().first == "winter menu");

  // ReadText counts characters, not bytes: "é" is two bytes.
  std::string longest;
  for (int i = 0; i < 100'000; ++i) {
    longest += "é";
  }
  TEST_CHECK(ask("ReadText", longest).empty());
  TEST_CHECK(ask("ReadText", longest + "a") == "org.andromeda.Shell1.Error.TooLong");
  TEST_CHECK(ask("ReadText", "") == "org.andromeda.Shell1.Error.Empty");
  TEST_CHECK(read.size() == 1);

  // The Viewer's own client, on the connection that holds the Viewer's name and on one that does not.
  std::optional<bool> sent;
  const auto store = [&sent](bool done) { sent = done; };
  const auto taken = [&](sdbus::IConnection& caller) {
    pump(shell, caller, [&sent] { return sent.has_value(); });
    return std::exchange(sent, std::nullopt).value_or(false);
  };
  shell_text::Client viewer(*client);
  viewer.searchWeb("opening hours", "token-of-the-click", store);
  TEST_CHECK(taken(*client));
  TEST_CHECK((searched.back() == std::pair<std::string, std::string>{"opening hours", "token-of-the-click"}));
  viewer.readText("opening hours", store);
  TEST_CHECK(taken(*client) && read.back() == "opening hours");

  auto other = sdbus::createSessionBusConnection();
  shell_text::Client stranger(*other);
  stranger.searchWeb("opening hours", "", store);
  TEST_CHECK(!taken(*other) && searched.size() == 3);

  speech = false;
  TEST_CHECK(ask("ReadText", "winter menu") == "org.andromeda.Shell1.Error.Failed");
  removeTree(root);
}
