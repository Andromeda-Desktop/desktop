#include "i18n/i18n.h"
#include "launcher/settings_provider.h"
#include "shell/settings/settings_pages.h"
#include "tests/test_check.h"

#include <algorithm>
#include <cstdlib>

int main(int argc, char** argv) {
  TEST_CHECK(argc == 2);
  setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1);
  i18n::Service::instance().init("en");
  const Config config{};
  const auto registry = settings::buildSettingsRegistry(config, nullptr);
  const auto wifi = launcher::settingsResults(registry, config, "wifi");
  TEST_CHECK(std::ranges::contains(wifi, "wifi", &LauncherResult::id));
  const auto dark = launcher::settingsResults(registry, config, "dark");
  TEST_CHECK(std::ranges::contains(dark, "entry:theme.mode", &LauncherResult::id));
  const auto display = launcher::settingsResults(registry, config, "display");
  const auto displays = std::ranges::find(display, "displays", &LauncherResult::id);
  TEST_CHECK(displays != display.end() && displays->score > 0.0);
  for (const auto* word : {"sticky", "slow", "bounce", "mouse keys", "dwell", "hover", "click", "assistive"}) {
    const auto found = launcher::settingsResults(registry, config, word);
    TEST_CHECK(std::ranges::contains(found, "accessibility", &LauncherResult::id));
  }
}
