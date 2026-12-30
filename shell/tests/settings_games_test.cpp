// The Games page opens with any number of values picked for the stats pill, a full list with its footnote too.
#include "shell/live_activity/stats_pick.h"
#include "shell/settings/settings_content_games.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

  std::size_t rowsWith(std::vector<std::string> values) {
    Flex page;
    std::string part = "game-bar"; // the bar's values stand open
    settings::addSettingsGames(
        page, {.parts = {.open = &part, .highlight = {}, .rebuild = [] {}}, .values = settings::StatsValueRows{
                   .keys = std::move(values), .game = true, .setOverride = [](auto, auto) {}, .changed = [] {}
               }}
    );
    return page.children().back()->children().size();
  }

} // namespace

TEST_MAIN(settings_games) {
  std::vector<std::string> values;
  std::size_t open = 0;
  for (std::size_t i = 0; i < stats_pick::kMost; ++i) {
    values.emplace_back(stats_pick::kGameNames[i].key);
    if (values.size() < stats_pick::kMost) {
      open = rowsWith(values);
    }
  }
  TEST_CHECK(rowsWith(values) == open + 1);
  return EXIT_SUCCESS;
}
