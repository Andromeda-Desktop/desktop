#pragma once

#include "protocols/toml.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// What `andromeda-shell lock` shows after it crashed. A lock screen that crashes at every start leaves the session on
// the compositor's blank with no way in, so each step leaves more out. session/andromeda-lock.service writes one line
// per crash, the time after boot in seconds, to crashFile(); an unlock, a log out or a restart on purpose removes the
// file. No step changes what unlocks: it is the same PAM stack, and the plain steps take the password only.
namespace lock_recovery {

  enum class Look : std::uint8_t {
    Full,
    Plain, // loads no pictures, widgets, media, cards, face or finger; the user's language, sizes and keyboard stay
    Bare,  // also the built-in language and sizes, drawn without the graphics driver
  };

  // Crashes this old no longer count. Long, as a crash on a key press or on the minute comes as late as the user types.
  inline constexpr double kWindowSeconds = 600.0;
  inline constexpr int kCrashesToPlain = 2;
  inline constexpr int kCrashesToBare = 4;

  // `text` is what crashFile() holds, `now` the time after boot. A line that is no time, or one from the future, is not
  // a crash.
  [[nodiscard]] int recentCrashes(std::string_view text, double now);
  [[nodiscard]] Look lookAfter(int crashes);

  [[nodiscard]] std::filesystem::path crashFile();
  [[nodiscard]] Look currentLook();
  // For the shell: a lock process that is away crashed, so it is on its way back.
  [[nodiscard]] bool crashedLately();
  void forgetCrashes();

  // The settings file of a Plain or Bare lock screen: what `user` (ConfigService::configTable()) says about reading,
  // typing and when to lock, and the rest at values that load no file.
  [[nodiscard]] std::string settingsText(const toml::table& user, Look look);

  // From here on this process reads its settings from a directory of its own, so nothing in the user's files can stop
  // it. Call it while the process has one thread. The user's files are read in a child that may crash or hang.
  void enterOwnSettings(Look look);

  // The PAM helper of such a process: its modules find the user's own files again (a security key in ~/.config).
  void restoreUserEnvironment();

} // namespace lock_recovery
