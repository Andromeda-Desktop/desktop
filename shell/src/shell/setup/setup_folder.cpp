#include "shell/setup/setup_folder.h"

#include "core/log.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "protocols/setup_layer.h"

#include <chrono>
#include <sys/stat.h>
#include <utility>

namespace setup {
  namespace {

    constexpr Logger kLog("setup");
    constexpr std::chrono::seconds kQuiet{2};
    constexpr std::chrono::seconds kLongestWait{30};
    constexpr std::chrono::seconds kRetryWait{30};

    // Another process holds the helper: nothing is wrong, and the change is still to be written.
    bool held(const Error& error) { return error.code == "busy" || error.code == "lock"; }

    // The status's own error when it is one that stops the writing; any other is a change to review.
    std::optional<Error> blocking(const FolderStatus& status) {
      if (!status.error.has_value() || !status.path.has_value()) {
        return std::nullopt;
      }
      std::error_code ec;
      const FolderProblem kind = folderProblem(*status.error, std::filesystem::is_directory(*status.path, ec));
      return kind == FolderProblem::Newer || kind == FolderProblem::Missing ? status.error : std::nullopt;
    }

    FileStamp stamp(const std::filesystem::path& file) {
      struct stat info{};
      if (::stat(file.c_str(), &info) != 0) {
        return {};
      }
      return {
          .there = true,
          .size = static_cast<std::uint64_t>(info.st_size),
          .modified = static_cast<std::int64_t>(info.st_mtim.tv_sec) * 1'000'000'000 + info.st_mtim.tv_nsec,
          .inode = static_cast<std::uint64_t>(info.st_ino),
      };
    }

    std::filesystem::path recordFile() {
      const std::filesystem::path current = setup_layer::file("shell").parent_path();
      return current.empty() ? std::filesystem::path{} : current.parent_path() / "folder.json";
    }

  } // namespace

  Folder::Folder(DirectoryWatcher& folders, FileWatcher& files, NotificationManager& notifications)
      : m_dirWatcher(folders), m_fileWatcher(files), m_notifications(notifications), m_record(recordFile()) {}

  Folder::~Folder() { unwatch(); }

  void Folder::start() {
    if (recordThere()) {
      handle(m_model.ask());
    }
  }

  void Folder::settingsChanged() { handle(m_model.settings()); }

  void Folder::shown() {
    const FolderState state = m_model.state();
    if ((state == FolderState::Off || state == FolderState::Parked) && recordThere()) {
      handle(m_model.ask());
    }
  }

  // The helper writes this file when a folder is chosen; without it there is nothing to ask.
  bool Folder::recordThere() const {
    std::error_code ec;
    return !m_record.empty() && std::filesystem::exists(m_record, ec);
  }

  bool Folder::kept() const { return m_status.path.has_value() || (m_problem.has_value() && recordThere()); }

  std::string Folder::problemText(const Trouble& trouble) {
    switch (trouble.kind) {
    case FolderProblem::Newer:
      return i18n::tr("settings.setup.folder.newer");
    case FolderProblem::Missing:
      return i18n::tr("settings.setup.folder.missing");
    case FolderProblem::NoSpace:
      return i18n::tr("settings.setup.folder.full");
    case FolderProblem::Other:
      break;
    }
    return i18n::tr("settings.setup.folder.failed", "message", trouble.error.message);
  }

  void Folder::set(const std::filesystem::path& folder, const std::set<Part>& parts, Client::Done<bool> done) {
    m_client.folderSet(folder, parts, [this, folder, done = std::move(done)](Result<bool> outside) {
      if (outside.has_value()) {
        if (*outside) {
          m_model.known(documents(folder));
        }
        // What was wrong with the folder before is over with the new choice.
        report(std::nullopt, folder);
      }
      resync();
      done(std::move(outside));
    });
  }

  void Folder::off(Client::Done<void> done) {
    m_client.folderOff([this, done = std::move(done)](Result<void> result) {
      if (result.has_value()) {
        report(std::nullopt, std::nullopt);
        apply({});
      }
      resync();
      done(std::move(result));
    });
  }

  void Folder::take(Client::Done<void> done) {
    m_client.folderTake([this, done = std::move(done)](Result<void> result) {
      if (!result.has_value() && !held(result.error())) {
        report(result.error(), m_status.path);
      }
      resync();
      done(std::move(result));
    });
  }

