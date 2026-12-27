#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

// Whether an update waits for a restart. It is read from the files an update leaves behind, compared with the start of
// this session and of the system, and never remembered: so every program of the session gives the same answer, one that
// starts after the update too, and only a new session or a new boot ends it.
namespace session_outdated {

  // What waits for the restart.
  struct Need {
    // The compositor or the shell: this session still runs the version before.
    bool andromeda = false;
    // The kernel, a driver or a library the whole session runs on.
    bool system = false;

    explicit operator bool() const noexcept { return andromeda || system; }
    bool operator==(const Need&) const = default;
  };

  // The running kernel's release, such as "7.3.8-1-cachyos"; empty when it cannot be read.
  [[nodiscard]] std::string runningKernel();

  // True when `modules` lists kernels but none for `release`, and changed after `bootTime` (seconds since the epoch):
  // an update removed the running kernel's modules, and until the next boot that kernel cannot load a module.
  [[nodiscard]] bool
  kernelModulesGone(const std::filesystem::path& modules, std::string_view release, std::int64_t bootTime);

  // When the system booted, in seconds since the epoch (btime in /proc/stat); 0 when it cannot be read.
  [[nodiscard]] std::int64_t bootTime();

  // When the compositor of this session started, in seconds since the epoch. Without one to ask (another desktop), when
  // this program did. Counted back from now, so a clock that was wrong at the login does not matter.
  [[nodiscard]] std::int64_t sessionStart();

  // When the file at `path` was put there, in seconds since the epoch; 0 without one. A package manager keeps the
  // modification time of the package, so this is the time of the last change of its inode.
  [[nodiscard]] std::int64_t installedAt(const std::filesystem::path& path);

  // True when a file that was put there at `installed` came after `start`. One from after `now` says nothing: the clock
  // is behind.
  [[nodiscard]] constexpr bool cameAfter(std::int64_t installed, std::int64_t start, std::int64_t now) noexcept {
    return start > 0 && installed > start && installed <= now;
  }

  // True when `maps` (the text of /proc/<pid>/maps) maps the C library, systemd's library or a Mesa graphics driver from
  // /usr, and an update replaced it since the session started: the file mapped is gone, or `replaced` says so of its
  // path, for a program that started after the update.
  [[nodiscard]] bool
  mapsReplacedLibrary(std::string_view maps, const std::function<bool(const std::string& path)>& replaced);

  // True for a package whose new version runs only after the next boot, and that leaves no file to compare: a kernel, the
  // NVIDIA driver, processor microcode.
  [[nodiscard]] bool needsBoot(std::string_view package);

  // Reads all of it: Andromeda's programs, this program's libraries, the kernel, and Debian's own note.
  [[nodiscard]] Need restartNeed();

  // Where kernel packages put each kernel's modules.
  inline constexpr const char* kModulesDir = "/usr/lib/modules";

} // namespace session_outdated
