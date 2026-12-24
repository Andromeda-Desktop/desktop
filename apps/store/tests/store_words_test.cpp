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
  assert(rows[0].wide && !rows[0].switchable && rows[0].words == std::vector<std::string>{"talk:org.freedesktop.Flatpak"});
  assert(rows[1].wide && rows[1].words == std::vector<std::string>{"files:host"} && rows[1].label == "All your files, to read");
  assert(rows[2].label == "Pictures, Podcasts" && rows[2].words.size() == 2 && !rows[2].wide);
  assert(rows[3].words == std::vector<std::string>{"files:xdg-config/gtk-3.0"});
  assert(rows[4].label == "Internet" && !rows[4].wide && rows[4].switchable);
  assert(accessLine({"network"}) == "Internet" && accessLine({}).empty());
  assert(accessLine({"network", "files:home", "devices:all"}) == "Your home folder and 2 more");

  constexpr std::int64_t kNow = 1'800'000'000;
  constexpr std::int64_t kDay = 86'400;
  assert(ago(kNow - 60, kNow) == "Today" && ago(kNow - kDay, kNow) == "Yesterday" && ago(kNow - 9 * kDay, kNow) == "9 days ago");
  assert(ago(kNow - 21 * kDay, kNow) == "3 weeks ago" && ago(kNow - 400 * kDay, kNow) == "13 months ago");
  assert(ago(kNow - 900 * kDay, kNow) == "2 years ago" && ago(0, kNow).empty() && ago(kNow + 1, kNow).empty());

  assert(appOf("appstream:org.gimp.GIMP") == "org.gimp.GIMP" && appOf("appstream://org.gimp.GIMP.desktop") == "org.gimp.GIMP");
  assert(!appOf("https://flathub.org/apps/org.gimp.GIMP") && !appOf("appstream:") && !appOf("appstream:a%20b"));
  assert(failure("space") != failure("other") && failure("never heard of") == failure("other"));
  assert(openSource("GPL-3.0-or-later") && !openSource("LicenseRef-proprietary=https://x") && !openSource(""));
}
