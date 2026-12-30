// The graphics card choice on pretend computers: which card is offered, what an app gets to start on it, and the choice
// kept for each app, for apps started here and for files opened with an app.
#include "system/app_graphics.h"

#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "system/launch_context.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <gio/gdesktopappinfo.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

namespace {

  namespace fs = std::filesystem;
  using app_graphics::Choice;

  struct Computer {
    fs::path sysfs;

    explicit Computer(fs::path at) : sysfs(std::move(at)) { fs::create_directories(sysfs / "bus/pci/devices"); }

    void device(const std::string& slot, const char* vendor, const char* pciClass) const {
      const fs::path dir = sysfs / "bus/pci/devices" / slot;
      fs::create_directories(dir);
      std::ofstream(dir / "vendor") << vendor << '\n';
      std::ofstream(dir / "class") << pciClass << '\n';
    }

    void card(const std::string& slot, const char* vendor, const char* driver, bool boot, bool renders = true) const {
      device(slot, vendor, "0x030000");
      const fs::path dir = sysfs / "bus/pci/devices" / slot;
      std::ofstream(dir / "boot_vga") << (boot ? 1 : 0) << '\n';
      fs::create_directories(sysfs / "bus/pci/drivers" / driver);
      fs::create_symlink("../../drivers/" + std::string(driver), dir / "driver");
      fs::create_directories(dir / "drm" / (renders ? "renderD128" : "card0"));
    }

    [[nodiscard]] std::string fast() const {
      const auto card = app_graphics::fastCard(app_graphics::cards(sysfs));
      return card.has_value() ? card->slot : std::string();
    }
  };

  constexpr const char* kIntel = "0x8086";
  constexpr const char* kAmd = "0x1002";
  constexpr const char* kNvidia = "0x10de";

  void whichCard(const fs::path& temp) {
    const Computer intelNvidia(temp / "intel-nvidia");
    intelNvidia.card("0000:00:02.0", kIntel, "i915", true);
    intelNvidia.card("0000:01:00.0", kNvidia, "nvidia", false);
    TEST_CHECK(intelNvidia.fast() == "0000:01:00.0");

    const Computer amdAmd(temp / "amd-amd");
    amdAmd.card("0000:03:00.0", kAmd, "amdgpu", false);
    amdAmd.device("0000:03:00.1", kAmd, "0x040300");
    amdAmd.card("0000:07:00.0", kAmd, "amdgpu", true);
    amdAmd.device("0000:07:00.2", kAmd, "0x108000"); // the security processor beside a processor's own graphics
    TEST_CHECK(amdAmd.fast() == "0000:03:00.0");

    const Computer intelArc(temp / "intel-arc");
    intelArc.card("0000:00:02.0", kIntel, "i915", true);
    intelArc.card("0000:03:00.0", kIntel, "xe", false);
    TEST_CHECK(intelArc.fast() == "0000:03:00.0");

    // Nothing to choose.
    const Computer one(temp / "one");
    one.card("0000:00:02.0", kIntel, "i915", true);
    TEST_CHECK(one.fast().empty());
    TEST_CHECK(app_graphics::cards(one.sysfs).size() == 1);

    const Computer none(temp / "none");
    TEST_CHECK(none.fast().empty());
    TEST_CHECK(app_graphics::cards(temp / "missing").empty());

    // A desktop computer that already draws everything on the fast card.
    const Computer desktop(temp / "desktop");
    desktop.card("0000:01:00.0", kNvidia, "nvidia", true);
    desktop.card("0000:0b:00.0", kAmd, "amdgpu", false);
    desktop.device("0000:0b:00.2", kAmd, "0x108000");
    TEST_CHECK(desktop.fast().empty());

    // A card set aside for a virtual machine cannot draw for apps.
    const Computer aside(temp / "aside");
    aside.card("0000:00:02.0", kIntel, "i915", true);
    aside.card("0000:01:00.0", kNvidia, "vfio-pci", false, false);
    TEST_CHECK(aside.fast().empty());
  }

  void settings() {
    using Lines = std::vector<std::string>;
    TEST_CHECK(app_graphics::environment({.slot = "0000:03:00.0", .driver = "amdgpu"})
               == Lines{"DRI_PRIME=pci-0000_03_00_0"});
    TEST_CHECK(app_graphics::environment({.slot = "0000:01:00.0", .driver = "nouveau"})
               == Lines{"DRI_PRIME=pci-0000_01_00_0"});
    TEST_CHECK(app_graphics::environment({.slot = "0000:01:00.0", .driver = "nvidia"}).front()
               == "__NV_PRIME_RENDER_OFFLOAD=1");
  }

  void choices(const fs::path& config) {
    TEST_CHECK(app_graphics::savedChoice("org.blender.Blender") == Choice::Automatic);
    TEST_CHECK(app_graphics::saveChoice("org.blender.Blender.desktop", Choice::Fast));
    TEST_CHECK(app_graphics::saveChoice("name with; odd = [signs]", Choice::Fast));
    TEST_CHECK(app_graphics::savedChoice("org.blender.Blender") == Choice::Fast);
    TEST_CHECK(app_graphics::savedChoice("name with; odd = [signs]") == Choice::Fast);
    TEST_CHECK(app_graphics::saveChoice("org.blender.Blender", Choice::Standard));
    TEST_CHECK(app_graphics::savedChoice("org.blender.Blender") == Choice::Standard);
    TEST_CHECK(app_graphics::saveChoice("org.blender.Blender", Choice::Automatic));
    TEST_CHECK(app_graphics::saveChoice("name with; odd = [signs]", Choice::Automatic));
    TEST_CHECK(app_graphics::savedChoice("org.blender.Blender") == Choice::Automatic);
    TEST_CHECK(!app_graphics::saveChoice("", Choice::Fast));

    // A game whose desktop entry asks for the fast card starts there until the user says no.
    TEST_CHECK(app_graphics::startsOnFast("game", true) && !app_graphics::startsOnFast("editor", false));
    TEST_CHECK(app_graphics::setStartsOnFast("game", true, false));
    TEST_CHECK(!app_graphics::startsOnFast("game", true));
    TEST_CHECK(app_graphics::setStartsOnFast("game", true, true));
    TEST_CHECK(app_graphics::savedChoice("game") == Choice::Automatic);
    TEST_CHECK(fs::exists(config / "andromeda/app-graphics.conf"));
  }

