#include "store_words.h"

#include "i18n/i18n.h"

#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

int main() {
  i18n::Service::instance().addDomain("store", ANDROMEDA_TRANSLATIONS_DIR);
  i18n::Service::instance().init("en");
  using namespace store_words;

  // The widest first, folders of one kind in one row, other programs' settings apart from the user's folders.
  const auto rows = access({"files:xdg-pictures", "files:xdg-music/Podcasts", "files:host:ro", "files:xdg-config/gtk-3.0:ro",
                            "network", "talk:org.freedesktop.Flatpak"});
  assert(rows.size() == 5);
  assert(rows[0].wide && rows[0].words == std::vector<std::string>{"talk:org.freedesktop.Flatpak"});
  assert(rows[1].wide && rows[1].words == std::vector<std::string>{"files:host"} && rows[1].label == "All your files, to read");
  assert(rows[2].label == "Pictures, Podcasts" && rows[2].words.size() == 2 && !rows[2].wide);
  assert(rows[4].words == std::vector<std::string>{"files:xdg-config/gtk-3.0"});
  assert(rows[3].label == "Internet" && !rows[3].wide);
  assert(accessLine({"network"}) == "Internet" && accessLine({}).empty());
  assert(accessLine({"network", "files:home", "devices:all"}) == "Your home folder and 2 more");
  // The way to play sound is the way to record it: an app that has it never asks for the microphone.
  const auto labels = [](const std::vector<std::string>& permissions) {
    std::string all;
    for (const Access& row : access(permissions)) {
      all += (all.empty() ? "" : "; ") + row.label;
    }
    return all;
  };
  assert(labels({"sockets:pulseaudio"}) == "Microphone, and playing sound");
  assert(access({"files:xdg-run/pipewire-0", "sockets:pulseaudio"}).at(0).words.size() == 2);
  assert(labels({"devices:all"}) == "Camera, microphone, all devices" && labels({"devices:input"}) == "Game controllers");
  assert(labels({"talk:org.freedesktop.secrets", "sockets:ssh-auth", "files:~/.ssh:ro"}) == "Your saved passwords; Your sign-in keys");
  assert(labels({"features:bluetooth", "system:org.bluez", "system:org.freedesktop.UDisks2"}) == "Bluetooth; System services");
  assert(labels({"files:/media", "files:/mnt:ro", "files:host-etc", "talk:org.gtk.vfs.*", "files:~/Games"}) ==
         "Other drives, System files, Network drives, ~/Games");
  assert(labels({"talk:org.kde.konsole", "files:xdg-run/discord-ipc-0", "someday:x"}) == "Some of your other apps");
  // What lets an app out of its box counts as such, under whatever name.
  for (const char* word : {"talk:org.freedesktop.*", "talk:org.freedesktop.impl.portal.PermissionStore", "files:xdg-config",
                           "files:~/.local/share/flatpak/overrides", "files:/run/docker.sock"}) {
    const auto out = access({word});
    assert(out.size() == 1 && out[0].wide && out[0].label == "Can start programs outside its sandbox");
  }
  assert(!access({"files:xdg-config:ro"}).at(0).wide && !access({"files:xdg-config/fontconfig"}).at(0).wide);

  constexpr std::int64_t kNow = 1'800'000'000;
  constexpr std::int64_t kDay = 86'400;
  assert(ago(kNow - 60, kNow) == "Today" && ago(kNow - kDay, kNow) == "Yesterday" && ago(kNow - 9 * kDay, kNow) == "9 days ago");
  assert(ago(kNow - 21 * kDay, kNow) == "3 weeks ago" && ago(kNow - 400 * kDay, kNow) == "13 months ago");
  assert(ago(kNow - 900 * kDay, kNow) == "2 years ago" && ago(0, kNow).empty() && ago(kNow + 1, kNow).empty());

  assert(count(0) == "0" && count(987) == "987" && count(1'049) == "1,000" && count(9'951) == "10,000" && count(54'486) == "54,000");
  assert(count(994'999) == "990,000" && count(995'000) == "1 million" && count(1'120'000) == "1.1 million");
  assert(count(4'018'969) == "4 million" && count(12'340'000) == "12 million");
  assert(rating(4.249) == "4.2" && rating(4.96) == "5.0" && rating(0.0) == "0.0");
  assert(goes(kNow + kDay - 1, kNow) == "Goes in 23 hours" && goes(kNow + 3600, kNow) == "Goes in 1 hour");
  assert(goes(kNow + 3599, kNow) == "Goes within the hour" && goes(kNow - 9, kNow) == "Goes within the hour");
  assert(appOf("appstream:org.gimp.GIMP") == "org.gimp.GIMP" && appOf("appstream://org.telegram.desktop") == "org.telegram.desktop");
  assert(!appOf("https://flathub.org/apps/org.gimp.GIMP") && !appOf("appstream:") && !appOf("appstream:a%20b"));
  assert(appOfUnit("app-flatpak-org.kde.krita-4711.scope") == "org.kde.krita" && appOfUnit("krita") == "krita");
  assert(appOfUnit("app-flatpak-io.github.a\\x2db.App-1.scope") == "io.github.a-b.App");
  const std::vector<std::pair<std::string, std::string>> apps{{"org.gimp.GIMP", "GIMP"}, {"org.kde.krita", "Krita the painter"}};
  assert(readAppList(appList("My apps", apps)) == apps);
  assert(readAppList("org.a.A\r\n\n# org.b.B\n../etc/x\nhello world\norg.a.A  again\n\torg.c.C\norg.d.D\tD").size() == 2);
  assert(readAppList("").empty() && readAppList("%PDF-1.7 \x01").empty());
  assert(stayed("denied") == "It wasn't removed. This computer didn't allow it.");
  // Another place has its own words where Flathub's would be wrong.
  assert(failure("network", "system") != failure("network") && failure("space", "system") == failure("space"));
  const auto bare = access({"full"});
  assert(bare.size() == 1 && bare[0].wide && bare[0].fixed && bare[0].label == "Everything that you can");
  assert(access({"snap"}).size() == 1 && access({"snap"})[0].fixed && !access({"snap"})[0].wide);
  assert(failure("space") != failure("other") && failure("never heard of") == failure("other"));
  assert(openSource("GPL-3.0-or-later") && !openSource("LicenseRef-proprietary=https://x") && !openSource(""));
}
