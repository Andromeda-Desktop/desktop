#include "core/deferred_call.h"
#include "core/process/process.h"
#include "shell/settings/settings_content_problems.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_window.h"

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace {
  constexpr std::string_view kReportsMark = "-- andromeda reports --";
}

void SettingsWindow::loadCrashRecords() {
  if (!m_crashRecords.has_value() && !m_crashRecordsLoading) {
    m_crashRecordsLoading = true;
    const bool started = process::runAsync(
        // systemd-coredump's "process dumped core" messages, then the desktop's own reports.
        process::shellArgv(
            "journalctl --no-pager -o json "
            "--output-fields=COREDUMP_EXE,COREDUMP_PID,COREDUMP_TIMESTAMP,COREDUMP_USER_UNIT "
            "MESSAGE_ID=fc2e22bc6ee647b6b90729ab34a250b1 --since=-30d; "
            "printf '\\n%s\\n' \"$1\"; andromeda debug crashes --json --since 30d",
            {std::string(kReportsMark)}
        ),
        process::RunCallbacks{
            .onExit =
                [this, alive = std::weak_ptr<void>(m_aliveGuard)](process::RunResult result) {
                  // Runs on the process worker thread: parse here, apply on the main loop.
                  const std::size_t mark = result.out.find(kReportsMark);
                  const std::string_view out = result.out;
                  auto records = settings::parseCrashRecords(out.substr(0, mark));
                  if (mark != std::string::npos) {
                    settings::addReportRecords(records, out.substr(mark + kReportsMark.size()));
                  }
                  const bool available = result.exitCode == 0;
                  DeferredCall::callLater([this, alive, available, records = std::move(records)]() mutable {
                    if (alive.expired()) {
                      return;
                    }
                    m_crashRecordsLoading = false;
                    m_crashRecordsAvailable = available;
                    m_crashRecords = std::move(records);
                    if (isOpen()) {
                      requestContentRebuild();
                    }
                  });
                },
        },
        process::RunOptions{.timeout = std::chrono::seconds(10)}
    );
    if (!started) {
      m_crashRecordsLoading = false;
      m_crashRecordsAvailable = false;
      m_crashRecords.emplace();
    }
  }
}

void SettingsWindow::addProblemsContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "problems" || !m_detail.empty()) {
    return;
  }
  loadCrashRecords();
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsProblems(
      *m_contentContainer,
      {
          .scale = scale,
          .records = m_crashRecords.has_value() ? &*m_crashRecords : nullptr,
          .available = m_crashRecordsAvailable,
          .rows = shownRows(),
          .factory = &factory,
      }
  );
}
