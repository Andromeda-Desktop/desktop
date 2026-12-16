#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

// An update installed outside Settings (pacman -Syu in a terminal, another updater) does not tell the session that it
// must restart. These read what such an update leaves behind.
namespace session_outdated {

  // The running kernel's release, such as "7.3.8-1-cachyos"; empty when it cannot be read.
  [[nodiscard]] std::string runningKernel();

  // True when `modules` lists kernels but none for `release`, and changed after `bootTime` (seconds since the epoch):
  // an update removed the running kernel's modules, and until the next boot that kernel cannot load a module.
  [[nodiscard]] bool
  kernelModulesGone(const std::filesystem::path& modules, std::string_view release, std::int64_t bootTime);

  // When the system booted, in seconds since the epoch (btime in /proc/stat); 0 when it cannot be read.
  [[nodiscard]] std::int64_t bootTime();

  // True when `maps` (the text of /proc/<pid>/maps) maps a file under /usr that an update has since replaced, and the
  // file is the program `exe` itself, the C library, systemd's library or a Mesa graphics driver: the new version runs
  // only in a new session.
  [[nodiscard]] bool mapsReplacedSessionFile(std::string_view maps, std::string_view exe);

  // The kernel check against /usr/lib/modules and the maps check on this process.
  [[nodiscard]] bool restartNeeded();

  // Where kernel packages put each kernel's modules.
  inline constexpr const char* kModulesDir = "/usr/lib/modules";

} // namespace session_outdated
