#include "core/deferred_call.h"
#include "dbus/speech/dbus_speech_client.h"
#include "tests/test_check.h"

#include <chrono>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

// On a private session bus, against a stand-in speech service: a missing or dying service reaches the caller as one
// state, and the client leaves the bus when nothing needs it.
namespace {

  const sdbus::ServiceName kName{"org.andromeda.Speech1"};
  const sdbus::ObjectPath kPath{"/org/andromeda/Speech1"};
  constexpr auto kInterface = "org.andromeda.Speech1";

  template <typename Ready> bool pumpUntil(sdbus::IConnection& bus, Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      while (bus.processPendingEvent()) {
      }
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      if (ready()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }

  struct Seen {
    std::optional<std::uint32_t> id;
    std::optional<SpeechClient::Error> error;
    std::vector<std::uint32_t> sentences;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> words;
    std::optional<SpeechClient::EndReason> end;

    SpeechClient::Session session() {
      return {
          .sentence = [this](std::uint32_t start, std::uint32_t) { sentences.push_back(start); },
          .word = [this](std::uint32_t start, std::uint32_t end) { words.emplace_back(start, end); },
          .heard = {},
          .level = {},
          .ended = [this](SpeechClient::EndReason reason) { end = reason; },
      };
    }
    SpeechClient::Started started() {
      return [this](std::expected<std::uint32_t, SpeechClient::Error> result) {
        if (result.has_value()) {
          id = *result;
        } else {
          error = result.error();
        }
      };
    }
  };

} // namespace

int main() {
  auto bus = sdbus::createSessionBusConnection();
  DbusSpeechClient client(*bus);
  TEST_CHECK(!client.connected());

  // Nobody has the name and nothing can start it.
  Seen missing;
  client.speak("Hello.", "", 1.0, missing.session(), missing.started());
  TEST_CHECK(pumpUntil(*bus, [&] { return missing.error.has_value() && !client.connected(); }));
  TEST_CHECK(missing.error == SpeechClient::Error::Unavailable);

  auto service = sdbus::createSessionBusConnection(kName);
  auto object = sdbus::createObject(*service, kPath);
  object
      ->addVTable(
          sdbus::registerMethod("Speak").implementedAs(
              [&object](const std::string& text, const std::string& voice, double) -> std::uint32_t {
                if (voice == "none") {
                  throw sdbus::Error(sdbus::Error::Name{"org.andromeda.Speech1.Error.NoModel"}, "no voice");
                }
                // A signal may come before the reply that names the session.
                object->emitSignal("Sentence")
                    .onInterface(kInterface)
                    .withArguments(std::uint32_t{7}, std::uint32_t{0}, static_cast<std::uint32_t>(text.size()));
                return 7;
              }
          ),
          sdbus::registerMethod("Models").implementedAs([] {
            using Wire = sdbus::Struct<
                std::string, std::string, std::string, std::string, std::string, std::string, std::uint64_t,
                std::string, std::uint64_t>;
            return std::vector<Wire>{Wire{
                "multi", "listen", "de en  fr", "More languages", "CC BY 4.0", "NVIDIA", std::uint64_t{453}, "ready",
                std::uint64_t{0}
            }};
          }),
          sdbus::registerSignal("Sentence").withParameters<std::uint32_t, std::uint32_t, std::uint32_t>(),
          sdbus::registerSignal("Word").withParameters<std::uint32_t, std::uint32_t, std::uint32_t>(),
          sdbus::registerSignal("Ended").withParameters<std::uint32_t, std::string>()
      )
      .forInterface(kInterface);
  service->enterEventLoopAsync();

  std::optional<SpeechClient::Model> listed;
  client.models([&](auto answer) {
    if (answer.has_value() && answer->size() == 1) {
      listed = answer->front();
    }
  });
  TEST_CHECK(pumpUntil(*bus, [&] { return listed.has_value() && !client.connected(); }));
  TEST_CHECK((listed->languages == std::vector<std::string>{"de", "en", "fr"}));
  TEST_CHECK(listed->author == "NVIDIA" && listed->size == 453 && listed->state == ModelState::Ready);

  Seen noVoice;
  client.speak("Hello.", "none", 1.0, noVoice.session(), noVoice.started());
  TEST_CHECK(pumpUntil(*bus, [&] { return noVoice.error.has_value(); }));
  TEST_CHECK(noVoice.error == SpeechClient::Error::NoModel);

  Seen done;
  client.speak("Hello.", "", 1.0, done.session(), done.started());
  TEST_CHECK(pumpUntil(*bus, [&] { return !done.sentences.empty(); }));
  TEST_CHECK(done.id == 7U);
  object->emitSignal("Word").onInterface(kInterface).withArguments(std::uint32_t{7}, std::uint32_t{0}, std::uint32_t{5});
  TEST_CHECK(pumpUntil(*bus, [&] { return !done.words.empty(); }));
  TEST_CHECK(done.words.front() == std::pair(0U, 5U));
  object->emitSignal("Ended").onInterface(kInterface).withArguments(std::uint32_t{7}, std::string("done"));
  TEST_CHECK(pumpUntil(*bus, [&] { return done.end.has_value() && !client.connected(); }));
  TEST_CHECK(done.end == SpeechClient::EndReason::Done);

  Seen dies;
  client.speak("Hello.", "", 1.0, dies.session(), dies.started());
  TEST_CHECK(pumpUntil(*bus, [&] { return !dies.sentences.empty(); }));
  service->releaseName(kName);
  TEST_CHECK(pumpUntil(*bus, [&] { return dies.end.has_value(); }));
  TEST_CHECK(dies.end == SpeechClient::EndReason::Unavailable);

  service->leaveEventLoop();
}
