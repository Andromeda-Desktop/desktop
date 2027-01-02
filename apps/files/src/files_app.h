#pragma once

#include "app/desk_app.h"
#include "core/files/directory_watcher.h"
#include "core/files/volumes.h"
#include "core/timer_manager.h"
#include "render/core/thumbnail_service.h"
#include "files/file_ops_client.h"
#include "folder_sizes.h"
#include "app_chooser_portal.h"
#include "app_chooser_sheet.h"
#include "file_manager1.h"
#include "open_folders.h"
#include "files_settings.h"
#include "job_history.h"
#include "photo_copy.h"
#include "system/index_search.h"
#include "share/link_share.h"
#include "picker_portal.h"
#include "portal_sheets.h"
#include "starred.h"
#include "vaults.h"
#include "android_places.h"
#include "drives.h"
#include "system/icon_resolver.h"
#include "email_portal.h"
#include "print_portal.h"
#include "print_sheet.h"
#include "system_portals.h"
#include "tags.h"
#include "unattended_jobs.h"
#include "dbus/picture_text/picture_text_client.h"
#include "dbus/picture_text/picture_text_settings.h"

#include <chrono>
#include <filesystem>
#include <gio/gio.h>
#include <gio/gunixmounts.h>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class AppNotifier;
class FilesWindow;
class SettingsWindow;

// andromeda-files: one process per user (DeskApp single instance); every window shares the folder models, the
// watcher and the FileOps1 client. A launch with folders opens one window per folder.
class FilesApp final : public DeskApp {
public:
  static constexpr const char* kAppId = "dev.andromeda.Files";
  static constexpr const char* kPickerAppId = "dev.andromeda.Files.Picker";
  struct Clipboard {
    std::vector<std::filesystem::path> paths;
    bool cut = false;
  };

  // picker: `andromeda-files --picker`, the FileChooser portal service (app id dev.andromeda.Files.Picker).
  explicit FilesApp(bool picker);
  ~FilesApp() override;

  [[nodiscard]] DirectoryWatcher& watcher() noexcept { return m_watcher; }
  // Null without a session bus (operations are off then).
  [[nodiscard]] FileOpsClient* fileOps() noexcept { return m_fileOps.get(); }
  [[nodiscard]] Clipboard& clipboard() noexcept { return m_clipboard; }
  [[nodiscard]] ThumbnailService& thumbnails() noexcept { return m_thumbnails; }
  // One undo history for the app (D10): the undoable jobs of every window.
  [[nodiscard]] JobHistory& history() noexcept { return m_history; }

  // The user's choices (Files Settings, files.toml); loaded before any window.
  [[nodiscard]] const FilesSettings& settings() const noexcept { return m_settings->settings(); }
  void changeSettings(const std::function<void(FilesSettings&)>& edit); // written, and applied to every window
  void openSettings(const std::string& activationToken);
  // The key was a command's default until the user gave the command another one: no window handles it any more.
  [[nodiscard]] bool keyFreed(std::uint32_t sym, std::uint32_t modifiers) const;

