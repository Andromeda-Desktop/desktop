// SearchWeb and ReadText against a fake shell on a private bus (dbus-run-session), and how longer text is cut.
#include "core/deferred_call.h"
#include "dbus/shell1/shell_text_client.h"

#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

using namespace shell_text;

namespace {
  int gFailed = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                        \
      ++gFailed;                                                                                                       \
    }                                                                                                                  \
  } while (false)

  std::string repeated(const std::string& word, std::size_t times) {
    std::string out;
    for (std::size_t i = 0; i < times; ++i) {
      out += word;
    }
    return out;
  }

  void cutsASearchAtAWord() {
    CHECK(forSearch("two words") == "two words");
    const std::string exact = repeated("x", kSearchBytes);
    CHECK(forSearch(exact) == exact);
    // 334 words of 6 bytes: the 334th would pass the limit.
    CHECK(forSearch(repeated("apple ", 400)) == repeated("apple ", 332) + "apple");
    // One word longer than the limit is cut between characters, never inside one.
    CHECK(forSearch(repeated("é", 1500)) == repeated("é", 1000));
    // Text without spaces ends between characters, not back at the last space.
    CHECK(forSearch("a " + repeated("漢", 1000)) == "a " + repeated("漢", 666));
  }

  void cutsAReadingAtASentenceOrLine() {
    CHECK(forReading("Short. Text") == "Short. Text");
    const std::string sentence = repeated("é", 60'000) + ". ";
    CHECK(forReading(sentence + repeated("word ", 12'000)) == repeated("é", 60'000) + ".");
    CHECK(forReading(repeated("é", 60'000) + "\n" + repeated("word ", 12'000)) == repeated("é", 60'000));
    // A dot inside a number ends nothing.
    CHECK(forReading(repeated("3.14 ", 30'000)) == repeated("3.14 ", 19'999) + "3.14");
    // The limit counts characters, not bytes.
    CHECK(forReading(repeated("é", kReadCharacters)) == repeated("é", kReadCharacters));
  }

  struct Shell {
    std::unique_ptr<sdbus::IConnection> bus = sdbus::createSessionBusConnection();
    std::unique_ptr<sdbus::IObject> object;
    std::vector<std::string> searched;
    std::vector<std::string> tokens;
    std::vector<std::string> read;
    bool refuse = false;

    Shell() {
      object = sdbus::createObject(*bus, sdbus::ObjectPath{"/org/andromeda/Shell1"});
      const auto take = [this](std::vector<std::string>& into, const std::string& text) {
        if (refuse) {
          throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Shell1.Error.NotAllowed"}, "not yours");
        }
        into.push_back(text);
      };
      object
          ->addVTable(
              sdbus::registerMethod("SearchWeb").implementedAs(
                  [this, take](const std::string& text, const std::string& token) {
                    take(searched, text);
                    tokens.push_back(token);
                  }
              ),
              sdbus::registerMethod("ReadText").implementedAs([this, take](const std::string& text) {
                take(read, text);
              })
          )
          .forInterface("org.andromeda.Shell1");
      bus->requestName(sdbus::ServiceName{"org.andromeda.Shell1"});
    }
  };

  void pump(sdbus::IConnection& connection, Shell* shell, const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      bool busy = connection.processPendingEvent();
      busy = (shell != nullptr && shell->bus->processPendingEvent()) || busy;
      for (auto& call : DeferredCall::takePending()) {
        call();
        busy = true;
      }
      if (std::chrono::steady_clock::now() > deadline) {
        CHECK(!"the bus stayed quiet");
        return;
      }
      if (!busy) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  }

  void saysWhetherTheShellTookIt() {
    const auto connection = sdbus::createSessionBusConnection();
    Client client(*connection);
    std::optional<bool> done;
    const auto store = [&done](bool ok) { done = ok; };
    const auto answer = [&](Shell* shell) {
      CHECK(!done); // never inside the call
      pump(*connection, shell, [&] { return done.has_value(); });
      const std::optional<bool> got = std::exchange(done, std::nullopt);
      return got.value_or(false);
    };

    client.searchWeb("nobody home", "", store);
    CHECK(!answer(nullptr));

    Shell shell;
    client.searchWeb(repeated("apple ", 400), "token-of-the-click", store);
    CHECK(answer(&shell));
    CHECK(shell.searched.size() == 1 && shell.searched.front() == forSearch(repeated("apple ", 400)));
    CHECK((shell.tokens == std::vector<std::string>{"token-of-the-click"}));
    client.readText("Read this.", store);
    CHECK(answer(&shell));
    CHECK((shell.read == std::vector<std::string>{"Read this."}));

    shell.refuse = true;
    client.readText("again", store);
    CHECK(!answer(&shell));
  }

  void leavesNoCallbackBehind() {
    const auto connection = sdbus::createSessionBusConnection();
    Shell shell;
    bool called = false;
    bool later = false;
    {
      Client client(*connection);
      client.searchWeb("gone", "", [&called](bool) { called = true; });
    }
    Client other(*connection);
    other.searchWeb("here", "", [&later](bool) { later = true; });
    pump(*connection, &shell, [&] { return later; });
    CHECK(!called);
  }
} // namespace

int main() {
  cutsASearchAtAWord();
  cutsAReadingAtASentenceOrLine();
  saysWhetherTheShellTookIt();
  leavesNoCallbackBehind();
  if (gFailed != 0) {
    return 1;
  }
  std::puts("shell_text_client_test: ok");
  return 0;
}
