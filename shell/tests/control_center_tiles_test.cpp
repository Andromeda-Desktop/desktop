// Control center toggle tiles show their service's state; a click on an enabled tile changes that service.
#include "compositors/rotation_lock.h"
#include "core/timer_manager.h"
#include "i18n/i18n_service.h"
#include "idle/idle_inhibitor.h"
#include "notification/notification_manager.h"
#include "shell/control_center/sheet/quick_footer_layout.h"
#include "shell/control_center/sheet/quick_tile_grid.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/shortcuts/shortcut_services.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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

  void checkStoredTiles() {
    using quick_tiles::Tile;
    using quick_tiles::parse;
    using quick_tiles::store;
    // A plain id, as every config written before sizes existed holds it, takes the default size.
    TEST_CHECK((parse("wifi") == Tile{.id = "wifi", .wide = true}));
    TEST_CHECK((parse("airplane") == Tile{.id = "airplane", .wide = false}));
    TEST_CHECK((parse("wifi:round") == Tile{.id = "wifi", .wide = false}));
    TEST_CHECK((parse("airplane:wide") == Tile{.id = "airplane", .wide = true}));
    TEST_CHECK((parse("author/plugin:entry") == Tile{.id = "author/plugin:entry", .wide = false}));
    TEST_CHECK((parse(":wide") == Tile{.id = ":wide", .wide = false}));
    for (const char* stored : {"wifi", "airplane", "wifi:round", "airplane:wide", "author/plugin:entry:wide"}) {
      TEST_CHECK(store(parse(stored)) == stored);
    }
    TEST_CHECK(store(parse("wifi:wide")) == "wifi" && store(parse("airplane:round")) == "airplane");
  }

  void checkTileGrid() {
    using quick_tiles::Place;
    using quick_tiles::Tile;
    const auto places = [](std::string_view sizes) {
      std::vector<Tile> tiles;
      for (const char size : sizes) {
        tiles.push_back({.id = std::to_string(tiles.size()), .wide = size == 'w'});
      }
      return quick_tiles::place(tiles);
    };
    TEST_CHECK(places("").empty());
    // The default page: four pills over six drops, full; the next tile starts page 2.
    const std::vector<Place> page = places("wwwwrrrrrrw");
    TEST_CHECK((page[1] == Place{.page = 0, .row = 0, .half = 1, .slot = 0}));
    TEST_CHECK((page[3] == Place{.page = 0, .row = 1, .half = 1, .slot = 0}));
    TEST_CHECK((page[4] == Place{.page = 0, .row = 2, .half = 0, .slot = 0}));
    TEST_CHECK((page[9] == Place{.page = 0, .row = 2, .half = 1, .slot = 2}));
    TEST_CHECK((page[10] == Place{.page = 1, .row = 0, .half = 0, .slot = 0}));
    // A pill never shares a half; a later drop fills the gap it left.
    const std::vector<Place> gap = places("rwr");
    TEST_CHECK((gap[1] == Place{.page = 0, .row = 0, .half = 1, .slot = 0}));
    TEST_CHECK((gap[2] == Place{.page = 0, .row = 0, .half = 0, .slot = 1}));
    // Once a page turned, an earlier one stays as it is.
    const std::vector<Place> turned = places("wwwwwrwr");
    TEST_CHECK((turned[5] == Place{.page = 0, .row = 2, .half = 1, .slot = 0}));
    TEST_CHECK((turned[6] == Place{.page = 1, .row = 0, .half = 0, .slot = 0}));
    TEST_CHECK((turned[7] == Place{.page = 1, .row = 0, .half = 1, .slot = 0}));
    // 18 drops or 6 pills fill a page, and no two tiles share a place.
    TEST_CHECK(places(std::string(18, 'r')).back().page == 0 && places(std::string(19, 'r')).back().page == 1);
    TEST_CHECK(places(std::string(6, 'w')).back().page == 0 && places(std::string(7, 'w')).back().page == 1);
    const std::vector<Place> mixed = places("rwrrwrrrwwrwrrrrwrrwrwrrw");
    for (std::size_t i = 0; i < mixed.size(); ++i) {
      TEST_CHECK(mixed[i].row < quick_tiles::kRows && mixed[i].half < quick_tiles::kHalves);
      TEST_CHECK(mixed[i].slot < quick_tiles::kRoundPerHalf);
      TEST_CHECK(std::ranges::count(mixed, mixed[i]) == 1);
    }
  }

} // namespace

