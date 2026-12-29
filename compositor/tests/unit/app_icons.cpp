#include "overview/app_icons.h"

#include "check.h"
#include "loop_pump.h"

#include <cairo.h>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

using andromeda::ov::AppIcons;

namespace {
  std::filesystem::path g_dataHome;

  void writeIcon(const std::string& appId) {
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    CHECK(
        cairo_surface_write_to_png(surface, (g_dataHome / "pixmaps" / (appId + ".png")).c_str()) == CAIRO_STATUS_SUCCESS
    );
    cairo_surface_destroy(surface);
  }
} // namespace

ANDROMEDA_TEST(theLeastRecentlyUsedIconGoesPastTheByteLimit) {
  constexpr int kPx = 1024;
  constexpr std::size_t kFit = AppIcons::kMaxBytes / (std::size_t{kPx} * kPx * 4);
  static_assert(kFit >= 2);
  const auto name = [](std::size_t i) { return "big" + std::to_string(i); };

  AppIcons icons(test::eventLoop());
  std::size_t drawn = 0;
  static_cast<void>(icons.subscribe([&drawn] { ++drawn; }));
  for (std::size_t i = 0; i < kFit; ++i) {
    writeIcon(name(i));
    CHECK(icons.get(name(i), kPx) == nullptr);
  }
  test::pumpUntil([&] { return drawn == kFit; });

  CHECK(icons.get(name(0), kPx) != nullptr); // used again, so the next one is now the oldest
  writeIcon(name(kFit));
  CHECK(icons.get(name(kFit), kPx) == nullptr);
  test::pumpUntil([&] { return drawn == kFit + 1; });

  CHECK(icons.get(name(0), kPx) != nullptr);
  CHECK(icons.get(name(kFit), kPx) != nullptr);
  CHECK(icons.get(name(1), kPx) == nullptr);
}

ANDROMEDA_TEST(anIconAskedForAgainWhileItLoadsIsLoadedOnce) {
  writeIcon("twice");
  writeIcon("last");
  AppIcons icons(test::eventLoop());
  int drawn = 0;
  static_cast<void>(icons.subscribe([&drawn] { ++drawn; }));
  CHECK(icons.get("twice", 16) == nullptr);
  CHECK(icons.get("twice", 16) == nullptr);
  static_cast<void>(icons.get("last", 16));
  // Loads finish in the order asked for.
  test::pumpUntil([&] { return icons.get("last", 16) != nullptr; });
  CHECK_EQ(drawn, 2);
}

// An app picks its own app id: one that is a path must not have this process open a file of the app's choice.
ANDROMEDA_TEST(anAppIdIsNeverAPath) {
  const auto pictures = g_dataHome.parent_path() / "app";
  std::filesystem::create_directories(pictures);
  std::filesystem::create_directories(g_dataHome / "applications");
  writeIcon("picked");
  std::filesystem::copy_file(g_dataHome / "pixmaps/picked.png", pictures / "own.png",
                             std::filesystem::copy_options::overwrite_existing);
  std::ofstream(pictures / "entry.desktop") << "[Desktop Entry]\nIcon=" << (pictures / "own.png").string() << "\n";
  std::ofstream(g_dataHome / "applications/installed.desktop")
      << "[Desktop Entry]\nIcon=" << (pictures / "own.png").string() << "\n";
  AppIcons icons(test::eventLoop());
  const std::string entry = (pictures / "entry").string();
  const std::string climbing = "../../app/entry";
  const std::string picture = (pictures / "own.png").string();
  for (const std::string& id : {entry, climbing, picture}) {
    static_cast<void>(icons.get(id, 16));
  }
  static_cast<void>(icons.get("installed", 16)); // an installed app's file may name a picture by its path
  test::pumpUntil([&] { return icons.get("installed", 16) != nullptr; });
  for (const std::string& id : {entry, climbing, picture}) {
    CHECK(icons.get(id, 16) == nullptr);
  }
}

ANDROMEDA_TEST(theOldestMissIsForgottenPastTheCountLimit) {
  const auto name = [](std::size_t i) { return "none" + std::to_string(i); };
  AppIcons icons(test::eventLoop());
  for (std::size_t i = 0; i <= AppIcons::kMaxMisses; ++i) {
    static_cast<void>(icons.get(name(i), 16));
  }
  writeIcon("after");
  static_cast<void>(icons.get("after", 16));
  test::pumpUntil([&] { return icons.get("after", 16) != nullptr; });

  writeIcon(name(0));
  writeIcon(name(AppIcons::kMaxMisses));
  CHECK(icons.get(name(AppIcons::kMaxMisses), 16) == nullptr);        // a remembered miss
  test::pumpUntil([&] { return icons.get(name(0), 16) != nullptr; }); // forgotten, so looked up again
  CHECK(icons.get(name(AppIcons::kMaxMisses), 16) == nullptr);
}

ANDROMEDA_TEST(aNewIconThemeReplacesTheIconsOfTheOldOne) {
  const std::filesystem::path settings = g_dataHome.parent_path() / "config/gtk-3.0/settings.ini";
  std::filesystem::create_directories(settings.parent_path());
  const auto setTheme = [&](const std::string& theme) {
    std::filesystem::create_directories(g_dataHome / "icons" / theme / "48x48/apps");
    std::ofstream(settings) << "[Settings]\ngtk-icon-theme-name=" << theme << "\n";
  };
  setTheme("First");
  writeIcon("themed");
  AppIcons icons(test::eventLoop());
  static_cast<void>(icons.get("themed", 16));
  test::pumpUntil([&] { return icons.get("themed", 16) != nullptr; });

  int changes = 0;
  static_cast<void>(icons.subscribe([&changes] { ++changes; }));
  writeIcon("next");
  icons.refreshTheme();
  static_cast<void>(icons.get("next", 16));
  test::pumpUntil([&] { return changes == 1; });
  CHECK(icons.get("themed", 16) != nullptr); // the same theme drops nothing

  setTheme("Second");
  icons.refreshTheme();
  test::pumpUntil([&] { return changes == 2; });
  CHECK(icons.get("themed", 16) == nullptr); // asked for again
  test::pumpUntil([&] { return icons.get("themed", 16) != nullptr; });
  std::filesystem::remove(settings);
}

int main() {
  std::string root = (std::filesystem::temp_directory_path() / "andromeda-app-icons-XXXXXX").string();
  if (mkdtemp(root.data()) == nullptr) {
    return 1;
  }
  g_dataHome = std::filesystem::path(root) / "data";
  std::filesystem::create_directories(g_dataHome / "pixmaps");
  setenv("HOME", root.c_str(), 1);
  setenv("XDG_DATA_HOME", g_dataHome.c_str(), 1);
  setenv("XDG_DATA_DIRS", (root + "/system").c_str(), 1);
  setenv("XDG_CONFIG_HOME", (root + "/config").c_str(), 1);
  const int result = RUN_TESTS();
  std::filesystem::remove_all(root);
  return result;
}
