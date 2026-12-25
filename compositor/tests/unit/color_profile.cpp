#include "output/color_profile.h"

#include "check.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {
  namespace fs = std::filesystem;

  struct Profiles {
    fs::path dir = fs::temp_directory_path() / std::format("andromeda-color-profile-{}", getpid());

    Profiles() { fs::create_directories(dir); }
    ~Profiles() { fs::remove_all(dir); }

    // The name Andromeda shows for a profile FILE.icc that calls itself `name`.
    std::string shownName(std::string_view file, std::string_view name, std::string_view options = "") const {
      const fs::path path = dir / std::format("{}.icc", file);
      const std::string command = std::format("python3 tests/harness/icc_profile.py '{}' '{}' {}", path.string(), name, options);
      CHECK(std::system(command.c_str()) == 0);
      const andromeda::ColorProfile profile = andromeda::loadColorProfile(path.string(), nullptr);
      CHECK_EQ(profile.error, "");
      CHECK(profile.transform != nullptr);
      return profile.name;
    }
  };
} // namespace

// The name goes into every list of displays, which holds UTF-8 only.
ANDROMEDA_TEST(aProfileNameIsAlwaysText) {
  const Profiles profiles;
  CHECK_EQ(profiles.shownName("plain", "Test P3"), "Test P3");
  CHECK_EQ(profiles.shownName("latin-1", "\xC9"
                                         "cran"),
           "latin-1");
  CHECK_EQ(profiles.shownName("utf-8", "Écran"), "utf-8");
#if LCMS_NAMES_ARE_UTF8
  CHECK_EQ(profiles.shownName("version-4", "Écran", "--version-4"), "Écran");
  // The name is cut at 255 bytes, here in the middle of a character.
  std::string longName(254, 'x');
  CHECK_EQ(profiles.shownName("long", longName + "é", "--version-4"), longName);
#endif
}

ANDROMEDA_TEST(aFileNameThatIsNotTextIsRefused) {
  const andromeda::ColorProfile profile = andromeda::loadColorProfile("/tmp/\xC9"
                                                                       "cran.icc",
                                                                       nullptr);
  CHECK(profile.setting.empty() && profile.transform == nullptr);
  CHECK(profile.error.contains("rename the file"));
}

int main() { return RUN_TESTS(); }
