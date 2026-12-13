// Control center toggle tiles show their service's state; a click on an enabled tile changes that service.
#include "idle/idle_inhibitor.h"
#include "notification/notification_manager.h"
#include "shell/control_center/sheet/quick_footer_layout.h"
#include "shell/control_center/shortcut_registry.h"
#include "shell/control_center/shortcut_services.h"
#include "tests/test_check.h"

#include <cstdlib>
#include <functional>
#include <memory>
#include <string_view>

namespace {

  void checkToggleTile(
      std::string_view type, const ShortcutServices& services, const std::function<bool()>& serviceOn,
      const std::function<void(bool)>& setServiceOn
  ) {
    const std::unique_ptr<Shortcut> tile = ShortcutRegistry::create(type, services);
    TEST_CHECK(tile != nullptr);
    TEST_CHECK(tile->isToggle());

    for (const bool on : {true, false, true}) {
      setServiceOn(on);
      TEST_CHECK(tile->active() == on);
      TEST_CHECK(tile->currentIcon() == (on ? tile->iconOn() : tile->iconOff()));
    }

    if (!tile->enabled()) {
      tile->onClick();
      TEST_CHECK(serviceOn() && tile->active());
      return;
    }
    tile->onClick();
    TEST_CHECK(!serviceOn() && !tile->active());
    tile->onClick();
    TEST_CHECK(serviceOn() && tile->active());
  }

  void checkQuickFooter() {
    const auto plan = [](float available, bool hasStatus = true) {
      return quickFooterLayout(available, 40.0F, 8.0F, 4, 48.0F, hasStatus);
    };
    TEST_CHECK(plan(336.0F).showStatus && !plan(336.0F).wrapActions);
    TEST_CHECK(!plan(336.0F, false).showStatus);
    TEST_CHECK(plan(240.0F).showStatus && !plan(240.0F).wrapActions);
    TEST_CHECK(!plan(239.0F).showStatus && !plan(239.0F).wrapActions);
    TEST_CHECK(!plan(184.0F).showStatus && !plan(184.0F).wrapActions);
    TEST_CHECK(plan(183.0F).wrapActions && plan(183.0F).actionWidth == 40.0F);
    TEST_CHECK(plan(32.0F).wrapActions && plan(32.0F).actionWidth == 32.0F);
  }

} // namespace

int main() {
  checkQuickFooter();
  // Plugin shortcuts resolve before built-ins; an empty data dir keeps the user's plugins out.
  ::setenv("ANDROMEDA_DATA_HOME", "/nonexistent/control-center-tiles-test", 1);

  NotificationManager notifications;
  checkToggleTile(
      "notification", ShortcutServices{.notifications = &notifications},
      [&notifications] { return notifications.doNotDisturb(); },
      [&notifications](bool on) { notifications.setDoNotDisturb(on); }
  );

  // No Wayland or logind backend: the tile shows the state but a click holds nothing, as the caffeine IPC.
  IdleInhibitor inhibitor;
  TEST_CHECK(!ShortcutRegistry::create("caffeine", ShortcutServices{.idleInhibitor = &inhibitor})->enabled());
  checkToggleTile(
      "caffeine", ShortcutServices{.idleInhibitor = &inhibitor}, [&inhibitor] { return inhibitor.enabled(); },
      [&inhibitor](bool on) { inhibitor.setEnabled(on); }
  );

  TEST_CHECK(!ShortcutRegistry::create("lid_keep_awake", ShortcutServices{.idleInhibitor = &inhibitor})->enabled());
  checkToggleTile(
      "lid_keep_awake", ShortcutServices{.idleInhibitor = &inhibitor}, [&inhibitor] { return inhibitor.lidKeepAwake(); },
      [&inhibitor](bool on) { inhibitor.setLidKeepAwake(on); }
  );

  return 0;
}
