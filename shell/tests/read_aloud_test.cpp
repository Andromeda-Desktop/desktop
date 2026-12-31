#include "speech/read_aloud.h"

#include "fake_speech_client.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {

  struct Harness {
    FakeSpeechClient client;
    std::optional<std::string> selected = "One. Two.";
    std::vector<ReadAloud::Notice> notices;
    ReadAloud::Clock::time_point now{1h};
    std::optional<std::chrono::milliseconds> wake;
    double rate = 1.0;
    bool ducked = false;
    int begun = 0;
    ReadAloud reader{
        client,
        {
            .selection = [this](auto done) { done(selected); },
            .voice = [] { return std::string("emma"); },
            .rate = [this] { return rate; },
            .saveRate = [this](double value) { rate = value; },
            .duck = [this](bool on) { ducked = on; },
            .begins = [this] { ++begun; },
            .notice = [this](ReadAloud::Notice notice) { notices.push_back(notice); },
            .changed = [] {},
            .now = [this] { return now; },
            .wake = [this](auto delay) { wake = delay; },
        }
    };

    std::uint32_t start() {
      reader.toggle();
      return client.accept(client.speaks.back());
    }
    bool idle() const { return reader.state() == ReadAloud::State::Idle && !ducked; }
  };

  void nothingSelected() {
    for (const auto& selection : {std::optional<std::string>(), std::optional<std::string>(" \n\t ")}) {
      Harness h;
      h.selected = selection;
      h.reader.toggle();
      TEST_CHECK(h.client.speaks.empty());
      TEST_CHECK(h.idle());
      TEST_CHECK(h.notices == std::vector{ReadAloud::Notice::NothingSelected});
    }
  }

  // Text another feature holds, such as text copied from a picture, takes the place of what is read.
  void readsGivenTextInPlaceOfTheSelection() {
    Harness h;
    const std::uint32_t id = h.start();
    h.reader.read("Winter menu");
    TEST_CHECK(h.client.count("stop " + std::to_string(id)) == 1);
    TEST_CHECK(h.client.speaks.size() == 2 && h.client.speaks.back().text == "Winter menu");
    TEST_CHECK(h.ducked);

    Harness locked;
    locked.reader.setLocked(true);
    locked.reader.read("Winter menu");
    TEST_CHECK(locked.client.speaks.empty() && locked.idle());
  }

  void readsPausesAndStops() {
    Harness h;
    h.reader.toggle();
    TEST_CHECK(h.client.speaks.size() == 1);
    TEST_CHECK(h.client.speaks.back().text == "One. Two.");
    TEST_CHECK(h.client.speaks.back().voice == "emma");
    TEST_CHECK(h.ducked);
    const std::uint32_t id = h.client.accept(h.client.speaks.back());
    TEST_CHECK(h.reader.state() == ReadAloud::State::Reading);

    auto& session = h.client.speaks.back().session;
    session.sentence(0, 4);
    TEST_CHECK(h.reader.sentence() == "One.");
    // The line changes at most twice a second.
    h.now += 100ms;
    session.sentence(5, 9);
    TEST_CHECK(h.reader.sentence() == "One.");
    TEST_CHECK(h.wake == 400ms);
    h.now += 400ms;
    h.reader.tick();
    TEST_CHECK(h.reader.sentence() == "Two.");

    h.reader.togglePause();
    TEST_CHECK(h.reader.state() == ReadAloud::State::Paused);
    TEST_CHECK(!h.ducked);
    h.reader.togglePause();
    TEST_CHECK(h.ducked);
    h.reader.skip(-1);
    h.reader.setRate(9.0);
    TEST_CHECK(h.rate == ReadAloud::kMaxRate);
    h.reader.toggle();
    TEST_CHECK(h.idle());
    const std::string n = std::to_string(id);
    TEST_CHECK((h.client.sent == std::vector<std::string>{
                    "pause " + n, "resume " + n, "skip " + n + " -1", "rate " + n, "stop " + n
                }));
  }

  void aPauseHoldsStillUntilResumed() {
    Harness h;
    const std::uint32_t id = h.start();
    h.reader.pause();
    h.reader.pause();
    TEST_CHECK(h.reader.state() == ReadAloud::State::Paused && !h.ducked);
    TEST_CHECK((h.client.sent == std::vector<std::string>{"pause " + std::to_string(id)}));

    Harness early; // before the service answered
    early.reader.toggle();
    early.reader.pause();
    const std::uint32_t late = early.client.accept(early.client.speaks.back());
    TEST_CHECK(early.reader.state() == ReadAloud::State::Paused && !early.ducked);
    TEST_CHECK(early.client.count("pause " + std::to_string(late)) == 1);
  }

  void aStartAndAResumeSaySo() {
    Harness h;
    h.start();
    TEST_CHECK(h.begun == 1);
    h.reader.togglePause();
    TEST_CHECK(h.begun == 1);
    h.reader.togglePause();
    TEST_CHECK(h.begun == 2);
    h.reader.toggle();
    TEST_CHECK(h.begun == 2);
  }

  void serviceMissingDiesOrReplaced() {
    {
      Harness h;
      h.reader.toggle();
      FakeSpeechClient::refuse(h.client.speaks.back(), SpeechClient::Error::Unavailable);
      TEST_CHECK(h.idle());
      TEST_CHECK(h.notices == std::vector{ReadAloud::Notice::Unavailable});
    }
    {
      Harness h;
      h.start();
      h.client.speaks.back().session.ended(SpeechClient::EndReason::Unavailable);
      TEST_CHECK(h.idle());
      TEST_CHECK(h.notices == std::vector{ReadAloud::Notice::Unavailable});
    }
    {
      Harness h;
      h.start();
      h.client.speaks.back().session.ended(SpeechClient::EndReason::Replaced);
      TEST_CHECK(h.idle());
      TEST_CHECK(h.notices.empty());
    }
  }

  void noVoiceOffersOne() {
    Harness h;
    h.reader.toggle();
    FakeSpeechClient::refuse(h.client.speaks.back(), SpeechClient::Error::NoModel);
    TEST_CHECK(h.reader.state() == ReadAloud::State::NeedsVoice);
    TEST_CHECK(!h.ducked);
    h.reader.toggle();
    TEST_CHECK(h.client.speaks.size() == 2);
  }

  void lockStops() {
    Harness h;
    const std::uint32_t id = h.start();
    h.reader.setLocked(true);
    TEST_CHECK(h.idle());
    TEST_CHECK(h.client.count("stop " + std::to_string(id)) == 1);
    h.reader.toggle();
    TEST_CHECK(h.client.speaks.size() == 1);
  }

  void stopBeforeTheReplyStopsTheSession() {
    Harness h;
    h.reader.toggle();
    h.reader.toggle();
    TEST_CHECK(h.idle());
    const std::uint32_t id = h.client.accept(h.client.speaks.back());
    TEST_CHECK(h.client.count("stop " + std::to_string(id)) == 1);
    TEST_CHECK(h.idle());
  }

  void longTextGoesInPieces() {
    Harness h;
    std::string text;
    while (text.size() < ReadAloud::kPieceCharacters * 5 / 4) {
      text += "Ein Satz über Bäume. ";
    }
    text += "The last one.";
    h.selected = text;
    h.start();
    const std::string first = h.client.speaks.back().text;
    // Characters, not bytes, and no cut sentence.
    TEST_CHECK(first.size() > ReadAloud::kPieceCharacters);
    TEST_CHECK(first.ends_with(". "));
    h.client.speaks.back().session.ended(SpeechClient::EndReason::Done);
    TEST_CHECK(h.client.speaks.size() == 2);
    TEST_CHECK(first + h.client.speaks.back().text == text);
    h.client.accept(h.client.speaks.back());
    const std::string& second = h.client.speaks.back().text;
    const auto at = static_cast<std::uint32_t>(second.rfind("The last one."));
    h.now += 1s;
    h.client.speaks.back().session.sentence(at, static_cast<std::uint32_t>(second.size()));
    TEST_CHECK(h.reader.sentence() == "The last one.");
    h.client.speaks.back().session.ended(SpeechClient::EndReason::Done);
    TEST_CHECK(h.idle());
  }

} // namespace

TEST_MAIN(read_aloud) {
  nothingSelected();
  readsGivenTextInPlaceOfTheSelection();
  readsPausesAndStops();
  aPauseHoldsStillUntilResumed();
  aStartAndAResumeSaySo();
  serviceMissingDiesOrReplaced();
  noVoiceOffersOne();
  lockStops();
  stopBeforeTheReplyStopsTheSession();
  longTextGoesInPieces();
  return 0;
}
