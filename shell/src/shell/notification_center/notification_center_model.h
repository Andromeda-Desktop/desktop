#pragma once

#include "notification/notification_manager.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <set>
#include <string>
#include <vector>

// The notification center's groups: history newest first, one group per app or x-andromeda-group hint, in order of
// each group's newest notification (proto overlays.js renderNC).
namespace notification_center {

  struct Group {
    std::string key;
    std::string label;
    std::vector<const Notification*> items; // newest first
    bool open = false;                      // a group of one is always open and has no footer
  };

  // What a group shows: `cards` laid out cards, `peeks` back cards under a collapsed front card (content hidden).
  struct GroupView {
    std::size_t cards = 0;
    std::size_t peeks = 0;
    bool footer = false;
  };

  [[nodiscard]] std::string groupKeyOf(const Notification& n);
  [[nodiscard]] std::string groupLabelOf(const Notification& n);
  // "now", "N min", "N h", "N d" since the notification arrived; empty without a wall clock time.
  [[nodiscard]] std::string ageText(const Notification& n);

  // The day a heading names. A notification without a wall clock time counts as today's.
  enum class Day : std::uint8_t { Today, Yesterday, Earlier };
  [[nodiscard]] Day dayOf(const Notification& n, std::chrono::system_clock::time_point now);

  // Builds the groups without the `hidden` ids and drops open keys whose group no longer exists. The group holding `shownId` opens and stays
  // open, so that notification is always a laid-out card (0 = none).
  [[nodiscard]] std::vector<Group> buildGroups(
      const std::deque<NotificationHistoryEntry>& history, std::set<std::string>& openKeys, std::uint32_t shownId = 0,
      const std::set<std::uint32_t>& hidden = {}
  );
  // stackVisible = cards a collapsed stack shows, front included (tokens component.notification.stack_visible).
  [[nodiscard]] GroupView viewOf(const Group& group, std::size_t stackVisible);

} // namespace notification_center
