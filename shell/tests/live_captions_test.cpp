#include "speech/live_captions.h"

#include "fake_speech_client.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

using namespace std::chrono_literals;
using State = LiveCaptions::State;

namespace {

  struct Harness {
    FakeSpeechClient client;
    std::vector<LiveCaptions::Notice> notices;
    LiveCaptions::Clock::time_point now{1h};
    int disabled = 0;
    LiveCaptions captions{
        client,
        {
            .disable = [this] { ++disabled; },
            .notice = [this](LiveCaptions::Notice notice) { notices.push_back(notice); },
            .changed = [] {},
            .now = [this] { return now; },
            .wake = [](auto /*delay*/) {},
        }
    };

    Harness() {
      captions.setWrap(40.0F, [](std::string_view text) { return static_cast<float>(text.size()); }, 2);
    }
    void on(const std::string& source = "computer") {
      captions.sync({.on = true, .source = source, .language = ""});
    }
    SpeechClient::Session& session() { return client.listens.back().session; }
    std::string text() const {
      std::string out;
      for (const auto& line : captions.lines()) {
        out += line.final + line.running;
      }
      return out;
    }
  };

  void showsTextFourTimesASecondAtMost() {
    Harness h;
    h.on();
    TEST_CHECK(h.client.listens.back().source == "computer");
    h.client.accept(h.client.listens.back());
    TEST_CHECK(h.captions.state() == State::Listening);
    h.session().heard("one", false);
    TEST_CHECK(h.text() == "one");
    h.now += 100ms;
    h.session().heard("one two", false);
    TEST_CHECK(h.text() == "one");
    h.now += 150ms;
    h.captions.tick();
    TEST_CHECK(h.text() == "one two");
  }

  void fadesInSilenceAndComesBack() {
    Harness h;
    h.on();
    h.client.accept(h.client.listens.back());
    h.session().heard("words", true);
    h.now += 4900ms;
    h.captions.tick();
    TEST_CHECK(!h.captions.faded());
    h.now += 100ms;
    h.captions.tick();
    TEST_CHECK(h.captions.faded());
    h.session().heard(" again", true);
    TEST_CHECK(!h.captions.faded());
  }

  void anotherSourceAndTheLockScreenRestartIt() {
    Harness h;
    h.on();
    const std::uint32_t first = h.client.accept(h.client.listens.back());
    h.on("microphone");
    TEST_CHECK(h.client.count("stop " + std::to_string(first)) == 1);
    TEST_CHECK(h.client.listens.back().source == "microphone");
    const std::uint32_t second = h.client.accept(h.client.listens.back());
    h.captions.setLocked(true);
    TEST_CHECK(h.captions.state() == State::Off);
    TEST_CHECK(h.client.count("stop " + std::to_string(second)) == 1);
    h.captions.setLocked(false);
    TEST_CHECK(h.client.listens.size() == 3);
    TEST_CHECK(h.disabled == 0);
  }

  void turnedOffBeforeTheReply() {
    Harness h;
    h.on();
    h.captions.sync({.on = false, .source = "computer", .language = ""});
    const std::uint32_t id = h.client.accept(h.client.listens.back());
    TEST_CHECK(h.client.count("stop " + std::to_string(id)) == 1);
    TEST_CHECK(h.captions.state() == State::Off);
  }

  void whenTheyCannotRun() {
    {
      Harness h;
      h.on();
      FakeSpeechClient::refuse(h.client.listens.back(), SpeechClient::Error::NoModel);
      TEST_CHECK(h.captions.state() == State::NeedsLanguage);
      TEST_CHECK(h.disabled == 1);
      // The setting turning off keeps the offer until it is closed.
      h.captions.sync({.on = false, .source = "computer", .language = ""});
      TEST_CHECK(h.captions.state() == State::NeedsLanguage);
      h.captions.dismiss();
      TEST_CHECK(h.captions.state() == State::Off);
    }
    {
      Harness h;
      h.on();
      FakeSpeechClient::refuse(h.client.listens.back(), SpeechClient::Error::Unavailable);
      TEST_CHECK(h.captions.state() == State::Off);
      TEST_CHECK(h.disabled == 1);
      TEST_CHECK(h.notices == std::vector{LiveCaptions::Notice::Unavailable});
    }
    {
      Harness h;
      h.on();
      h.client.accept(h.client.listens.back());
      h.session().ended(SpeechClient::EndReason::Unavailable);
      TEST_CHECK(h.captions.state() == State::Off);
      TEST_CHECK(h.disabled == 1);
      TEST_CHECK(h.notices == std::vector{LiveCaptions::Notice::Unavailable});
    }
    {
      Harness h;
      h.on();
      h.client.accept(h.client.listens.back());
      h.session().ended(SpeechClient::EndReason::Replaced);
      TEST_CHECK(h.captions.state() == State::Off);
      TEST_CHECK(h.notices.empty());
    }
  }

  void theMicrophoneIsLeftToADictation() {
    {
      Harness h;
      h.on("microphone");
      const std::uint32_t first = h.client.accept(h.client.listens.back());
      SpeechClient::Session before = h.session();
      h.captions.setDictating(true);
      TEST_CHECK(h.captions.state() == State::Waiting);
      TEST_CHECK(h.client.count("stop " + std::to_string(first)) == 1);
      before.ended(SpeechClient::EndReason::Replaced);
      h.on("microphone");
      TEST_CHECK(h.captions.state() == State::Waiting);
      TEST_CHECK(h.disabled == 0);
      h.captions.setDictating(false);
      TEST_CHECK(h.client.listens.size() == 2);
      TEST_CHECK(h.client.listens.back().source == "microphone");
    }
    {
      Harness h;
      h.on("computer");
      h.client.accept(h.client.listens.back());
      h.captions.setDictating(true);
      TEST_CHECK(h.captions.state() == State::Listening);
      TEST_CHECK(h.client.sent.empty());
    }
    {
      Harness h;
      h.captions.setDictating(true);
      h.on("microphone");
      TEST_CHECK(h.captions.state() == State::Waiting);
      TEST_CHECK(h.client.listens.empty());
      h.captions.setDictating(false);
      TEST_CHECK(h.captions.state() == State::Starting);
      TEST_CHECK(h.client.listens.size() == 1);
    }
  }

} // namespace

TEST_MAIN(live_captions) {
  theMicrophoneIsLeftToADictation();
  showsTextFourTimesASecondAtMost();
  fadesInSilenceAndComesBack();
  anotherSourceAndTheLockScreenRestartIt();
  turnedOffBeforeTheReply();
  whenTheyCannotRun();
  return 0;
}
