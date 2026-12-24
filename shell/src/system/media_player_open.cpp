#include "system/media_player_open.h"

#include "dbus/mpris/mpris_service.h"
#include "system/app_open.h"

#include <string_view>

namespace media_player_open {

  namespace {

    // org.mpris.MediaPlayer2.vivaldi.instance1935 -> vivaldi
    std::string busNameApp(std::string_view busName) {
      constexpr std::string_view kPrefix = "org.mpris.MediaPlayer2.";
      if (!busName.starts_with(kPrefix)) {
        return {};
      }
      busName.remove_prefix(kPrefix.size());
      return std::string(busName.substr(0, busName.find('.')));
    }

  } // namespace

  void openPlayer(
      MprisService& mpris, CompositorPlatform* platform, const std::string& busName, const std::string& desktopEntry,
      Launch launch
  ) {
    // Chromium browsers send no DesktopEntry; their bus name holds the app name.
    const std::string hint = desktopEntry.empty() ? busNameApp(busName) : desktopEntry;
    // The shell focuses the window itself: a player's own Raise has no user input behind it, so the compositor only
    // marks it urgent.
    if (app_open::focusWindow(platform, hint)) {
      return;
    }
    if (mpris.raise(busName)) {
      return;
    }
    if (launch == Launch::Allowed) {
      (void)app_open::launch(hint);
    }
  }

} // namespace media_player_open
