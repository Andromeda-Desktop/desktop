#include "dbus/andromeda/session_outdated.h"

#include "protocols/ipc_channel.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace session_outdated {

  namespace {

    constexpr std::string_view kDeleted = " (deleted)";

    // What every session runs and a desktop release replaces: the compositor and the shell. An update of a single app
    // leaves both alone, and needs no restart.
    constexpr std::array<const char*, 2> kPrograms{"andromeda", "andromeda-shell"};

    // File name prefixes of the libraries whose update needs a new session: glibc, systemd, mesa.
    constexpr std::array<std::string_view, 8> kLibraries{
        "libc.so", "ld-linux", "libsystemd.so", "libgallium", "libEGL_mesa", "libGLX_mesa", "libgbm.so", "libvulkan_",
    };

    std::string readText(const char* path) {
      std::ifstream in(path, std::ios::binary);
      return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

    // The path of one maps line: what follows the five fields address, perms, offset, dev and inode.
    std::string_view mappedPath(std::string_view line) {
      std::size_t at = 0;
      for (int field = 0; field < 5; ++field) {
        at = line.find_first_not_of(' ', at);
        if (at == std::string_view::npos) {
          return {};
        }
        at = line.find(' ', at);
        if (at == std::string_view::npos) {
          return {};
        }
      }
      at = line.find_first_not_of(' ', at);
      return at == std::string_view::npos ? std::string_view{} : line.substr(at);
    }

    // The compositor, which made the socket itself; 0 without one.
    pid_t compositorPid() {
      const char* path = std::getenv("ANDROMEDA_SOCKET");
      if (path == nullptr || path[0] == '\0') {
        return 0;
      }
      // A deadline already past: nothing here waits for a busy compositor.
      const auto compositor = ipc::checkPeer(ipc::connectTo(path, ipc::Deadline{}));
      return compositor.has_value() ? compositor->pid : 0;
    }

    // When a process started, in seconds since the epoch; 0 when it cannot be read.
    std::int64_t startedAt(const std::string& pid) {
      const std::string stat = readText(("/proc/" + pid + "/stat").c_str());
      // The name in parentheses can hold anything. The start is field 22, the 20th after it, in ticks since the boot.
      std::size_t at = stat.rfind(')');
      for (int field = 0; field < 20 && at != std::string::npos; ++field) {
        at = stat.find(' ', at + 1);
      }
      const long ticks = ::sysconf(_SC_CLK_TCK);
      timespec up{};
      if (at == std::string::npos || ticks <= 0 || ::clock_gettime(CLOCK_BOOTTIME, &up) != 0) {
        return 0;
      }
      const std::int64_t start = std::strtoll(stat.c_str() + at, nullptr, 10) / ticks;
      return start > 0 ? std::time(nullptr) - (up.tv_sec - start) : 0;
    }

  } // namespace

  std::string runningKernel() {
    std::string release = readText("/proc/sys/kernel/osrelease");
    while (!release.empty() && (release.back() == '\n' || release.back() == ' ')) {
      release.pop_back();
    }
    return release;
  }

  std::int64_t bootTime() {
    const std::string stat = readText("/proc/stat");
    const std::size_t at = stat.find("\nbtime ");
    if (at == std::string::npos) {
      return 0;
    }
    try {
      return std::stoll(stat.substr(at + 7));
    } catch (const std::exception&) {
      return 0;
    }
  }

  bool kernelModulesGone(const std::filesystem::path& modules, std::string_view release, std::int64_t bootTime) {
    std::error_code ec;
    if (release.empty() || !std::filesystem::is_directory(modules, ec)) {
      return false;
    }
    // A kernel run without modules in this directory (built by hand, a container) only counts once a package
    // changed the directory after boot.
    struct stat info {};
    if (::stat(modules.c_str(), &info) != 0 || info.st_mtime < bootTime) {
      return false;
    }
    std::filesystem::directory_iterator kernels(modules, ec);
    if (ec || kernels == std::filesystem::directory_iterator{}) {
      return false;
    }
    return !std::filesystem::is_directory(modules / release, ec);
  }

  std::int64_t sessionStart() {
    const pid_t compositor = compositorPid();
    const std::int64_t start = compositor > 0 ? startedAt(std::to_string(compositor)) : 0;
    return start > 0 ? start : startedAt("self");
  }

  std::int64_t installedAt(const std::filesystem::path& path) {
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0 ? info.st_ctime : 0;
  }

  bool mapsReplacedLibrary(std::string_view maps, const std::function<bool(const std::string& path)>& replaced) {
    std::string_view before;
    while (!maps.empty()) {
      const std::size_t end = maps.find('\n');
      const std::string_view line = maps.substr(0, end);
      maps = end == std::string_view::npos ? std::string_view{} : maps.substr(end + 1);
      std::string_view path = mappedPath(line);
      // A library has several lines, one after the other.
      if (!path.starts_with("/usr/") || path == before) {
        continue;
      }
      before = path;
      const bool deleted = path.ends_with(kDeleted);
      if (deleted) {
        path.remove_suffix(kDeleted.size());
      }
      const std::string_view name = path.substr(path.rfind('/') + 1);
      if (std::ranges::any_of(kLibraries, [name](std::string_view prefix) { return name.starts_with(prefix); })
          && (deleted || replaced(std::string(path)))) {
        return true;
      }
    }
    return false;
  }

  bool needsBoot(std::string_view package) {
    static constexpr std::array<std::string_view, 4> kPrefixes{"linux", "nvidia", "intel-ucode", "amd-ucode"};
    // What programs are built with, not what runs.
    static constexpr std::array<std::string_view, 4> kUnused{"-headers", "-dev", "-docs", "-doc"};
    return std::ranges::any_of(
               kPrefixes,
               [package](std::string_view prefix) {
                 return package == prefix || (package.starts_with(prefix) && package[prefix.size()] == '-');
               }
           )
        && std::ranges::none_of(kUnused, [package](std::string_view suffix) { return package.ends_with(suffix); });
  }

  Need restartNeed() {
    const std::int64_t now = std::time(nullptr);
    const std::int64_t start = sessionStart();
    const auto replaced = [start, now](const std::filesystem::path& path) {
      return cameAfter(installedAt(path), start, now);
    };
    const char* test = std::getenv("ANDROMEDA_TEST_PROGRAM_DIR");
    const std::filesystem::path programs = test != nullptr ? test : "/usr/bin";
    const std::int64_t booted = bootTime();
    return {
        .andromeda = std::ranges::any_of(kPrograms, [&](const char* name) { return replaced(programs / name); }),
        // Debian packages write the note from their scripts, and it goes with the boot; Arch has none.
        .system = (booted > 0 && kernelModulesGone(kModulesDir, runningKernel(), booted))
            || ::access("/run/reboot-required", F_OK) == 0
            || mapsReplacedLibrary(readText("/proc/self/maps"), replaced),
    };
  }

} // namespace session_outdated
