// Drives default_apps::setDefault directly (the same call the Default Apps page's control makes) against a
// mimeapps.list path given on argv, then reads back currentDefault to confirm the round trip.
#include "system/default_apps.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

int main(int argc, char** argv) {
  // --effective <category>: prints the default the Default Apps page shows (every mimeapps.list in XDG order).
  if (argc == 3 && std::strcmp(argv[1], "--effective") == 0) {
    for (const auto& spec : default_apps::categories()) {
      if (argv[2] == spec.mimeType) {
        std::puts(default_apps::effectiveDefault(spec.category).c_str());
        return 0;
      }
    }
    return 1;
  }
  // --pick <category> <desktop-id>: the Default Apps page's pick (setUserDefault), then prints effectiveDefault.
  if (argc == 4 && std::strcmp(argv[1], "--pick") == 0) {
    for (const auto& spec : default_apps::categories()) {
      if (argv[2] == spec.mimeType) {
        (void)default_apps::setUserDefault(spec.category, argv[3]);
        std::puts(default_apps::effectiveDefault(spec.category).c_str());
        return 0;
      }
    }
    return 1;
  }
  if (argc != 4) {
    std::puts("usage: default_apps_set <mimeapps.list path> <category> <desktop-id> | --effective <category>");
    return 1;
  }
  const std::filesystem::path path = argv[1];
  const std::string categoryName = argv[2];
  const std::string desktopId = argv[3];

  default_apps::Category category{};
  bool found = false;
  for (const auto& spec : default_apps::categories()) {
    if (categoryName == spec.mimeType) {
      category = spec.category;
      found = true;
      break;
    }
  }
  if (!found) {
    std::printf("FAIL unknown category %s\n", categoryName.c_str());
    return 1;
  }

  const std::vector<std::string> types{categoryName};
  const bool wrote = default_apps::setDefault(path, types, desktopId);
  std::printf("%s setDefault(%s, %s)\n", wrote ? "PASS" : "FAIL", categoryName.c_str(), desktopId.c_str());

  const std::string readBack = default_apps::currentDefault(path, category);
  const bool matches = readBack == desktopId;
  std::printf("%s currentDefault reads back %s (got %s)\n", matches ? "PASS" : "FAIL", desktopId.c_str(), readBack.c_str());

  return wrote && matches ? 0 : 1;
}
