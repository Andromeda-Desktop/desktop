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

  // A program in the background tried to copy: a notice asks whether this one copy may go through. `app` is its name for
  // the user, empty when unknown. A newer question replaces the notice; closing it answers no.
  void askClipboard(std::uint32_t serial, const std::string& app, std::function<void(bool allow)> answer);
  // The compositor stopped waiting for the answer.
  void endClipboard(std::uint32_t serial);

private:
  struct ClipboardQuestion {
    std::uint32_t serial = 0;
    std::uint32_t notice = 0;
    std::function<void(bool allow)> answer;
  };
  void answerClipboard(std::uint32_t serial, bool allow);

  // One notice for the current problems: each list replaces it, an empty one clears it.
  void showProblems(const std::string& list);
  void showPlainStart(bool plain);

  NotificationManager& m_notifications;
  std::function<void()> m_reloadCompositor;
  std::string m_problems; // the list the notice shows
  std::optional<std::uint32_t> m_problemsNotice;
  std::optional<std::uint32_t> m_plainStartNotice;
  Timer m_plainStartTimer;
  std::optional<ClipboardQuestion> m_clipboard;
};
