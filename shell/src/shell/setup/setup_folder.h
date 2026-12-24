#pragma once

#include "core/files/directory_watcher.h"
#include "core/files/file_watcher.h"
#include "core/timer_manager.h"
#include "shell/setup/setup_client.h"
#include "shell/setup/setup_folder_model.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

class NotificationManager;

namespace setup {

  // The one owner of the folder kept up to date: it watches what an export reads and has the helper write it again.
  class Folder {
  public:
    Folder(DirectoryWatcher& folders, FileWatcher& files, NotificationManager& notifications);
    ~Folder();
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    // Asks whether a folder is kept when one was ever chosen; from then on it is kept up to date by itself.
    void start();
    // A question that failed too often is asked again when the settings change.
    void settingsChanged();
    // The folder is in view: asks again where nothing else is about to.
    void shown();

    // What keeps the folder from being up to date, until the next success.
    struct Trouble {
      FolderProblem kind = FolderProblem::Other;
      Error error;
      bool operator==(const Trouble&) const = default;
    };
    [[nodiscard]] const std::optional<Trouble>& problem() const noexcept { return m_problem; }
    [[nodiscard]] static std::string problemText(const Trouble& trouble);
    // A folder is kept, or one was chosen and the helper cannot say.
    [[nodiscard]] bool kept() const;

    // As the helper last said; without a path, no folder is known to be kept.
    [[nodiscard]] const FolderStatus& status() const noexcept { return m_status; }
    // One listener: the page that shows the folder.
    void setChanged(std::function<void()> callback) { m_changed = std::move(callback); }

    // `done` answers as the helper does; status() follows with the changed callback.
    void set(const std::filesystem::path& folder, const std::set<Part>& parts, Client::Done<bool> done);
    void off(Client::Done<void> done);
    void take(Client::Done<void> done);
    void keepMine(Client::Done<Wrote> done);

  private:
    void refresh();
    // After a change of ours: the status is read again, by a run when the folder is kept.
    void resync();
    void run();
    // Keeps or drops the problem and tells of a new kind of it. `folder` is where it happened.
    void report(const std::optional<Error>& error, const std::optional<std::filesystem::path>& folder);
    [[nodiscard]] bool recordThere() const;
    void apply(FolderStatus status);
    void handle(FolderEffect effect);
    void watch(const WatchList& list);
    void unwatch();
    void announce();
    // setup.toml and setup.lock of `folder`.
    [[nodiscard]] static FileStamps documents(const std::filesystem::path& folder);
    // Every file a write writes itself.
    [[nodiscard]] FileStamps ownStamps() const;
    [[nodiscard]] bool own(const std::filesystem::path& file) const;

    DirectoryWatcher& m_dirWatcher;
    FileWatcher& m_fileWatcher;
    NotificationManager& m_notifications;
    std::filesystem::path m_record;
    Client m_client;
    FolderModel m_model;
    FolderStatus m_status;
    std::optional<Trouble> m_problem;
    std::function<void()> m_changed;
    Timer m_quiet;
    Timer m_longest;
    std::map<std::filesystem::path, FileWatcher::WatchId> m_files;
    std::map<std::filesystem::path, DirectoryWatcher::WatchId> m_folders;
    std::uint32_t m_notification = 0;
    std::uint32_t m_problemNotification = 0;
  };

} // namespace setup
