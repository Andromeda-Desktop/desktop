// The Full look's own settings: how wide it is, and what its list of apps shows first.

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "launcher/launcher_settings.h"
#include "shell/launcher/launcher_panel.h"
#include "shell/panel/panel_manager.h"
#include "tests/launcher_panel_test_access.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <unistd.h>

class LauncherPanelTestAccess::FullLook {
public:
  static void open(LauncherPanel& panel, bool apps) {
    panel.m_browserMode = true;
    TEST_CHECK(apps ? panel.m_view.set(launcher_view::Apps{}) : panel.m_view.set(launcher_view::Default{}));
    panel.m_query.clear();
    panel.applyDefaultView();
  }
  static void fill(LauncherPanel& panel, bool recent, bool pinned) {
    panel.m_browserMode = true;
    panel.m_hasRecentlyUsed = recent;
    panel.m_hasPinnedApplications = pinned;
    panel.updateCategoryFilterModel({{"Internet", "world"}, {"Development", "code"}});
  }
  static bool shows(const LauncherPanel& panel, LauncherDefaultView view) {
    switch (view) {
    case LauncherDefaultView::Recent:
      return panel.m_activeCategoryType == LauncherPanel::RecentlyUsed;
    case LauncherDefaultView::Pinned:
      return panel.m_activeCategoryType == LauncherPanel::Pinned;
    case LauncherDefaultView::All:
      return panel.m_activeCategoryType == LauncherPanel::All;
    case LauncherDefaultView::Categories:
      return panel.m_activeCategoryType == LauncherPanel::Category && panel.m_activeCategory == "Development";
    }
    return false;
  }
};

namespace {
  void runDeferred() {
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }
} // namespace

TEST_MAIN(launcher_full_look) {
  using View = LauncherDefaultView;
  using Access = LauncherPanelTestAccess::FullLook;
  const auto home = std::filesystem::temp_directory_path() / ("launcher-full-look-" + std::to_string(::getpid()));
  std::filesystem::create_directories(home);
  ::setenv("HOME", home.c_str(), 1);
  // Two folders: in one, a save still on its way to the disk is read back as the user's own config file.
  ::setenv("ANDROMEDA_CONFIG_HOME", (home / "config").c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", (home / "state").c_str(), 1);
  {
    PanelManager manager;
    ConfigService config;
    LauncherPanel panel(&config, nullptr, nullptr);

    // Untouched, it is what it was: 780 wide, all apps.
    TEST_CHECK(panel.preferredWidth() == LauncherPanel(nullptr, nullptr, nullptr).preferredWidth());
    Access::fill(panel, true, true);
    Access::open(panel, true);
    TEST_CHECK(Access::shows(panel, View::All));

    const float before = panel.preferredWidth();
    TEST_CHECK(config.setOverride({"shell", "launcher", "width"}, std::int64_t{1000}));
    runDeferred();
    TEST_CHECK(panel.preferredWidth() > before);

    for (const auto& [key, view] :
         {std::pair{"recent", View::Recent}, std::pair{"pinned", View::Pinned},
          std::pair{"categories", View::Categories}, std::pair{"all", View::All}}) {
      TEST_CHECK(config.setOverride({"shell", "launcher", "default_view"}, std::string(key)));
      runDeferred();
      Access::fill(panel, true, true);
      Access::open(panel, true);
      TEST_CHECK(Access::shows(panel, view));
      // The bare field has no list to choose from.
      Access::open(panel, false);
      TEST_CHECK(Access::shows(panel, View::All));
    }

    // Nothing pinned yet: all apps, not an empty list.
    TEST_CHECK(config.setOverride({"shell", "launcher", "default_view"}, std::string("pinned")));
    runDeferred();
    Access::fill(panel, true, false);
    Access::open(panel, true);
    TEST_CHECK(Access::shows(panel, View::All));

    // The other looks keep the width they have.
    TEST_CHECK(config.setOverride({"shell", "launcher", "layout"}, std::string("simple")));
    runDeferred();
    TEST_CHECK(panel.preferredWidth() == before);
  }
  std::error_code ignored;
  std::filesystem::remove_all(home, ignored);
  return 0;
}