  // What a started app wrote to `file`; the test ends when it never does.
  std::string received(const fs::path& file) {
    for (int i = 0; i < 200; ++i) {
      if (std::ifstream in(file); in) {
        std::stringstream text;
        text << in.rdbuf();
        if (text.str().ends_with("done\n")) {
          fs::remove(file);
          return text.str();
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    TEST_CHECK(!"the app did not start");
    return {};
  }

  void launches(const fs::path& temp) {
    const fs::path script = temp / "record";
    const fs::path out = temp / "received";
    std::ofstream(script) << "#!/bin/sh\nprintf '%s|%s|%s\\ndone\\n' \"$DRI_PRIME\" \"$OWN\" \"$1\" > \"" << out.string() << "\"\n";
    fs::permissions(script, fs::perms::owner_all);
    const std::string fast = "pci-0000_03_00_0";

    DesktopEntry app{.id = "painter", .name = "Painter", .exec = script.string() + " plain"};
    TEST_CHECK(desktop_entry_launch::startsOnFastGraphics(app) == false);
    TEST_CHECK(desktop_entry_launch::launchEntry(app));
    TEST_CHECK(received(out) == "||plain\ndone\n");
    TEST_CHECK(desktop_entry_launch::launchEntry(app, {.fastGraphics = true}));
    TEST_CHECK(received(out) == fast + "||plain\ndone\n");

    desktop_entry_launch::setStartsOnFastGraphics(app, true);
    TEST_CHECK(desktop_entry_launch::startsOnFastGraphics(app) == true);
    app.exec = "OWN=1 " + script.string() + " own";
    TEST_CHECK(desktop_entry_launch::launchEntry(app));
    TEST_CHECK(received(out) == fast + "|1|own\ndone\n");
    app.exec = "env -u NOTHING OWN=2 " + script.string() + " env";
    TEST_CHECK(desktop_entry_launch::launchEntry(app));
    TEST_CHECK(received(out) == fast + "|2|env\ndone\n");
    const DesktopAction action{.id = "new", .name = "New", .exec = script.string() + " action"};
    TEST_CHECK(desktop_entry_launch::launchAction(action, app.id, "", false));
    TEST_CHECK(received(out) == fast + "||action\ndone\n");

    // A file opened with the app follows the same choice.
    const fs::path file = temp / "data/applications/painter.desktop";
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "[Desktop Entry]\nType=Application\nName=Painter\nExec=" << script.string() << " %f\n";
    GDesktopAppInfo* info = g_desktop_app_info_new_from_filename(file.c_str());
    TEST_CHECK(info != nullptr);
    GList* files = g_list_append(nullptr, g_file_new_for_path("/tmp/a.png"));
    TEST_CHECK(g_app_info_launch(G_APP_INFO(info), files, app_launch::context({}, G_APP_INFO(info)).get(), nullptr));
    TEST_CHECK(received(out) == fast + "||/tmp/a.png\ndone\n");
    desktop_entry_launch::setStartsOnFastGraphics(app, false);
    TEST_CHECK(g_app_info_launch(G_APP_INFO(info), files, app_launch::context("token", G_APP_INFO(info)).get(), nullptr));
    TEST_CHECK(received(out) == "||/tmp/a.png\ndone\n");
    g_list_free_full(files, g_object_unref);
    g_object_unref(info);

    // Nothing is offered or changed on a computer with one card, whatever is saved.
    desktop_entry_launch::setStartsOnFastGraphics(app, true);
    app.exec = script.string() + " one";
    setenv("ANDROMEDA_TEST_SYSFS", (temp / "one").c_str(), 1);
    TEST_CHECK(!desktop_entry_launch::startsOnFastGraphics(app).has_value());
    TEST_CHECK(desktop_entry_launch::launchEntry(app, {.fastGraphics = true}));
    TEST_CHECK(received(out) == "||one\ndone\n");
  }

} // namespace

TEST_MAIN(app_graphics) {
  char dir[] = "/tmp/andromeda-app-graphics-XXXXXX";
  TEST_CHECK(mkdtemp(dir) != nullptr);
  const fs::path temp = dir;
  setenv("HOME", dir, 1);
  setenv("XDG_CONFIG_HOME", (temp / "config").c_str(), 1);
  setenv("XDG_DATA_HOME", (temp / "data").c_str(), 1);
  setenv("XDG_STATE_HOME", (temp / "state").c_str(), 1);
  setenv("XDG_CACHE_HOME", (temp / "cache").c_str(), 1);
  setenv("ANDROMEDA_TEST_SYSFS", (temp / "amd-amd").c_str(), 1);
  unsetenv("ANDROMEDA_CONFIG_HOME");
  unsetenv("DRI_PRIME");
  unsetenv("OWN");
  whichCard(temp);
  settings();
  choices(temp / "config");
  launches(temp);
  fs::remove_all(temp);
  return 0;
}