TEST_MAIN(control_center_tiles) {
  checkQuickFooter();
  checkStoredTiles();
  checkTileGrid();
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

  // The rotation lock follows what the compositor reports for the screen that turns, and asks it to change.
  {
    std::string panel = "eDP-1";
    std::string mode = "tablet";
    std::string held;
    RotationLock lock;
    TEST_CHECK(!lock.available());
    lock.setOutputs({
        .connectorWith = [&panel](std::string_view key) { return key == "rotation" ? panel : std::string(); },
        .property = [&mode, &held](const std::string& connector, std::string_view key) -> std::string {
          TEST_CHECK(connector == "eDP-1");
          return key == "auto_rotate" ? mode : key == "rotation_lock" ? held : "";
        },
        .setProperty = [&held](const std::string& connector, const std::string& key, const std::string& value) {
          TEST_CHECK(connector == "eDP-1" && key == "rotation_lock");
          held = value == "current" ? "90" : value;
        },
    });
    std::vector<bool> shown;
    lock.setChangeCallback([&shown](bool locked) { shown.push_back(locked); });
    checkToggleTile(
        "rotation_lock", ShortcutServices{.rotationLock = &lock}, [&held] { return !held.empty(); },
        [&held](bool on) { held = on ? "90" : ""; }
    );
    // The lock found at start is not news; a later change is, once.
    TEST_CHECK(lock.refresh() && lock.available() && lock.locked() && shown.empty());
    held.clear();
    TEST_CHECK(lock.refresh() && !lock.refresh() && shown == std::vector{false});
    // Never turning, or no sensor: no control.
    mode = "never";
    TEST_CHECK(lock.refresh() && !lock.available() && shown.size() == 1);
    mode = "tablet";
    panel.clear();
    TEST_CHECK(!lock.available());
    TEST_CHECK(!ShortcutRegistry::create("rotation_lock", ShortcutServices{.rotationLock = &lock})->enabled());
    TEST_CHECK(!ShortcutRegistry::create("rotation_lock", ShortcutServices{})->enabled());
  }

  // Caffeine with an end: the label says when, a plain switch drops the end, and it turns itself off.
  {
    i18n::Service::instance().init("en");
    using Clock = std::chrono::system_clock;
    const auto label = [&inhibitor] {
      return ShortcutRegistry::create("caffeine", ShortcutServices{.idleInhibitor = &inhibitor})->displayLabel();
    };
    inhibitor.setEnabled(false);
    int changes = 0;
    inhibitor.setChangeCallback([&changes] { ++changes; });
    inhibitor.enableUntil(Clock::now() + std::chrono::hours(1));
    TEST_CHECK(inhibitor.enabled() && inhibitor.end().has_value() && changes == 1);
    TEST_CHECK(label().starts_with("Until "));
    inhibitor.enableUntil(Clock::now() + std::chrono::hours(2));
    TEST_CHECK(inhibitor.enabled() && changes == 2);
    inhibitor.setEnabled(true);
    TEST_CHECK(inhibitor.enabled() && !inhibitor.end().has_value() && label() == "Caffeine");
    inhibitor.enableUntil(Clock::now() + std::chrono::milliseconds(30));
    for (int i = 0; i < 200 && inhibitor.enabled(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      TimerManager::instance().tick();
    }
    TEST_CHECK(!inhibitor.enabled() && !inhibitor.end().has_value());
  }

  return 0;
}
