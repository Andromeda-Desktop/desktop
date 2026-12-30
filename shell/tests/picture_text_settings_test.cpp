// The Text in Pictures page of Settings: which rows there are and what their buttons ask of the service.
#include "config/config_types.h"
#include "fake_picture_text_client.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_registry.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
  using namespace settings;

  struct Harness {
    FakePictureTextClient client;
    PictureTextModels models{client, [] {}};

    Harness() {
      client.listed = {
          pictureTextModel("latin", "Latin", ModelState::Included),
          pictureTextModel("cyrillic", "Cyrillic", ModelState::Absent),
          pictureTextModel("devanagari", "Hindi and Marathi", ModelState::Ready)
      };
    }
    std::vector<SettingEntry> registry(bool there = true) {
      RegistryEnvironment env;
      env.pictureText = there ? &models : nullptr;
      env.openPage = [](const std::string&, const std::string&) {};
      return buildSettingsRegistry(Config{}, nullptr, nullptr, env);
    }
  };

  const SettingEntry* rowOn(const std::vector<SettingEntry>& rows, std::string_view section, std::string_view title) {
    for (const auto& row : rows) {
      if (row.title == title && settingsSectionId(row.section) == section) {
        return &row;
      }
    }
    return nullptr;
  }

  const ButtonSetting& button(const std::vector<SettingEntry>& rows, std::string_view title) {
    const auto* row = rowOn(rows, "text-in-pictures", title);
    TEST_CHECK(row != nullptr && std::holds_alternative<ButtonSetting>(row->control));
    return std::get<ButtonSetting>(row->control);
  }

  void thePageHoldsTheSwitchesAndTheScripts() {
    Harness h;
    h.models.setWatched(true);
    TEST_CHECK(rowOn(h.registry(false), "text-in-pictures", "Latin") == nullptr);
    const auto rows = h.registry();
    TEST_CHECK(settingsPartForEntry(*rowOn(rows, "text-in-pictures", "Latin")).id == "screenshot");
    for (const char* key : {"keep-line-breaks", "select-in-viewer"}) {
      const auto* row = rowOn(rows, "text-in-pictures", "!!settings.picture-text." + std::string(key) + "!!");
      TEST_CHECK(row != nullptr && std::get<ToggleSetting>(row->control).checked);
    }
    TEST_CHECK(button(rows, "Latin").label.empty());
    TEST_CHECK(button(rows, "Latin").value == "!!settings.picture-text.included!!");
    TEST_CHECK(button(rows, "Cyrillic").label == "!!settings.accessibility.download!!");
    TEST_CHECK(button(rows, "Hindi and Marathi").label == "!!settings.accessibility.remove!!");
    button(rows, "Cyrillic").action();
    button(rows, "Hindi and Marathi").action();
    TEST_CHECK(h.client.count("download cyrillic") == 1 && h.client.count("remove devanagari") == 1);
  }

  void aFailedDownloadSaysWhy() {
    Harness h;
    h.models.setWatched(true);
    h.client.modelListener("cyrillic", ModelState::Absent, 0, ModelFailure::NoSpace);
    const auto rows = h.registry();
    const auto* row = rowOn(rows, "text-in-pictures", "Cyrillic");
    TEST_CHECK(row != nullptr && row->subtitle == "!!settings.accessibility.failed-space!!");
    TEST_CHECK(button(rows, "Cyrillic").value.empty());
  }

  void aMissingServiceCanBeAskedAgain() {
    Harness h;
    h.client.listed.reset();
    h.models.setWatched(true);
    const auto rows = h.registry();
    TEST_CHECK(rowOn(rows, "text-in-pictures", "Latin") == nullptr);
    const auto asked = h.client.count("models");
    button(rows, "!!settings.picture-text.unavailable!!").action();
    TEST_CHECK(h.client.count("models") == asked + 1);
  }
} // namespace

TEST_MAIN(picture_text_settings) {
  thePageHoldsTheSwitchesAndTheScripts();
  aFailedDownloadSaysWhy();
  aMissingServiceCanBeAskedAgain();
  return 0;
}
