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
    // The helper writes this file when a folder is chosen; without it there is nothing to ask.
    std::error_code ec;
    if (!m_record.empty() && std::filesystem::exists(m_record, ec)) {
      refresh();
    }
  }

  void Folder::set(const std::filesystem::path& folder, const std::set<Part>& parts, Client::Done<bool> done) {
    m_client.folderSet(folder, parts, [this, folder, done = std::move(done)](Result<bool> outside) {
      if (outside.has_value() && *outside) {
        m_model.known(documents(folder));
      }
      resync();
      done(std::move(outside));
    });
  }

  void Folder::off(Client::Done<void> done) {
    m_client.folderOff([this, done = std::move(done)](Result<void> result) {
      if (result.has_value()) {
        apply({});
      }
      resync();
      done(std::move(result));
    });
  }

  void Folder::take(Client::Done<void> done) {
    m_client.folderTake([this, done = std::move(done)](Result<void> result) {
      resync();
      done(std::move(result));
    });
  }

  void Folder::keepMine(Client::Done<Wrote> done) {
    m_client.folderKeepMine([this, done = std::move(done)](Result<Wrote> wrote) {
      resync();
      done(std::move(wrote));
    });
  }

  void Folder::refresh() {
    m_client.folderStatus([this](Result<FolderStatus> status) {
      if (status.has_value()) {
        apply(std::move(*status));
      } else {
        kLog.warn("cannot read the folder status: {}", status.error().message);
      }
    });
  }

  void Folder::resync() {
    // A run asks for the status itself, and a second question would take its answer away.
    if (m_model.state() == FolderState::Off) {
      refresh();
      return;
    }
    handle(m_model.changed());
    if (m_model.state() == FolderState::Settling) {
      handle(m_model.due());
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
        // Another process holds the helper, so the change is still to be written.
        if (wrote.error().code == "busy" || wrote.error().code == "lock") {
          handle(m_model.changed());
        }
      }
      m_model.wrote(ticket, ownStamps());
      m_client.folderStatus([this, ticket](Result<FolderStatus> status) {
        if (!m_model.current(ticket)) {
          return;
        }
        if (status.has_value()) {
          apply(std::move(*status));
        } else {
          kLog.warn("cannot read the folder status: {}", status.error().message);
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