  void Folder::keepMine(Client::Done<Wrote> done) {
    m_client.folderKeepMine([this, done = std::move(done)](Result<Wrote> wrote) {
      if (!wrote.has_value() && !held(wrote.error())) {
        report(wrote.error(), m_status.path);
      }
      resync();
      done(std::move(wrote));
    });
  }

  void Folder::refresh() {
    m_client.folderStatus([this](Result<FolderStatus> status) {
      if (!status.has_value()) {
        kLog.warn("cannot read the folder status: {}", status.error().message);
        if (!held(status.error())) {
          report(status.error(), m_status.path);
        }
        handle(m_model.unanswered());
        return;
      }
      report(blocking(*status), status->path);
      apply(std::move(*status));
    });
  }

  void Folder::resync() {
    switch (m_model.state()) {
    case FolderState::Off:
    case FolderState::Asking:
    case FolderState::Retrying:
    case FolderState::Parked:
      handle(m_model.ask());
      return;
    case FolderState::Idle:
    case FolderState::Settling:
    case FolderState::Writing:
    case FolderState::WritingAgain:
      break;
    }
    // A run asks for the status itself, and a second question would take its answer away.
    handle(m_model.changed());
    if (m_model.state() == FolderState::Settling) {
      handle(m_model.due());
    }
  }

  void Folder::report(const std::optional<Error>& error, const std::optional<std::filesystem::path>& folder) {
    std::optional<Trouble> trouble;
    if (error.has_value()) {
      std::error_code ec;
      const bool there = !folder.has_value() || std::filesystem::is_directory(*folder, ec);
      trouble = Trouble{.kind = folderProblem(*error, there), .error = *error};
    }
    const bool differs = trouble != m_problem;
    m_problem = std::move(trouble);

    if (!m_problem.has_value()) {
      if (m_model.recovered()) {
        // Out of the history too: what it says is no longer so.
        (void)m_notifications.close(m_problemNotification);
        m_notifications.removeHistoryEntry(m_problemNotification);
        m_problemNotification = 0;
      }
    } else if (m_model.complain(m_problem->kind)) {
      NotificationRequest request;
      request.replacesId = m_problemNotification;
      request.appName = i18n::tr("settings.window.native-title");
      request.desktopEntry = "dev.andromeda.Settings";
      request.summary = i18n::tr("notifications.internal.setup-folder-failed");
      request.body = problemText(*m_problem);
      request.origin = NotificationOrigin::Internal;
      request.persistInHistory = true;
      request.actions = {"default", i18n::tr("notifications.internal.setup-folder-show")};
      request.settingsPage = "your-setup";
      m_problemNotification = m_notifications.addOrReplace(std::move(request));
    }
    if (differs && m_changed) {
      m_changed();
    }
  }

  void Folder::run() {
    const LatestRequest::Ticket ticket = m_model.ticket();
    m_client.folderWrite([this, ticket](Result<Wrote> wrote) {
      if (!m_model.current(ticket)) {
        return;
      }
      if (!wrote.has_value()) {
        kLog.warn("cannot write the folder: {}", wrote.error().message);
        if (held(wrote.error())) {
          handle(m_model.changed());
        }
      }
      m_model.wrote(ticket, ownStamps());
      m_client.folderStatus([this, ticket, wrote = std::move(wrote)](Result<FolderStatus> status) {
        if (!m_model.current(ticket)) {
          return;
        }
        if (!status.has_value()) {
          kLog.warn("cannot read the folder status: {}", status.error().message);
        }
        const std::optional<std::filesystem::path> folder = status.has_value() ? status->path : m_status.path;
        const std::optional<Error> stops = status.has_value() ? blocking(*status) : std::nullopt;
        if (stops.has_value()) {
          report(stops, folder);
        } else if (!wrote.has_value()) {
          if (!held(wrote.error())) {
            report(wrote.error(), folder);
          }
        } else if (!status.has_value()) {
          if (!held(status.error())) {
            report(status.error(), folder);
          }
        } else if (
            *wrote != Wrote::Outside
            || !m_problem.has_value()
            || m_problem->kind == FolderProblem::Newer
            || m_problem->kind == FolderProblem::Missing
        ) {
          // A write that leaves a changed folder alone proves nothing about an earlier failed one.
          report(std::nullopt, folder);
        }
        if (status.has_value()) {
          apply(std::move(*status));
        }
        handle(m_model.ended(ticket, ownStamps()));
      });
    });
  }

