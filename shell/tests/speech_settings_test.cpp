// The speech pages of Settings: which rows there are and what their buttons ask of the speech service.
#include "config/config_types.h"
#include "fake_speech_client.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_registry.h"
#include "speech/speech_models.h"
#include "test_check.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
  using namespace settings;

  SpeechClient::Model model(const char* name, const char* kind, const char* title, ModelState state) {
    return {
        .name = name, .kind = kind, .languages = {"en"},.title = title, .licence = "CC BY 4.0",
        .author = "NVIDIA", .size = 97'000'000,
        .state = state, .loaded = 0
    };
  }

  struct Harness {
    FakeSpeechClient client;
    SpeechModels models{client, [] {}};

    Harness() {
      client.listed = {
          model("emma", "voice", "Emma", ModelState::Ready), model("en", "listen", "English", ModelState::Ready),
          model("more", "listen", "More languages", ModelState::Absent)
      };
    }
    std::vector<SettingEntry> registry(bool speech = true, const Config& config = Config{}) {
      RegistryEnvironment env;
      env.speech = speech ? &models : nullptr;
      env.openPage = [](const std::string&, const std::string&) {};
      return buildSettingsRegistry(config, nullptr, nullptr, env);
    }
  };

  const SettingEntry* rowOn(const std::vector<SettingEntry>& rows, std::string_view page, std::string_view title) {
    for (const auto& row : rows) {
      if (row.title == title && settingsPageForEntry(row).id == page) {
        return &row;
      }
    }
    return nullptr;
  }

  const PageLinkSetting* link(const std::vector<SettingEntry>& rows, std::string_view id) {
    for (const auto& row : rows) {
      if (const auto* found = std::get_if<PageLinkSetting>(&row.control); found != nullptr && found->id == id) {
        return found;
      }
    }
    return nullptr;
  }

  void press(const SettingEntry* row) {
    TEST_CHECK(row != nullptr && std::holds_alternative<ButtonSetting>(row->control));
    std::get<ButtonSetting>(row->control).action();
  }

  void theRowsFollowTheSpeechFeatures() {
    Harness h;
    h.models.setWatched(true);
    const auto without = h.registry(false);
    TEST_CHECK(link(without, "accessibility.read_aloud_page") == nullptr);
    TEST_CHECK(rowOn(without, "live-captions", "English") == nullptr);

    const auto rows = h.registry();
    const auto* reading = link(rows, "accessibility.read_aloud_page");
    TEST_CHECK(reading != nullptr && reading->value == "Emma");
    TEST_CHECK(link(rows, "accessibility.live_captions_page") != nullptr);
    TEST_CHECK(link(rows, "accessibility.voice_typing_page") != nullptr);
    TEST_CHECK(rowOn(rows, "read-aloud", "Emma") != nullptr && rowOn(rows, "live-captions", "Emma") == nullptr);
    TEST_CHECK(rowOn(rows, "live-captions", "English") != nullptr && rowOn(rows, "voice-typing", "English") != nullptr);
  }

  void withSeveralVoicesTheLinkNamesOnlyAChosenOne() {
    Harness h;
    h.client.listed->push_back(model("amy", "voice", "Amy", ModelState::Ready));
    h.models.setWatched(true);
    const auto rows = h.registry();
    const auto* reading = link(rows, "accessibility.read_aloud_page");
    TEST_CHECK(reading != nullptr && reading->value != "Emma" && reading->value != "Amy" && !reading->value.empty());

    Config chosen;
    chosen.accessibility.readVoice = "amy";
    const auto picked = h.registry(true, chosen);
    reading = link(picked, "accessibility.read_aloud_page");
    TEST_CHECK(reading != nullptr && reading->value == "Amy");
  }

  void aLanguageRowDownloadsOrRemoves() {
    Harness h;
    h.models.setWatched(true);
    const auto rows = h.registry();
    press(rowOn(rows, "live-captions", "More languages"));
    press(rowOn(rows, "voice-typing", "English"));
    TEST_CHECK(h.client.count("download more") == 1 && h.client.count("remove en") == 1);
    const auto* offered = rowOn(rows, "read-aloud", "Emma");
    TEST_CHECK(offered != nullptr && offered->subtitle.ends_with("\nCC BY 4.0 · NVIDIA"));
  }

  void voiceTypingOffersEveryLanguageOfTheReadyModelsOnce() {
    Harness h;
    auto& models = *h.client.listed;
    models[2].languages = {"de", "en", "fr"};
    models[2].state = ModelState::Ready;
    models.push_back(model("later", "listen", "Later", ModelState::Absent));
    models.back().languages = {"ja"};
    h.models.setWatched(true);
    std::vector<std::string> offered;
    for (const auto& row : h.registry()) {
      const auto* select = std::get_if<SelectSetting>(&row.control);
      if (select != nullptr && row.path == std::vector<std::string>{"accessibility", "dictation_language"}) {
        for (const auto& option : select->options) {
          offered.push_back(option.value);
        }
      }
    }
    TEST_CHECK((offered == std::vector<std::string>{"", "en", "de", "fr"}));
  }

  void aMissingServiceCanBeAskedAgain() {
    Harness h;
    h.client.listed.reset();
    h.models.setWatched(true);
    const auto rows = h.registry();
    TEST_CHECK(rowOn(rows, "live-captions", "English") == nullptr);
    const std::size_t asked = h.client.asked;
    press(rowOn(rows, "live-captions", "!!speech.unavailable!!"));
    TEST_CHECK(h.client.asked == asked + 1);
  }

} // namespace

int main() {
  theRowsFollowTheSpeechFeatures();
  withSeveralVoicesTheLinkNamesOnlyAChosenOne();
  aLanguageRowDownloadsOrRemoves();
  voiceTypingOffersEveryLanguageOfTheReadyModelsOnce();
  aMissingServiceCanBeAskedAgain();
}
