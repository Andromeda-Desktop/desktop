#include "app/compositor_notices.h"

#include "cli/schema_msg.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "notification/notification_manager.h"
#include "protocols/xdg_dirs.h"
#include "system/crash_report.h"
#include "util/string_utils.h"

#include <chrono>
#include <filesystem>
#include <ranges>
#include <string_view>
#include <system_error>
#include <utility>

namespace {
  constexpr std::chrono::seconds kPlainStartNoticeDelay{3};

  // The compositor's file that a diagnostic ("<file>[:line[:column]]: <message>") names, else its config.toml.
  NoticeTarget configTarget(std::string_view diagnostic) {
    const std::filesystem::path dir = std::filesystem::path(xdg::configHome()) / "andromeda";
    for (const std::string_view name : {diagnostic.substr(0, diagnostic.find(':')), std::string_view("config.toml")}) {
      const std::filesystem::path file = dir / name;
      std::error_code ec;
      if (file.is_absolute() && std::filesystem::is_regular_file(file, ec)) {
        return NoticeTarget::File{file.string()};
      }
    }
    return NoticeTarget::Nothing{};
  }
} // namespace

CompositorNotices::CompositorNotices(NotificationManager& notifications, std::function<void()> reloadCompositor)
    : m_notifications(notifications), m_reloadCompositor(std::move(reloadCompositor)) {
  m_notifications.addCloseObserver([this](std::uint32_t id, CloseReason, const std::string&) {
    if (m_clipboard.has_value() && m_clipboard->notice == id) {
      answerClipboard(m_clipboard->serial, false);
    }
  });
}

void CompositorNotices::askClipboard(
    std::uint32_t serial, const std::string& app, std::function<void(bool allow)> answer
) {
  const std::uint32_t notice = m_notifications.addInternal(
      {.replacesId = m_clipboard.has_value() ? m_clipboard->notice : 0,
       .appName = i18n::tr("notifications.internal.clipboard"),
       .summary = app.empty() ? i18n::tr("notifications.internal.clipboard-blocked-unknown")
                              : i18n::tr("notifications.internal.clipboard-blocked", "app", app),
       .body = i18n::tr("notifications.internal.clipboard-blocked-body"),
       .target = NoticeTarget::Nothing{},
       .buttons = {{"allow", i18n::tr("notifications.internal.clipboard-blocked-allow"),
                    // Only a click brings a token: the program that asks must not allow itself over IPC.
                    [this, serial](std::uint32_t, const std::string& token) { answerClipboard(serial, !token.empty()); }}},
       .timeout = 0, // the compositor ends the wait
       .persistInHistory = true, // Do Not Disturb or a fullscreen window may hide it
       .icon = "andromeda-glyph:clipboard"}
  );
  m_clipboard = ClipboardQuestion{.serial = serial, .notice = notice, .answer = std::move(answer)};
}

void CompositorNotices::endClipboard(std::uint32_t serial) {
  if (m_clipboard.has_value() && m_clipboard->serial == serial) {
    const std::uint32_t notice = m_clipboard->notice;
    m_clipboard.reset();
    m_notifications.close(notice);
  }
}

void CompositorNotices::answerClipboard(std::uint32_t serial, bool allow) {
  if (m_clipboard.has_value() && m_clipboard->serial == serial) {
    const ClipboardQuestion question = std::move(*m_clipboard);
    m_clipboard.reset();
    if (allow) {
      m_notifications.removeHistoryEntry(question.notice); // it says that nothing was copied
    }
    question.answer(allow);
  }
}

void CompositorNotices::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::configDiagnostics, [this](const std::string& args) -> std::string {
    showProblems(args);
    return "ok\n";
  });
  // The compositor crashed twice in a minute and left effects, window rules and start commands out
  // (compositor/src/config/plain_start.h). Its config-reload action ends it.
  ipc.bind(noctalia::cli::msg::plainStart, [this](const std::string& args) -> std::string {
    showPlainStart(StringUtils::trim(args) == "on");
    return "ok\n";
  });
}

void CompositorNotices::showProblems(const std::string& list) {
  // Every reload and every shell bind resends the list; an unchanged one keeps the notice as it is.
  if (list == m_problems) {
    return;
  }
  m_problems = list;
  if (m_problemsNotice.has_value()) {
    m_notifications.close(*m_problemsNotice);
    m_problemsNotice.reset();
  }
  if (list.empty()) {
    return;
  }
  bool error = false;
  std::string body;
  std::string_view worst; // the first error, else the first warning
  for (const auto part : std::views::split(std::string_view(list), '\n')) {
    const std::string_view line(part.begin(), part.end());
    const auto space = line.find(' ');
    const std::string_view text = space == std::string_view::npos ? line : line.substr(space + 1);
    const bool isError = line.substr(0, space) == "error";
    if (worst.empty() || (isError && !error)) {
      worst = text;
    }
    error = error || isError;
    body += body.empty() ? "" : "\n";
    body += text;
  }
  m_problemsNotice = m_notifications.addInternal(
      {.appName = i18n::tr("notifications.internal.config"),
       .summary = i18n::tr(
           error ? "notifications.internal.config-errors-title" : "notifications.internal.config-warnings-title"
       ),
       .body = body,
       .target = configTarget(worst),
       .urgency = error ? Urgency::Critical : Urgency::Normal,
       .timeout = error ? 0 : kDefaultNotificationTimeout,
       .dndPolicy = error ? NotificationDndPolicy::ShowToast : NotificationDndPolicy::Respect,
       .icon = "andromeda-glyph:settings"}
  );
}

void CompositorNotices::showPlainStart(bool plain) {
  if (!plain) {
    m_plainStartTimer.stop();
    if (m_plainStartNotice.has_value()) {
      m_notifications.close(*m_plainStartNotice);
      m_plainStartNotice.reset();
    }
    return;
  }
  // It comes as the shell starts, and the notification island drops banners until its surface is up.
  m_plainStartTimer.start(kPlainStartNoticeDelay, [this] {
    m_plainStartNotice = m_notifications.addInternal(
        {.appName = i18n::tr("notifications.internal.desktop"),
         .summary = i18n::tr("notifications.internal.desktop-plain"),
         .body = i18n::tr("notifications.internal.desktop-plain-body"),
         .target = NoticeTarget::SettingsPage{"problems"},
         .buttons = {
             {"again", i18n::tr("notifications.internal.desktop-plain-again"),
              [this](std::uint32_t, const std::string&) { m_reloadCompositor(); }},
             {"report", i18n::tr("notifications.internal.desktop-report"),
              [](std::uint32_t, const std::string&) { crash_report::save(0); }},
         },
         .timeout = 0, // stays until dismissed: it is why the desktop looks different
         .persistInHistory = true}
    );
  });
}
