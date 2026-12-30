#include "dbus/andromeda/app_access.h"
#include "i18n/i18n.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <string>
#include <vector>

TEST_MAIN(app_access) {
  TEST_CHECK(argc == 2 && ::setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1) == 0);
  i18n::Service::instance().init("en");
  using app_access::Access;

  // The widest first, folders of one kind in one row, other programs' settings apart from the user's folders.
  const auto rows = app_access::list({"files:xdg-pictures", "files:xdg-music/Podcasts", "files:host:ro", "files:xdg-config/gtk-3.0:ro",
                            "network", "talk:org.freedesktop.Flatpak"});
  TEST_CHECK(rows.size() == 5);
  TEST_CHECK(rows[0].wide && rows[0].words == std::vector<std::string>{"talk:org.freedesktop.Flatpak"});
  TEST_CHECK(rows[1].wide && rows[1].words == std::vector<std::string>{"files:host"} && rows[1].label == "All your files, to read");
  TEST_CHECK(rows[2].label == "Pictures, Podcasts" && rows[2].words.size() == 2 && !rows[2].wide);
  TEST_CHECK(rows[4].words == std::vector<std::string>{"files:xdg-config/gtk-3.0"});
  TEST_CHECK(rows[3].label == "Internet" && !rows[3].wide);
  TEST_CHECK(app_access::line({"network"}) == "Internet" && app_access::line({}).empty());
  TEST_CHECK(app_access::line({"network", "files:home", "devices:all"}) == "Your home folder and 2 more");
  TEST_CHECK(app_access::all({"network", "files:home", "devices:all"}) ==
             "Your home folder; Camera, microphone, all devices; Internet");
  // The way to play sound is the way to record it: an app that has it never asks for the microphone.
  const auto labels = [](const std::vector<std::string>& permissions) {
    std::string all;
    for (const Access& row : app_access::list(permissions)) {
      all += (all.empty() ? "" : "; ") + row.label;
    }
    return all;
  };
  TEST_CHECK(labels({"sockets:pulseaudio"}) == "Microphone, and playing sound");
  TEST_CHECK(app_access::list({"files:xdg-run/pipewire-0", "sockets:pulseaudio"}).at(0).words.size() == 2);
  TEST_CHECK(labels({"devices:all"}) == "Camera, microphone, all devices" && labels({"devices:input"}) == "Game controllers");
  TEST_CHECK(labels({"talk:org.freedesktop.secrets", "sockets:ssh-auth", "files:~/.ssh:ro"}) == "Your saved passwords; Your sign-in keys");
  TEST_CHECK(labels({"features:bluetooth", "system:org.bluez", "system:org.freedesktop.UDisks2"}) == "Bluetooth; System services");
  TEST_CHECK(labels({"files:/media", "files:/mnt:ro", "files:host-etc", "talk:org.gtk.vfs.*", "files:~/Games"}) ==
         "Other drives, System files, Network drives, ~/Games");
  TEST_CHECK(labels({"talk:org.kde.konsole", "files:xdg-run/discord-ipc-0", "someday:x"}) == "Some of your other apps");
  // What lets an app out of its box counts as such, under whatever name.
  for (const char* word : {"talk:org.freedesktop.*", "talk:org.freedesktop.impl.portal.PermissionStore", "files:xdg-config",
                           "files:~/.local/share/flatpak/overrides", "files:/run/docker.sock"}) {
    const auto out = app_access::list({word});
    TEST_CHECK(out.size() == 1 && out[0].wide && out[0].label == "Can start programs outside its sandbox");
  }
  TEST_CHECK(!app_access::list({"files:xdg-config:ro"}).at(0).wide && !app_access::list({"files:xdg-config/fontconfig"}).at(0).wide);
  const auto bare = app_access::list({"full"});
  TEST_CHECK(bare.size() == 1 && bare[0].wide && bare[0].fixed && bare[0].label == "Everything that you can");
  TEST_CHECK(app_access::list({"snap"}).size() == 1 && app_access::list({"snap"})[0].fixed && !app_access::list({"snap"})[0].wide);
  return 0;
}
