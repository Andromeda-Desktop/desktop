// After an update, from Settings or a terminal, every program of the session still notices that a restart waits: the
// running kernel's modules are gone, or a library or one of Andromeda's programs was replaced after the session
// started.

#include "dbus/andromeda/session_outdated.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

  // A boot long before the test made its directory, and one after it.
  constexpr std::int64_t kBooted = 0;
  constexpr std::int64_t kNeverBooted = 4'000'000'000;

  std::string mapping(const std::string& path) {
    return "7f2a1c000000-7f2a1c028000 r--p 00000000 103:02 1311234                   " + path + "\n";
  }

} // namespace

TEST_MAIN(session_outdated) {
  using session_outdated::cameAfter;
  using session_outdated::kernelModulesGone;
  using session_outdated::mapsReplacedLibrary;
  using session_outdated::needsBoot;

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

  // A program that ran before the update still maps the file that is gone.
  const auto untouched = [](const std::string&) { return false; };
  TEST_CHECK(!mapsReplacedLibrary("", untouched));
  TEST_CHECK(!mapsReplacedLibrary(mapping("/usr/lib/libc.so.6") + mapping("[heap]"), untouched));
  TEST_CHECK(mapsReplacedLibrary(mapping("/usr/lib/libc.so.6 (deleted)"), untouched));
  TEST_CHECK(mapsReplacedLibrary(mapping("/usr/lib/libgallium-25.3.1.so (deleted)"), untouched));
  TEST_CHECK(mapsReplacedLibrary(mapping("/usr/lib/libsystemd.so.0.41.0 (deleted)"), untouched));
  // One that started after it maps the new file, which came after the session.
  const auto onlyMesa = [](const std::string& path) { return path == "/usr/lib/libEGL_mesa.so.0"; };
  TEST_CHECK(mapsReplacedLibrary(mapping("/usr/lib/libc.so.6") + mapping("/usr/lib/libEGL_mesa.so.0"), onlyMesa));
  TEST_CHECK(!mapsReplacedLibrary(mapping("/usr/lib/libc.so.6"), onlyMesa));
  // A library that needs no restart, a program, a file outside /usr and a memfd are not reasons.
  const auto all = [](const std::string&) { return true; };
  TEST_CHECK(!mapsReplacedLibrary(mapping("/usr/lib/libpng16.so.16 (deleted)"), all));
  TEST_CHECK(!mapsReplacedLibrary(mapping("/usr/bin/andromeda-store (deleted)"), all));
  TEST_CHECK(!mapsReplacedLibrary(mapping("/tmp/libc.so.6 (deleted)"), all));
  TEST_CHECK(!mapsReplacedLibrary(mapping("/memfd:wayland-shm (deleted)"), all));
  // A line with too few fields is skipped.
  TEST_CHECK(!mapsReplacedLibrary("7f2a1c000000-7f2a1c028000 r--p\n", all));

  // From before the session, after it, and from a future that only a clock that is behind has.
  TEST_CHECK(!cameAfter(100, 200, 300) && !cameAfter(200, 200, 300));
  TEST_CHECK(cameAfter(250, 200, 300));
  TEST_CHECK(!cameAfter(400, 200, 300));
  TEST_CHECK(!cameAfter(0, 200, 300) && !cameAfter(250, 0, 300)); // no file, no known start

  TEST_CHECK(
      needsBoot("linux") && needsBoot("linux-cachyos") && needsBoot("nvidia-open-dkms") && needsBoot("amd-ucode")
  );
  TEST_CHECK(
      !needsBoot("linux-headers") && !needsBoot("linux-libc-dev") && !needsBoot("linuxconsole") && !needsBoot("mesa")
  );

  {
    // Without a compositor to ask, the session starts with this program. A desktop release then replaces the shell.
    ::unsetenv("ANDROMEDA_SOCKET");
    const auto programs = std::filesystem::temp_directory_path() / ("session_programs_" + std::to_string(::getpid()));
    std::filesystem::create_directories(programs);
    ::setenv("ANDROMEDA_TEST_PROGRAM_DIR", programs.c_str(), 1);
    const std::int64_t start = session_outdated::sessionStart();
    TEST_CHECK(start > 0 && start <= std::time(nullptr) && start > std::time(nullptr) - 60);
    TEST_CHECK(!session_outdated::restartNeed().andromeda);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::ofstream(programs / "andromeda-files") << "an app";
    TEST_CHECK(!session_outdated::restartNeed().andromeda);
    std::ofstream(programs / "andromeda-shell.new") << "new";
    // The package's own time is older than the session; when it was put there is what counts.
    std::filesystem::last_write_time(
        programs / "andromeda-shell.new", std::filesystem::file_time_type::clock::now() - std::chrono::hours(72)
    );
    std::filesystem::rename(programs / "andromeda-shell.new", programs / "andromeda-shell");
    TEST_CHECK(session_outdated::restartNeed().andromeda);
    std::filesystem::remove_all(programs);
  }
  return 0;
}
