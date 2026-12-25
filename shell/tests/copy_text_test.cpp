// What happens to the text of a picture: the clipboard and the island's notices.
#include "fake_picture_text_client.h"
#include "picture_text/copy_text.h"
#include "test_check.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace {
  struct Harness {
    FakePictureTextClient client;
    CopyText* copy = nullptr;
    PictureTextModels models{client, [this] {
                               if (copy != nullptr) {
                                 copy->modelsChanged();
                               }
                             }};
    std::vector<std::string> clipboard;
    std::vector<std::string> spoken;
    bool clipboardWorks = true;
    int settingsOpened = 0;
    bool timing = false;
    CopyText subject{
        models,
        {
            .copy =
                [this](const std::string& text) {
                  if (clipboardWorks) {
                    clipboard.push_back(text);
                  }
                  return clipboardWorks;
                },
            .readAloud = [this](const std::string& text) { spoken.push_back(text); },
            .openSettings = [this] { ++settingsOpened; },
            .changed = [] {},
            .wake = [this](std::optional<std::chrono::milliseconds> delay) { timing = delay.has_value(); },
        }
    };

    Harness() {
      client.listed = {pictureTextModel("cyrillic", "Cyrillic", ModelState::Absent)};
      copy = &subject;
    }
    void done(const std::string& text, std::vector<std::string> missing = {}) {
      subject.copyTextResult({.end = picture_text::End::Done, .text = text, .missing = std::move(missing)});
    }
    void report(ModelState state, std::uint64_t loaded, std::optional<ModelFailure> failure = {}) {
      client.modelListener("cyrillic", state, loaded, failure);
    }
  };

  void copiedTextCanBeReadAloud() {
    Harness h;
    h.done("Winter menu\nPumpkin soup");
    TEST_CHECK((h.clipboard == std::vector<std::string>{"Winter menu\nPumpkin soup"}));
    const auto card = h.subject.notice();
    TEST_CHECK(card.has_value() && card->subtitle == "Winter menu Pumpkin soup");
    TEST_CHECK(card->textAction.has_value() && h.timing);
    card->textAction->run();
    TEST_CHECK((h.spoken == std::vector<std::string>{"Winter menu\nPumpkin soup"}));
    TEST_CHECK(!h.subject.notice().has_value() && !h.timing);
    card->textAction->run(); // the card that is gone
    TEST_CHECK(h.spoken.size() == 1);
  }

  void aStoppedReadChangesNothing() {
    Harness h;
    h.subject.copyTextResult({.end = picture_text::End::Stopped, .text = "half", .missing = {"cyrillic"}});
    TEST_CHECK(h.clipboard.empty() && !h.subject.notice().has_value() && h.client.calls.empty());
  }

  void withoutTextTheClipboardStays() {
    Harness h;
    h.done(" \n ");
    const auto none = h.subject.notice();
    TEST_CHECK(none.has_value() && none->title == "!!live-activity.no-text!!" && !none->textAction.has_value());
    using enum picture_text::End;
    for (const auto end : {Failed, Unavailable, TooLarge, BadPicture, Busy, NotAllowed}) {
      h.done(" "); // puts another card in front of the last
      h.subject.copyTextResult({.end = end, .text = "half", .missing = {"cyrillic"}});
      const auto failed = h.subject.notice();
      TEST_CHECK(failed.has_value() && failed->title == "!!live-activity.picture-unreadable!!");
    }
    TEST_CHECK(h.clipboard.empty());

    h.clipboardWorks = false;
    h.done("menu");
    const auto kept = h.subject.notice();
    TEST_CHECK(kept.has_value() && kept->title == "!!live-activity.copy-failed!!" && !kept->textAction.has_value());
  }

  void aMissingScriptIsOfferedAndDownloads() {
    Harness h;
    h.done("", {"cyrillic"});
    auto card = h.subject.notice();
    TEST_CHECK(card.has_value() && card->textAction.has_value() && h.timing);
    card->textAction->run();
    TEST_CHECK(h.client.count("download cyrillic") == 1);

    h.report(ModelState::Loading, 4'000'000);
    TEST_CHECK(!h.subject.notice().has_value() && !h.timing);
    card = h.subject.download();
    TEST_CHECK(card.has_value() && card->progress == 0.25F && !card->overFullscreen);

    h.report(ModelState::Absent, 0, ModelFailure::Offline);
    card = h.subject.notice();
    TEST_CHECK(card.has_value() && card->subtitle == "!!settings.accessibility.failed-offline!!" && h.timing);

    h.report(ModelState::Ready, 16'000'000);
    TEST_CHECK(!h.subject.notice().has_value() && !h.subject.download().has_value() && !h.timing);
  }

  void theScriptNoticeFollowsTheCopiedOne() {
    Harness h;
    h.done("menu", {"cyrillic"});
    auto card = h.subject.notice();
    TEST_CHECK(card.has_value() && card->title == "!!live-activity.text-copied!!");
    card->held(true);
    TEST_CHECK(!h.timing);
    h.subject.tick(); // a late timer while the pointer rests on the card
    TEST_CHECK(h.subject.notice()->title == "!!live-activity.text-copied!!");
    card->held(false);
    TEST_CHECK(h.timing);
    h.subject.tick();
    card = h.subject.notice();
    TEST_CHECK(card.has_value() && card->textAction.has_value() && card->open);
    card->open(nullptr);
    TEST_CHECK(h.settingsOpened == 1 && !h.subject.notice().has_value());
  }

  // A download another program started, such as the Viewer's.
  void aDownloadThatFailsLaterIsNamed() {
    Harness h;
    h.models.follow([&h](const std::string& name, ModelFailure failure) { h.subject.downloadFailed(name, failure); });
    TEST_CHECK(h.client.calls.empty()); // following asks the service nothing
    h.report(ModelState::Absent, 0, ModelFailure::NoSpace);
    const auto card = h.subject.notice();
    TEST_CHECK(card.has_value() && card->subtitle == "!!settings.accessibility.failed-space!!");
    TEST_CHECK(!card->textAction.has_value() && !card->overFullscreen && h.timing);
    h.subject.tick();
    TEST_CHECK(!h.subject.notice().has_value());

    // A newer read goes first; the failure is not lost.
    h.report(ModelState::Absent, 0, ModelFailure::Offline);
    h.done("menu");
    TEST_CHECK(h.subject.notice()->title == "!!live-activity.text-copied!!");
    h.subject.tick();
    TEST_CHECK(h.subject.notice()->subtitle == "!!settings.accessibility.failed-offline!!");
    h.subject.tick();

    h.models.setWatched(true); // the Settings page is open
    h.report(ModelState::Absent, 0, ModelFailure::Offline);
    TEST_CHECK(!h.subject.notice().has_value());
    h.models.setWatched(false);
    h.report(ModelState::Absent, 0, ModelFailure::Offline);
    TEST_CHECK(h.subject.notice().has_value());
  }

  void theOfferedScriptSaysItsFailureOnce() {
    Harness h;
    h.models.follow([&h](const std::string& name, ModelFailure failure) { h.subject.downloadFailed(name, failure); });
    h.done("", {"cyrillic"});
    h.report(ModelState::Loading, 4'000'000);
    h.report(ModelState::Absent, 0, ModelFailure::Offline);
    TEST_CHECK(h.subject.notice().has_value());
    h.subject.tick();
    TEST_CHECK(!h.subject.notice().has_value());
  }

  void theScreenShortcutSaysThatItIsNotThere() {
    Harness h;
    h.subject.reportUnavailable();
    const auto card = h.subject.notice();
    TEST_CHECK(card.has_value() && card->title == "!!live-activity.copy-text-unavailable!!");
    TEST_CHECK(h.clipboard.empty());
  }
} // namespace

int main() {
  copiedTextCanBeReadAloud();
  aStoppedReadChangesNothing();
  withoutTextTheClipboardStays();
  aMissingScriptIsOfferedAndDownloads();
  theScriptNoticeFollowsTheCopiedOne();
  aDownloadThatFailsLaterIsNamed();
  theOfferedScriptSaysItsFailureOnce();
  theScreenShortcutSaysThatItIsNotThere();
}
