#include "speech/speech_models.h"

#include "fake_speech_client.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

namespace {

  SpeechClient::Model english() {
    return {
        .name = "en", .kind = "listen", .languages = {"en"},.title = "English", .licence = "CC BY 4.0", .size = 1000,
        .state = ModelState::Absent, .loaded = 0
    };
  }

  struct Harness {
    FakeSpeechClient client;
    int changes = 0;
    SpeechModels models{client, [this] { ++changes; }};

    Harness() { client.listed = {english()}; }
    void report(ModelState state, std::uint64_t loaded, std::optional<ModelFailure> failure = {}) {
      client.modelListener("en", state, loaded, failure);
    }
  };

  void asksOnlyWhileAPageShowsIt() {
    Harness h;
    TEST_CHECK(h.client.asked == 0 && !h.client.modelListener);
    h.models.setWatched(true);
    h.models.setWatched(true);
    TEST_CHECK(h.client.asked == 1 && h.models.state() == SpeechModels::State::Known);
    h.models.setWatched(false);
    TEST_CHECK(!h.client.modelListener);
  }

  void aDownloadShowsItsProgressAndEnd() {
    Harness h;
    h.models.setWatched(true);
    h.models.download("en");
    h.report(ModelState::Loading, 0);
    const int shown = h.changes;
    h.report(ModelState::Loading, 5); // under one percent more
    TEST_CHECK(h.changes == shown);
    h.report(ModelState::Loading, 500);
    TEST_CHECK(h.changes == shown + 1 && modelPercent(h.models.models()[0]) == 50);
    h.report(ModelState::Absent, 0, ModelFailure::NoSpace);
    TEST_CHECK(h.models.models()[0].state == ModelState::Absent);
    TEST_CHECK(h.models.failures().at("en") == ModelFailure::NoSpace);
    h.models.download("en");
    TEST_CHECK(h.models.failures().empty());
  }

  void aServiceThatLeavesEndsADownloadAndIsNotStartedAgain() {
    Harness h;
    h.models.setWatched(true);
    h.report(ModelState::Loading, 100);
    h.client.modelListener("", ModelState::Absent, 0, std::nullopt);
    TEST_CHECK(h.models.models()[0].state == ModelState::Absent);
    TEST_CHECK(h.models.failures().at("en") == ModelFailure::Failed);
    TEST_CHECK(h.client.asked == 1);
  }

  void aMissingServiceOrARefusedDownloadShows() {
    Harness h;
    h.client.listed.reset();
    h.models.setWatched(true);
    TEST_CHECK(h.models.state() == SpeechModels::State::Unavailable && h.models.models().empty());

    Harness refused;
    refused.client.downloadError = SpeechClient::Error::Failed;
    refused.models.setWatched(true);
    refused.models.download("en");
    TEST_CHECK(refused.models.failures().at("en") == ModelFailure::Failed);
  }

} // namespace

TEST_MAIN(speech_models) {
  asksOnlyWhileAPageShowsIt();
  aDownloadShowsItsProgressAndEnd();
  aServiceThatLeavesEndsADownloadAndIsNotStartedAgain();
  aMissingServiceOrARefusedDownloadShows();
  return 0;
}
