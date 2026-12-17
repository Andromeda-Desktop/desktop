#pragma once

#include "compositors/wayland_toplevels.h"
#include "core/latest_request.h"
#include "system/desktop_entry_launch.h"

#include <algorithm>
#include <string>
#include <vector>

namespace shell::dock {

  // An observation belongs to one click. App-id evidence can suppress a spurious
  // timeout notice, but must never grant focus or prove which launch made a window.
  struct LaunchObservation {
    using Attempt = desktop_entry_launch::Attempt;
    enum class Result { Waiting, Focused, Presented, Unfocused, Unconfirmed };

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
    bool localOnly = false;
    std::vector<std::string> partial;
    std::optional<Attempt::Stage> witnessed;

    // Empty joined candidates do not prove absence: either side may arrive first.
    // The caller supplies only app-matching IDs, *before* output filtering.
    void recordPartial(const std::vector<std::string>& ext, const std::vector<std::string>& ipc) {
      auto capture = [&](const auto& ids, const auto& other) {
        for (const auto& id : ids) {
          if (!std::ranges::contains(missing, id) && (id.empty() || !std::ranges::contains(other, id))) {
            partial.push_back(id);
          }
        }
      };
      capture(ext, ipc);
      capture(ipc, ext);
    }

    [[nodiscard]] bool canResolveJoin(const ToplevelInfo& window, bool current, Attempt::Clock::time_point now) const {
      return current && !attempt->retired && now < attempt->deadline && window.exactIdentity
          && !window.identifier.empty() && partial.size() == 1 && partial.front() == window.identifier;
    }

    [[nodiscard]] bool originCurrent(std::uint32_t currentSerial, const std::string& activeWorkspace,
                                     const std::optional<std::string>& focused) const {
      if (serial == 0 || serial != currentSerial || workspace != activeWorkspace || initialFocus != focused) {
        attempt->retired = true;
      }
      return !attempt->retired;
    }

    // Claims live for this update and are added to every surviving intent's exclusion
    // set below. One presentation cannot settle two overlapping dispatches.
    [[nodiscard]] Result observe(
        const std::vector<ToplevelInfo>& windows, const std::optional<std::string>& focused,
        std::vector<std::uint64_t>& claims, Attempt::Clock::time_point now
    ) {
      using Stage = Attempt::Stage;
      const auto stage = attempt->stage.load();
      const auto absent = now < attempt->deadline ? Result::Waiting : Result::Unconfirmed;
      if (stage == Stage::NotSent) return Result::Unconfirmed;
      if (stage == Stage::Focus) {
        for (const auto& w : windows) {
          if (w.exactIdentity && !exactTarget.empty() && w.identifier == exactTarget && focused == exactTarget)
            return Result::Focused;
        }
        return absent;
      }
      if (stage == Stage::Waiting || stage == Stage::Join || stage == Stage::Unconfirmed || !exact) return absent;

      const bool acknowledged = stage == Stage::BusAccepted || stage == Stage::ProcessAccepted;
      const auto source = stage == Stage::Bus || stage == Stage::BusAccepted ? Stage::Bus : Stage::Process;
      // A negative bus reply followed by Exec must not inherit evidence from the bus.
      if (witnessed != source) witnessed.reset();
      bool mapped = false;
      if (!witnessed) {
        for (const auto& w : windows) {
          if (!w.exactIdentity || w.identifier.empty() || std::ranges::contains(missing, w.identifier)
              || std::ranges::contains(previous, w.order) || std::ranges::contains(claims, w.order)) continue;
          mapped = true;
          if (focused != w.identifier || focused == initialFocus) continue;
          witnessed = source;
          claims.push_back(w.order);
          break;
        }
      }
      // Keep observing until the budget expires: the job can still fail after a PID
      // or an async systemd submission. Never label this heuristic an exact receipt.
      if (now < attempt->deadline) return Result::Waiting;
      if (!acknowledged) return Result::Unconfirmed;
      if (witnessed) return Result::Presented;
      return mapped ? Result::Unfocused : Result::Unconfirmed;
    }
  };

} // namespace shell::dock
