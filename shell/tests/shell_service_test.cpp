// SearchWeb and ReadText of org.andromeda.Shell1, on a private session bus: who may call and what is taken.
#include "calculator/calculator_service.h"
#include "core/deferred_call.h"
#include "dbus/andromeda/shell_service.h"
#include "dbus/session_bus.h"
#include "notification/notification_manager.h"
#include "test_check.h"

#include <chrono>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

namespace {

  // The name of the error the shell answered with; empty when it took the call.
  std::string call(
      SessionBus& shell, sdbus::IConnection& client, sdbus::IProxy& proxy, const char* method, const std::string& text
  ) {
    std::optional<std::string> answer;
    proxy.callMethodAsync(method)
        .onInterface("org.andromeda.Shell1")
        .withArguments(text)
        .uponReplyInvoke([&answer](std::optional<sdbus::Error> error) {
          answer = error.has_value() ? std::string(error->getName()) : std::string();
        });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!answer.has_value() && std::chrono::steady_clock::now() < deadline) {
      shell.processPendingEvents();
      while (client.processPendingEvent()) {
      }
      for (auto& pending : DeferredCall::takePending()) {
        pending();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    TEST_CHECK(answer.has_value());
    return answer.value_or("no answer");
  }

} // namespace

int main() {
  SessionBus shell;
  NotificationManager notifications;
  CalculatorService calculator(nullptr, nullptr, nullptr);
  std::vector<std::string> searched;
  std::vector<std::string> read;
  bool speech = true;
  AndromedaShellService service(
      shell, notifications, calculator, [](bool) { return true; }, [] { return false; }, [] { return true; },
      {
          .searchWeb =
              [&](const std::string& text) {
                searched.push_back(text);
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
  TEST_CHECK(searched.size() == 2 && searched.front() == "winter menu");

  // ReadText counts characters, not bytes: "é" is two bytes.
  std::string longest;
  for (int i = 0; i < 100'000; ++i) {
    longest += "é";
  }
  TEST_CHECK(ask("ReadText", longest).empty());
  TEST_CHECK(ask("ReadText", longest + "a") == "org.andromeda.Shell1.Error.TooLong");
  TEST_CHECK(ask("ReadText", "") == "org.andromeda.Shell1.Error.Empty");
  TEST_CHECK(read.size() == 1);

  speech = false;
  TEST_CHECK(ask("ReadText", "winter menu") == "org.andromeda.Shell1.Error.Failed");
}
