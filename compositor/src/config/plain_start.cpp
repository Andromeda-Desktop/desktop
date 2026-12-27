#include "config/plain_start.h"

#include "config/config.h"
#include "protocols/crash_times.h"

#include <string>

namespace andromeda {

  bool plainStartDue(std::string_view crashes, double now) {
    return crash_times::count(crashes, now - kPlainStartWindowS, now) >= kPlainStartCrashes;
  }

  void applyPlainStart(Config& config) {
    config.general.autostart.clear();
    config.windowRules.clear();
    config.layerRules.clear();
    config.effects = {};
    // The user's own switch for solid panels: the shell gets it too (DesktopSettingsManager) and draws none of its
    // glass.
    config.appearance.reduceTransparency = true;
    Config::Animation& animation = config.animation;
    animation.enabled = false;
    for (std::string* effect :
         {&animation.windowsIn.effect, &animation.windowsOut.effect, &animation.windowsMove.effect,
          &animation.workspaces.effect, &animation.overview.effect, &animation.scratchpad.effect,
          &animation.border.effect, &animation.dimUnfocused.effect, &animation.layers.effect}) {
      effect->clear();
    }
  }

} // namespace andromeda