  FilesWindow& openWindow(const std::filesystem::path& location);
  [[nodiscard]] FolderSizes& folderSizes() noexcept { return m_folderSizes; }
  // The order and widths of the list's columns, the same in every window; saved.
  [[nodiscard]] ListColumnLayout listLayout();
  void setListLayout(const ListColumnLayout& layout);
  // The FilesWindow of the active AppWindow, or null.
  [[nodiscard]] FilesWindow* activeFilesWindow() const;
  // Import Photos ended: those of `files` that are in `dest` now are not offered again.
  void rememberImport(std::vector<std::filesystem::path> files, std::filesystem::path dest);
  [[nodiscard]] bool adoptLateDropJob(const std::string& path);
  void refreshPlaces(); // sidebar drives and Trash count in every window
  // What the sidebar, This PC and Format need from the file systems. Workers read it, as a mount may not answer; it is
  // kept for every window, and a change reaches them through FilesWindow::placeFactsChanged.
  void readPlaceFacts();
  [[nodiscard]] const std::vector<Volume>& volumes() const noexcept { return m_volumes; }
  [[nodiscard]] const std::vector<AndroidPlace>& androidPlaces() const noexcept { return m_androidPlaces; }
  void readAndroidPlaces();
  [[nodiscard]] bool pinGone(const std::filesystem::path& pin) const { return m_gonePins.contains(pin); }
  // The folders of every tab of every Files window, the one used last first; in the picker, what Files told.
  [[nodiscard]] std::vector<std::filesystem::path> openFolders() const;
  void folderUsed(const std::filesystem::path& folder); // it is in front of the user now
  void foldersChanged();                                // a window or tab opened, closed or went to another folder
  // A Save picker chose tags: set them once the asking app has written the file (polled up to kTagWaitTime).
  void tagWhenWritten(const std::filesystem::path& file, std::vector<std::string> tags);
  // An eject still writes to the drive: the active window says so until `unmounted`.
  void ejecting(const std::filesystem::path& mount);
  // An eject finished: the active window shows an error, or with `unplug` that the drive can come out; on success every
  // window leaves the drive.
  void unmounted(const std::filesystem::path& mount, const std::string& error, bool unplug);
  [[nodiscard]] TagIndex& tags() { return *m_tags; }
  [[nodiscard]] Starred& starred() noexcept { return m_starred; }
  [[nodiscard]] Starred& pins() noexcept { return m_pins; } // folders added to the sidebar
  [[nodiscard]] Vaults& vaults() noexcept { return m_vaults; }
  [[nodiscard]] Drives* drives() noexcept { return m_drives.get(); } // null until shortly after the first window
  [[nodiscard]] PhotoImport& imports() noexcept { return m_imports; }
  // Search in Home: every window pane gets the answer (FILES-UI-SPEC §15).
  [[nodiscard]] IndexSearch& index() noexcept { return m_index; }
  // The light, color and look that Paste Edit puts on other photos: of the photo saved or copied last, while the app runs.
  struct CopiedEdit {
    std::filesystem::path photo;
    photo_edit::Grade grade;
  };
  [[nodiscard]] const std::optional<CopiedEdit>& copiedEdit() const noexcept { return m_copiedEdit; }
  void setCopiedEdit(CopiedEdit edit);
  // How photos go out of Share.
  [[nodiscard]] photo_copy::Want sendAs();
  void setSendAs(photo_copy::Want want);
  [[nodiscard]] LinkShare* linkShare() noexcept { return m_linkShare.get(); } // null without a session bus
  // The reader of text in pictures and its settings, made on first use; null without a session bus.
  [[nodiscard]] picture_text::Client* pictureText();
  [[nodiscard]] picture_text::Settings pictureTextSettings() const;
  [[nodiscard]] bool pickerQuitting() const { return quitting(); }
  bool pickerAnswered(std::uint64_t id, const PickerPortal::Answer& answer);
  // An Open picker window of this app (not the portal): done gets the chosen files, empty when cancelled.
  void pickFiles(std::string title, std::string acceptLabel,
                 std::function<void(std::vector<std::filesystem::path>)> done, bool directory = false,
                 std::filesystem::path start = {}); // start: the folder it opens at; empty = the usual one
  // A pane's typed search below `folder` (empty = This PC); it replaces that pane's one before.
  void search(const void* pane, const std::filesystem::path& folder, const std::string& text, std::string_view kind);
  void showFromFileManager(FileManager1::Show show, const std::vector<std::string>& uris, const std::string& startupId);

protected:
  void exportObjects(SessionBus& bus) override;
  void startup() override;
  void activate(const std::string& activationToken) override;
  void open(const std::vector<std::string>& uris, const std::string& activationToken) override;
  void action(const std::string& name, const std::vector<std::string>& parameter, const std::string& activationToken) override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;
  void gpuLost() override;
  [[nodiscard]] bool quitWithLastWindow() const override { return !m_picker; }
  [[nodiscard]] bool hideWhenClosed() const override { return true; }

private:
  void addCommands();
  void applySettings();
  void applyKeys();
  void openSettingsFile();
  void onJobChanged(const FileOpsClient::Job& job);
  // To an open window, else they go on without one. False in the picker service, where no Files window opens.
  bool handOverJobs(const std::set<std::string>& jobs);
  void openPicker(std::uint64_t id, const PickerPortal::Request& request);
  void closePicker(std::uint64_t id);
  void openChooser(std::uint64_t id, const AppChooserPortal::ChooseRequest& request);
  void openAccess(std::uint64_t id, const AppChooserPortal::AccessRequest& request);
  // Says which of `paths` are folders, then: a path can be on a mount that does not answer, so a worker looks.
  void askFolders(std::vector<std::filesystem::path> paths, std::function<void(const std::vector<bool>&)> then);
  // One read of each at a time; `again` asks for one more after it.
  struct FactRead {
    bool busy = false;
    bool again = false;
  };
  void readVolumes();
  void readPins();
  void placeFactsChanged();
  void openPortalSheet(std::uint64_t id, const SystemPortals::Request& request);
  void openPrint(std::uint64_t id, const PrintPortal::PrintRequest& request);
  void openPrintSavePicker(AppWindow& parent, std::string currentName);
  void dialogAction(const std::string& name, const std::vector<std::string>& parameter);
  void tagAction(FilesWindow& window, const std::string& name, const std::vector<std::string>& parameter);
  // After a dialog the picker stays a while, so the next one opens at once.
  static constexpr std::chrono::seconds kIdleAfterDialog{120};
  void scheduleIdleQuit(std::chrono::seconds wait);

