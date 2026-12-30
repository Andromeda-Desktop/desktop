#include "core/deferred_call.h"
#include "launcher/panel_provider.h"
#include "shell/panel/panel_manager.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <utility>
#include <vector>

namespace {
  void runDeferred() {
    for (auto& call : DeferredCall::takePending()) {
      call();
    }
  }
} // namespace

// A launcher pick of an app window panel (Wallpaper) opens it: a toggle would close the open, focused window.
TEST_MAIN(launcher_panel_pick) {
  PanelManager manager;
  bool open = true;
  std::vector<bool> toggles;
  manager.setWindowPanel(
      "wallpaper",
      [&open, &toggles](bool toggle, wl_output*, std::string) {
        toggles.push_back(toggle);
        if (toggle && open) {
          open = false;
        } else {
          open = true;
        }
      },
      [&open] { open = false; }, [&open] { return open; }
  );
  PanelProvider provider({
      .open = [&manager](std::string id, std::string context) {
        manager.openFromLauncher(std::move(id), std::move(context));
      },
  });

  TEST_CHECK(provider.activate(LauncherResult{.id = "wallpaper"}));
  runDeferred();
  TEST_CHECK(open);
  TEST_CHECK(toggles.size() == 1 && !toggles[0]);

  open = false;
  toggles.clear();
  TEST_CHECK(provider.activate(LauncherResult{.id = "wallpaper"}));
  runDeferred();
  TEST_CHECK(open);
  TEST_CHECK(toggles.size() == 1);
  return 0;
}
