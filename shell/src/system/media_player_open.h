#pragma once

#include <string>

class CompositorPlatform;
class MprisService;

namespace media_player_open {

  // Never: the lock screen, which must not start programs behind the lock.
  enum class Launch : bool { Allowed, Never };

  // Brings the player forward: the shell focuses its window, else its own MPRIS Raise, else (when allowed) a launch of
  // its desktop entry.
  void openPlayer(
      MprisService& mpris, CompositorPlatform* platform, const std::string& busName, const std::string& desktopEntry,
      Launch launch
  );

} // namespace media_player_open