  DirectoryWatcher m_watcher;
  std::optional<FilesSettingsFile> m_settings; // set in startup(); its watch needs m_watcher
  Signal<>::ScopedConnection m_settingsChanged;
  Signal<const FilesSettings&>::ScopedConnection m_settingsEdited;
  std::set<std::string> m_keyed;      // commands whose shortcut the settings changed
  std::vector<KeyChord> m_freedKeys;  // the default keys those commands gave up
  AppWindow* m_settingsAppWindow = nullptr;
  std::unique_ptr<SettingsWindow> m_settingsWindow;
  ThumbnailService m_thumbnails;
  std::unique_ptr<FileOpsClient> m_fileOps;
  std::unique_ptr<AppNotifier> m_notifier;
  Clipboard m_clipboard;
  JobHistory m_history;
  // Before the windows, whose jobs use them.
  std::unique_ptr<picture_text::Client> m_textClient;
  std::unique_ptr<picture_text::SettingsFollower> m_textSettings;
  std::map<AppWindow*, std::unique_ptr<FilesWindow>> m_windows;
  std::filesystem::path m_nextLocation;
  bool m_picker = false;
  // The next window is a Photos window (action gallery): its own app id, title and saved size.
  bool m_nextPhotos = false;
  std::unique_ptr<PickerPortal> m_portal;
  std::unique_ptr<AppChooserPortal> m_chooserPortal;
  std::unique_ptr<SystemPortals> m_systemPortals;
  std::unique_ptr<EmailPortal> m_emailPortal;
  std::unique_ptr<PrintPortal> m_printPortal;
  IndexSearch m_index;
  FolderSizes m_folderSizes;
  // By pane; each lives as long as its search is the pane's newest: a walk for an older one stops.
  std::map<const void*, std::shared_ptr<bool>> m_searchWalks;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  std::unique_ptr<FileManager1> m_fileManager;
  open_folders::Recency m_folderUse;
  std::unique_ptr<open_folders::Service> m_openFolders;       // not in the picker
  std::unique_ptr<open_folders::Client> m_openFoldersOfFiles; // only in the picker
  std::unique_ptr<LinkShare> m_linkShare;
  std::optional<CopiedEdit> m_copiedEdit;
  // pickFiles requests by id; ids start high so they never meet a portal request id.
  std::map<std::uint64_t, std::function<void(std::vector<std::filesystem::path>)>> m_localPicks;
  std::map<std::uint64_t, std::function<void(std::optional<pdfSave::Target>)>> m_localSavePicks;
  std::uint64_t m_nextLocalPick = std::uint64_t{1} << 62;
  struct Dialog { // an Open With or Access window and its portal request
    std::uint64_t id = 0;
    std::unique_ptr<AppChooserSheet> chooser;
    std::unique_ptr<AccessSheet> access;
    std::unique_ptr<PortalSheet> portal;
    std::unique_ptr<PrintSheet> print;
    std::optional<std::uint64_t> savePicker;
    bool savingPdf = false;
    std::filesystem::path retrySave;
    bool answered = false;
  };
  void closePrintSavePicker(Dialog& dialog);
  std::map<AppWindow*, Dialog> m_dialogs;
  Timer m_idleQuit;
  struct PendingTags {
    std::filesystem::path file;
    std::vector<std::string> tags;
    std::chrono::steady_clock::time_point deadline;
    // The file before the app wrote it (Replace): tags wait for a new inode or mtime, never the old file.
    bool existed = false;
    std::uint64_t inode = 0;
    std::int64_t mtimeNs = 0;
  };
  std::vector<PendingTags> m_pendingTags;
  Timer m_tagPoll;
  static constexpr auto kTagWaitTime = std::chrono::minutes(2);
  std::shared_ptr<TagIndex> m_tags; // shared_from_this: the walk outlives a closed window
  Starred m_starred;
  Starred m_pins{"pins.json"};
  std::vector<Volume> m_volumes;
  std::set<std::filesystem::path> m_gonePins; // a pin counts as there until a worker says otherwise
  FactRead m_volumeRead;
  FactRead m_pinRead;
  FactRead m_androidRead;
  std::vector<AndroidPlace> m_androidPlaces;
  IconResolver m_appIcons;
  Vaults m_vaults;
  PhotoImport m_imports;
  std::unique_ptr<Drives> m_drives;
  Timer m_drivesStart;
  GUnixMountMonitor* m_mounts = nullptr; // mounts-changed refreshes the sidebar drives
  std::set<std::string> m_movesApplied; // jobs whose moves the starred and pinned paths already followed
  std::map<std::string, Lease> m_jobLeases; // a running job keeps a hidden Files alive until it ends
  UnattendedJobs m_unattended;
};
