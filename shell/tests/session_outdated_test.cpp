// After pacman updates the system from a terminal, the session still notices that it needs a restart: the running
// kernel's modules are gone, or a library or program it runs was replaced on disk.

#include "dbus/andromeda/session_outdated.h"
#include "tests/test_check.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace {

  constexpr const char* kExe = "/usr/bin/andromeda-shell";
  // A boot long before the test made its directory, and one after it.
  constexpr std::int64_t kBooted = 0;
  constexpr std::int64_t kNeverBooted = 4'000'000'000;

  std::string mapping(const std::string& path) {
    return "7f2a1c000000-7f2a1c028000 r--p 00000000 103:02 1311234                   " + path + "\n";
  }

} // namespace

int main() {
  using session_outdated::kernelModulesGone;
  using session_outdated::mapsReplacedSessionFile;

  {
    const auto root = std::filesystem::temp_directory_path() / ("session_outdated_" + std::to_string(::getpid()));
    std::filesystem::remove_all(root);
    // No modules directory at all (a container): nothing to say.
    TEST_CHECK(!kernelModulesGone(root, "7.3.8-1-cachyos", kBooted));
    std::filesystem::create_directories(root);
    // An empty directory says nothing either.
    TEST_CHECK(!kernelModulesGone(root, "7.3.8-1-cachyos", kBooted));
    std::filesystem::create_directories(root / "7.3.8-1-cachyos");
    TEST_CHECK(!kernelModulesGone(root, "7.3.8-1-cachyos", kBooted));
    // The update installed 7.3.9 and removed the running kernel's modules.
    std::filesystem::remove_all(root / "7.3.8-1-cachyos");
    std::filesystem::create_directories(root / "7.3.9-1-cachyos");
    TEST_CHECK(kernelModulesGone(root, "7.3.8-1-cachyos", kBooted));
    TEST_CHECK(!kernelModulesGone(root, "", kBooted));
    // Nothing changed the directory since boot: the running kernel never had modules there.
    TEST_CHECK(!kernelModulesGone(root, "7.3.8-1-cachyos", kNeverBooted));
    std::filesystem::remove_all(root);
  }

  TEST_CHECK(!mapsReplacedSessionFile("", kExe));
  TEST_CHECK(!mapsReplacedSessionFile(mapping("/usr/lib/libc.so.6") + mapping("[heap]"), kExe));
  TEST_CHECK(mapsReplacedSessionFile(mapping("/usr/lib/libc.so.6 (deleted)"), kExe));
  TEST_CHECK(mapsReplacedSessionFile(mapping("/usr/lib/libgallium-25.3.1.so (deleted)"), kExe));
  TEST_CHECK(mapsReplacedSessionFile(mapping("/usr/lib/libsystemd.so.0.41.0 (deleted)"), kExe));
  TEST_CHECK(mapsReplacedSessionFile(mapping("/usr/bin/andromeda-shell (deleted)"), kExe));
  // readlink of /proc/self/exe also ends in " (deleted)" once the program is replaced.
  const std::string replacedExe = std::string{kExe} + " (deleted)";
  TEST_CHECK(mapsReplacedSessionFile(mapping(replacedExe), replacedExe));
  // A replaced library that needs no restart, a deleted file outside /usr and a memfd are not reasons.
  TEST_CHECK(!mapsReplacedSessionFile(mapping("/usr/lib/libpng16.so.16 (deleted)"), kExe));
  TEST_CHECK(!mapsReplacedSessionFile(mapping("/tmp/libc.so.6 (deleted)"), kExe));
  TEST_CHECK(!mapsReplacedSessionFile(mapping("/memfd:wayland-shm (deleted)"), kExe));
  // A path with spaces keeps them.
  TEST_CHECK(mapsReplacedSessionFile(mapping("/usr/lib/libEGL_mesa.so.0 (deleted)"), "/usr/bin/a b"));
  TEST_CHECK(mapsReplacedSessionFile(mapping("/usr/bin/a b (deleted)"), "/usr/bin/a b"));
  // A line with too few fields is skipped.
  TEST_CHECK(!mapsReplacedSessionFile("7f2a1c000000-7f2a1c028000 r--p\n", kExe));
  return 0;
}