  void Folder::apply(FolderStatus status) {
    const bool differs = status != m_status;
    m_status = std::move(status);
    if (m_status.path.has_value()) {
      watch(m_status.watch);
      handle(m_model.watched(m_status.watch));
      handle(m_model.kept());
      announce();
    } else {
      handle(m_model.dropped());
    }
    if (differs && m_changed) {
      m_changed();
    }
  }

  void Folder::handle(FolderEffect effect) {
    const auto due = [this] { handle(m_model.due()); };
    switch (effect) {
    case FolderEffect::None:
      return;
    case FolderEffect::Ask:
      m_quiet.stop();
      refresh();
      return;
    case FolderEffect::Retry:
      m_quiet.start(kRetryWait, due);
      return;
    case FolderEffect::Wait:
      m_longest.start(kLongestWait, due);
      m_quiet.start(kQuiet, due);
      return;
    case FolderEffect::Postpone:
      m_quiet.start(kQuiet, due);
      return;
    case FolderEffect::Run:
      m_quiet.stop();
      m_longest.stop();
      run();
      return;
    case FolderEffect::Stop:
      m_quiet.stop();
      m_longest.stop();
      unwatch();
      return;
    }
  }

  void Folder::watch(const WatchList& list) {
    std::erase_if(m_files, [&](const auto& entry) {
      if (list.files.contains(entry.first)) {
        return false;
      }
      m_fileWatcher.unwatch(entry.second);
      return true;
    });
    std::erase_if(m_folders, [&](const auto& entry) {
      if (list.folders.contains(entry.first)) {
        return false;
      }
      m_dirWatcher.unwatch(entry.second);
      return true;
    });
    for (const std::filesystem::path& file : list.files) {
      if (m_files.contains(file)) {
        continue;
      }
      const FileWatcher::WatchId id = m_fileWatcher.watch(file, [this, file] {
        handle(own(file) ? m_model.ownChanged(ownStamps()) : m_model.changed());
      });
      if (id >= 0) {
        m_files.emplace(file, id);
      }
    }
    for (const std::filesystem::path& folder : list.folders) {
      if (m_folders.contains(folder)) {
        continue;
      }
      const DirectoryWatcher::WatchId id = m_dirWatcher.watch(
          folder,
          [this](DirectoryWatcher::Event, const std::string&, const std::string&) { handle(m_model.changed()); },
          DirectoryWatcher::Follow::Path
      );
      if (id >= 0) {
        m_folders.emplace(folder, id);
      }
    }
  }

  void Folder::unwatch() {
    for (const auto& [file, id] : m_files) {
      m_fileWatcher.unwatch(id);
    }
    for (const auto& [folder, id] : m_folders) {
      m_dirWatcher.unwatch(id);
    }
    m_files.clear();
    m_folders.clear();
  }

  void Folder::announce() {
    // A missing or newer folder is told of as that problem, not as a change.
    if (m_problem.has_value()
        && (m_problem->kind == FolderProblem::Missing || m_problem->kind == FolderProblem::Newer)) {
      return;
    }
    if (!m_model.announce(!m_status.outside.empty(), documents(*m_status.path))) {
      return;
    }
    NotificationRequest request;
    request.replacesId = m_notification;
    // Without the desktop entry the name is matched against installed apps.
    request.appName = i18n::tr("settings.window.native-title");
    request.desktopEntry = "dev.andromeda.Settings";
    request.summary = i18n::tr("notifications.internal.setup-folder-changed");
    request.body = i18n::tr("notifications.internal.setup-folder-changed-body");
    request.origin = NotificationOrigin::Internal;
    request.persistInHistory = true;
    request.actions = {"default", i18n::tr("notifications.internal.setup-folder-review")};
    request.settingsPage = "your-setup";
    m_notification = m_notifications.addOrReplace(std::move(request));
  }

  FileStamps Folder::documents(const std::filesystem::path& folder) {
    return {stamp(folder / "setup.toml"), stamp(folder / "setup.lock")};
  }

  FileStamps Folder::ownStamps() const {
    FileStamps stamps = m_status.path.has_value() ? documents(*m_status.path) : FileStamps{};
    stamps.push_back(stamp(m_record));
    return stamps;
  }

  bool Folder::own(const std::filesystem::path& file) const {
    if (file == m_record) {
      return true;
    }
    return m_status.path.has_value()
        && (file == *m_status.path / "setup.toml" || file == *m_status.path / "setup.lock");
  }

} // namespace setup
