#include "dbus/andromeda/session_outdated.h"

#include <algorithm>
#include <array>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <sys/stat.h>

namespace session_outdated {

  namespace {

    constexpr std::string_view kDeleted = " (deleted)";

    // File name prefixes of the libraries whose update needs a new session (as SoftwareUpdateService's package list:
    // glibc, systemd, mesa).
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

  bool mapsReplacedSessionFile(std::string_view maps, std::string_view exe) {
    if (exe.ends_with(kDeleted)) {
      exe.remove_suffix(kDeleted.size());
    }
    while (!maps.empty()) {
      const std::size_t end = maps.find('\n');
      const std::string_view line = maps.substr(0, end);
      maps = end == std::string_view::npos ? std::string_view{} : maps.substr(end + 1);
      std::string_view path = mappedPath(line);
      if (!path.starts_with("/usr/") || !path.ends_with(kDeleted)) {
        continue;
      }
      path.remove_suffix(kDeleted.size());
      const std::string_view name = path.substr(path.rfind('/') + 1);
      if ((!exe.empty() && path == exe)
          || std::ranges::any_of(kLibraries, [name](std::string_view prefix) { return name.starts_with(prefix); })) {
        return true;
      }
    }
    return false;
  }

  bool restartNeeded() {
    if (const std::int64_t booted = bootTime(); booted > 0 && kernelModulesGone(kModulesDir, runningKernel(), booted)) {
      return true;
    }
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return mapsReplacedSessionFile(readText("/proc/self/maps"), ec ? std::string{} : exe.string());
  }

} // namespace session_outdated
