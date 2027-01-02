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
  assert(appOf("appstream:apk/org.fossify.calendar") == "apk/org.fossify.calendar" && !appOf("appstream:apk/"));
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
  assert(failure("conflict", "file") != failure("conflict") && failure("space", "file") == failure("space"));
  for (const char* reason : {"changed", "script", "half", "broken", "distribution", "architecture", "runner", "phone", "refused", "android"}) {
    assert(failure(reason, "file") != failure("other"));
  }
  // What a window or a file manager hands over: a file, never another address.
  assert(pathOf("/home/ada/a b.deb") == "/home/ada/a b.deb" && pathOf("file:///home/ada/a%20b.deb") == "/home/ada/a b.deb");
  assert(!pathOf("https://example.com/a.deb") && !pathOf("--page=x") && !pathOf("appstream:org.gimp.GIMP"));
  assert(failure("space") != failure("other") && failure("never heard of") == failure("other"));
  assert(openSource("GPL-3.0-or-later") && !openSource("LicenseRef-proprietary=https://x") && !openSource(""));
}
