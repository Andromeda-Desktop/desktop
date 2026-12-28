#pragma once

#include "core/timer_manager.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

class IpcService;
class NotificationManager;

// The notices for what the compositor reports about itself: the problems in its configuration, and a plain start.
class CompositorNotices {
public:
  CompositorNotices(NotificationManager& notifications, std::function<void()> reloadCompositor);

  // `andromeda-shell msg config-diagnostics` and `plain-start`; the compositor sends both to every shell that binds.
  void registerIpc(IpcService& ipc);

private:
  // One notice for the current problems: each list replaces it, an empty one clears it.
  void showProblems(const std::string& list);
  void showPlainStart(bool plain);

  NotificationManager& m_notifications;
  std::function<void()> m_reloadCompositor;
  std::string m_problems; // the list the notice shows
  std::optional<std::uint32_t> m_problemsNotice;
  std::optional<std::uint32_t> m_plainStartNotice;
  Timer m_plainStartTimer;
};
