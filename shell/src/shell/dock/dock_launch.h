#pragma once

#include "compositors/wayland_toplevels.h"
#include "core/latest_request.h"
#include "system/desktop_entry_launch.h"

#include <algorithm>
#include <string>
#include <vector>

namespace shell::dock {

  // An observation belongs to one click, not the most recently launched app. Only the
  // latest gesture may still request focus on a compositor without exact identities.
  struct LaunchObservation {
    using Attempt = desktop_entry_launch::Attempt;
    enum class Result { Waiting, Focused, RaiseLegacy, Unfocused, Unconfirmed };

    std::shared_ptr<Attempt> attempt;
    std::string app;
    std::string idLower;
    std::string wmClassLower;
    std::string exactTarget; // Existing window selected by the user; never substitute a sibling.
    std::vector<std::uint64_t> previous;
    std::vector<std::string> missing; // IPC rejected these IDs before the matching Wayland closes arrived.
    std::uint32_t output = 0; // registry name, never a retained wl_output*
    std::uint32_t serial = 0;
    std::string workspace;
    std::optional<std::string> initialFocus;
    bool expectWindow = false;
    bool exact = false;

    [[nodiscard]] bool originCurrent(std::uint32_t currentSerial, const std::string& activeWorkspace,
                                     const std::optional<std::string>& focused) const {
      return serial != 0 && serial == currentSerial && workspace == activeWorkspace && initialFocus == focused;
    }

    [[nodiscard]] Result observe(
        const std::vector<ToplevelInfo>& windows, const std::optional<std::string>& focused,
        bool current, Attempt::Clock::time_point now
    ) const {
      const auto stage = attempt->stage.load();
      if (stage == Attempt::Stage::NotSent) return Result::Unconfirmed;
      bool mapped = false;
      if (stage != Attempt::Stage::Waiting) {
        for (const auto& window : windows) {
          if (!exactTarget.empty() && window.identifier != exactTarget) continue;
          if (exact && !window.exactIdentity) continue;
          if (std::ranges::contains(missing, window.identifier)) continue;
          const bool existing = std::ranges::contains(previous, window.order);
          if (window.exactIdentity && !window.identifier.empty() && focused == window.identifier
              && (!existing || focused != initialFocus)) {
            return Result::Focused;
          }
          if (existing || (window.handle == nullptr && window.identifier.empty())) continue;
          mapped = true;
          // Never override the native compositor's placement/focus policy with a late app-id match.
          if (!exact && !window.exactIdentity && current && now < attempt->deadline) return Result::RaiseLegacy;
        }
      }
      if (now < attempt->deadline) return Result::Waiting;
      return mapped ? Result::Unfocused : Result::Unconfirmed;
    }
  };

} // namespace shell::dock
