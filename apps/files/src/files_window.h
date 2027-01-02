#pragma once

#include "platform/drop_target.h"

#include "app/app_window.h"
#include "app/consent_pause.h"
#include "core/latest_request.h"
#include "vault_sheet.h"

#include "core/files/file_model.h"
#include "files/file_ops_client.h"
#include "picker_portal.h"
#include "trash.h"
#include "archive_listing.h"
#include "batch_rename_sheet.h"
#include "compress_sheet.h"
#include "copy_text_job.h"
#include "drives.h"
#include "folder_compare.h"
#include "extract_sheet.h"
#include "admin_view.h"
#include "get_info_sheet.h"
#include "job_history.h"
#include "job_pill.h"
#include "share/link_share.h"
#include "git_status.h"
#include "service_menus.h"
#include "system/launch_context.h"
#include "phone_page.h"
#include "photo_copy.h"
#include "photo_save.h"
#include "storage_page.h"
#include "app/window_toast.h"
#include "ui/files/file_browser.h"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/timer_manager.h"

class AppChooserSheet;
namespace preview {
  class ImageDecoder;
}
class Node;
class QuickLookClient;
class Renderer;
class FilesApp;
struct FilesSettings;
struct KeyboardEvent;

// One Files window: a FileBrowser (location, history, views, selection) plus what Files adds around it: the Trash
// listing, jobs with conflicts and undo, the toast, and picker mode.
class FilesWindow {
public:
  enum class Mode { Files, Photos, Picker };

  FilesWindow(FilesApp& app, AppWindow& window, std::filesystem::path location, Mode mode);
  ~FilesWindow();

  FilesWindow(const FilesWindow&) = delete;
  FilesWindow& operator=(const FilesWindow&) = delete;

  void go(const std::filesystem::path& location);
  void goTrash();
  void goThisPc();
  void refreshPlaces() {
    if (isPicker()) {
      syncPickerDirectory(true);
    }
    buildPlaces();
    loadTrash();
    checkFormatDrive();
  }
  [[nodiscard]] std::vector<std::filesystem::path> folders() const; // of every tab of both panes, the shown one first
  void openFoldersChanged() { buildPlaces(); }
  void placeFactsChanged(); // the drives or the gone pins that FilesApp keeps
  void searchAnswered(const std::filesystem::path& folder, const std::string& text,
                      const std::vector<std::shared_ptr<const FileInfo>>& rows);
  void tagsChanged();
  void goTag(const std::string& tag);
  void openTagManager(); // the Tags sheet (mockup §17)
  [[nodiscard]] class TagManagerSheet* tagManager() const;
  void eject(const std::filesystem::path& mount);
  void ejecting(const std::filesystem::path& mount); // still writing: a toast that stays until `unmounted`
  // After an eject or unmount: success leaves the drive and refreshes the sidebar. With `tell`, a toast shows an error,
  // or with `unplug` that the drive can come out.
  void unmounted(const std::filesystem::path& mount, const std::string& error, bool unplug, bool tell);
  void goRecents();
  void goNetwork();
  void newTab();
  bool closeTab(); // false with one tab left: the caller closes the window
  void stepTab(int delta);
  [[nodiscard]] std::size_t tabCount() const;
  void reopenTab();
  void findCommand();   // Ctrl+Shift+P
  void showShortcuts(); // F1
  [[nodiscard]] bool canReopenTab() const;
  void openConnect(const std::string& address); // Connect to Server sheet; "" = empty address
  void openWith(); // Open With sheet for the selected files (one content type)
  void toggleDetails(); // the details pane at the right edge (Alt+P)
  void applySettings(const FilesSettings& before); // another process or a hand edit changed files.toml
  void goStarred();
  void reopenPlace(const std::string& place); // a listing id saved by rememberPlace
  void fallBackTo(const std::filesystem::path& dir); // for the folder the window opens on, should it be gone
  void toggleStar(); // Ctrl+D on the selection
  [[nodiscard]] bool selectionStarred() const;
  void openTerminalHere(); // the selected folder, else the current one
  void openAsAdmin();      // the selected folder, else the current one, listed and changed through the root helper
  void toggleTerminal(); // F4: the terminal pane under the view (mockup §16)
  void slideTerminal(float target);
  void selectByPattern(); // Ctrl+S sheet (mockup §16)
  // Smart folders (mockup §16): saved searches as sidebar places, run again on each visit.
  void newSmartFolder(bool fromSearch); // fromSearch: the current search fills the criteria (Save Search)
  void editSmartFolder();
  void removeSmartFolder();
  void goSmart(const std::string& name);
  // Photos (dev.andromeda.Photos.desktop): every photo and video under Pictures, subfolders included, the one
  // taken last first, in the Gallery view.
  void showPhotos();
  [[nodiscard]] bool inPhotos() const;
  [[nodiscard]] bool inSmartFolder() const;
  [[nodiscard]] bool canSaveSearch() const;
  [[nodiscard]] class SmartFolderSheet* smartSheet() const;
  [[nodiscard]] BatchRenameSheet* batchRenameSheet() const;
  [[nodiscard]] CompressSheet* compressSheet() const;
  [[nodiscard]] ExtractSheet* extractSheet() const;
  // Folder compare in split view (mockup §16): marks on both panes; Sync copies the active side's only-here and newer
  // items to the other pane through one copy job (conflicts ask as usual).
  void toggleCompare();
  void toggleSplitView() { toggleSplit(); } // F3
  void applyListLayout(const ListColumnLayout& layout);
  void openScripts();
  void reloadGit();
  void folderSizesChanged();
  void toggleSidebar();                     // F9
  void applySettings();                     // the app's settings changed
  void newViewChanged();                    // the view of folders without their own changed
  void activatePane(std::size_t index) {
    if (m_panes[1] != nullptr && index < m_panes.size()) {
      setActivePane(index);
    }
  }
  void syncCompare();
  // Copies (or moves) the active pane's selection into the other pane's folder (F5, F6 in split view).
  void sendToOtherPane(bool move);
  [[nodiscard]] bool canCompare() const noexcept { return m_panes[1] != nullptr; }
  [[nodiscard]] bool comparing() const noexcept { return m_compareOn; }
  [[nodiscard]] class SelectPatternSheet* patternSheet() const;
  [[nodiscard]] bool terminalFocused() const;
  [[nodiscard]] class TerminalPane* terminal() const { return m_terminal.get(); }
  // The pane shows (F4), not only kept with its session while hidden.
  [[nodiscard]] bool terminalShown() const { return m_terminalOpen && m_terminal != nullptr; }
  void copyLocation(); // the selected paths, else the folder, as text on the clipboard
  void showItemMenu(std::size_t index, float sceneX, float sceneY,
                    AppWindow::ContextMenuOrigin origin = AppWindow::ContextMenuOrigin::Pointer); // right click on an item (mockup §4)
  // A menu row id: share.device:<id>, share.email, open.app:<desktop id>, or a command id.
  void runMenuCommand(const std::string& command, const std::vector<std::filesystem::path>& paths);
  void addScriptRows(ContextMenuControlEntry& actions, std::vector<std::string>& ids);
  void runScript(std::size_t index, const std::vector<std::filesystem::path>& paths);
  void syncGit();
  void showGit(FileBrowser& pane, const git_status::Status* status);
  [[nodiscard]] struct ContextMenuControlEntry shareEntry(std::vector<std::string>& ids);
  [[nodiscard]] struct ContextMenuControlEntry openWithEntry(const std::vector<std::filesystem::path>& paths,
                                                             std::vector<std::string>& ids);
  void showBackgroundMenu(float sceneX, float sceneY);              // right click on empty view space
  // The "Open In" submenu of a folder (item, sidebar row, path part); the entry ids are firstId + OpenIn.
  enum class OpenIn : std::int32_t { NewTab, OtherPane, NewWindow, Terminal, Administrator };
  static constexpr std::size_t kOpenInCount = 5;
  [[nodiscard]] static ContextMenuControlEntry openInEntry(std::int32_t firstId);
  void openIn(const std::filesystem::path& dir, OpenIn where);
  void openAsAdmin(const std::filesystem::path& dir);
  void showPlaceMenu(const FileBrowser::Place& place, float sceneX, float sceneY); // right click on a sidebar row
  [[nodiscard]] static std::string hideableRow(const FileBrowser::Place& place);
  void hidePlace(const FileBrowser::Place& place); // off the sidebar, with an Undo
  void copyPaths(const std::vector<std::filesystem::path>& paths);
  void showOperationError(const std::string& reason, std::function<void()> retry);
  [[nodiscard]] bool detailsOpen() const noexcept { return m_detailsOpen; }
  // The pane is on screen: by itself for a selection while the files keep enough room (and the preference is on), else
  // only when it was asked for.
  [[nodiscard]] bool detailsShown() const noexcept {
    return canShowDetails() && (m_detailsAsked || (m_detailsAuto && m_detailsOpen && m_detailsPicked));
  }
  [[nodiscard]] bool canShowDetails() const noexcept {
    return !m_photos && (!m_picker || m_picker->request.kind == PickerPortal::Request::Kind::Open);
  }
  [[nodiscard]] bool canOpenWith() const;
  [[nodiscard]] AppChooserSheet* openWithSheet() const noexcept { return m_openWith.get(); }
  void launchWith(const std::string& id, const std::vector<std::filesystem::path>& paths);
  void openPathField(const std::string& initial); // Go to Folder; "" starts at the current folder
  void openArchive(const std::filesystem::path& archive);
  void showArchive(const std::filesystem::path& inner);
  void extractHere(const std::filesystem::path& archive);
  void openExtractSheet(const std::filesystem::path& archive, ExtractSheet::State state);
  void startExtract(const std::filesystem::path& archive, ExtractSheet::Request request);
  void back();
  void forward();
  void up();
  [[nodiscard]] bool canBack() const noexcept;
  [[nodiscard]] bool canForward() const noexcept;
  [[nodiscard]] bool inTrash() const noexcept;
  void rememberPlace();
  void restoreTabs(const nlohmann::json& saved); // the tabs rememberPlace saved, and the split view
  static void restoreTabs(FileBrowser& pane, const nlohmann::json& saved);
  // A real folder, not a listing (Trash, Recents, Search, Tag, Starred, archive): paste and new items land in it.
  [[nodiscard]] bool inFolder() const;
  // A real folder or an administrator listing: new items and pastes can land here.
  [[nodiscard]] bool canAddHere() const;
  // An administrator folder shows: changes go to the root helper, and nothing moves out of it (only copies).
  [[nodiscard]] bool inAdmin() const { return adminHere() != nullptr; }
  [[nodiscard]] const std::filesystem::path& location() const noexcept;
  [[nodiscard]] float scale() const noexcept;
  [[nodiscard]] FileBrowser& browser() noexcept { return *m_browser; }

  void openSelection();
  [[nodiscard]] app_launch::NativeOpen nativePlayerOpen();

  void copySelection(bool cut);
  void paste();
  // Into `folder`, the one shown when the user asked; `admin`: through the administrator view, while that still shows.
  void pasteInternal(const std::filesystem::path& folder, bool admin);
  void trashSelection();
  void restoreSelection();
  void undo();
  [[nodiscard]] bool canUndo() const noexcept;
  void redo();
  [[nodiscard]] bool canRedo() const noexcept;
  void newFolder();
  [[nodiscard]] bool canCreatePickerFolder() const;
  // One item: the inline field; 2 or more: the Batch Rename sheet.
  void renameSelection();
  void focusSearch();
  void compressSelection();
  void copiedEditChanged(); // the bar of the library shows it
  [[nodiscard]] bool canCopyEdit() const; // one photo that was edited here
  void copyEdit();
  [[nodiscard]] bool canPasteEdit() const;
  void pasteEdit(); // on every picked photo
  [[nodiscard]] bool canCopyText() const; // the selection is pictures
  void copyText();                        // the text in them to the clipboard
  void makeLink(); // symlinks to the selection, next to it
  void getInfo(std::vector<std::filesystem::path> paths = {}); // empty = the selection, else the folder
  void showStorage();
  [[nodiscard]] bool storageShown() const;
  void emptyTrash();    // no question: the caller confirmed
  void askEmptyTrash(); // the confirm sheet, then emptyTrash()
  // New › Document templates (~/Templates) and making a file from one, then renaming it.
  [[nodiscard]] static std::vector<std::filesystem::path> templates();
  void newFromTemplate(const std::filesystem::path& file);
  void newEmptyFile();
  // `make` makes a file here on the file-op thread, under the first free name of `first`, `numbered(2)`, …, picked there
  // so that two calls in a row take two names; the name is then ready to type over. `done` is the log's word for it and
  // lives as long as the program.
  void createFile(std::string_view done, std::string first, std::function<std::string(int)> numbered,
                  std::function<std::error_code(const std::filesystem::path&)> make);
  void duplicateSelection();        // a copy of each selected item next to it
  void sendToFolder(bool move);     // Copy To / Move To: asks for the folder, then starts the job
  // Share › (mockup §4): each paired Link phone, Email…; the selection goes.
  [[nodiscard]] std::vector<LinkShare::Device> shareDevices() const;
  void shareTo(const std::string& deviceId);
  void sendToPhone(const std::string& deviceId, std::vector<std::filesystem::path> paths,
                   std::function<void(bool)> done = {});
  // Phone page (FILES-UI-SPEC §20) for a paired Link phone, and its Import view.
  void showPhone(const std::string& deviceId);
  void showPhoneImport(std::shared_ptr<PhonePage> page = nullptr);
  void phonePick(std::size_t index);
  void phoneImport(bool all);
  void shareByEmail();
  // The Share rows as a menu at a scene point (the details pane Share button).
  void showShareMenu(float sceneX, float sceneY, AppWindow::ContextMenuOrigin origin = AppWindow::ContextMenuOrigin::Button);
  // The Always Open With rows for `file` under a button; `changed` runs after a pick wrote the default.
  void showAlwaysOpenWithMenu(const std::filesystem::path& file, float sceneX, float sceneY, std::function<void()> changed);
  void setDefaultApp(const std::filesystem::path& file, const std::string& id, std::function<void()> changed);
  // The Open With sheet; `alwaysUse` presets its "Always use" switch.
  void presentOpenWith(std::vector<std::filesystem::path> paths, bool alwaysUse);
  void galleryAction(std::string_view action, float sceneX, float sceneY);
  void photosAction(std::string_view action, float sceneX, float sceneY); // what the library's bar does with the picked ones // the Gallery actions capsule
  // Photo edits in the Gallery (files_window_photo.cpp).
  // `left`: an edit people left unsaved, to go on with.
  [[nodiscard]] bool canEditPhoto(const std::filesystem::path& photo) const;
  void editPhoto(const std::filesystem::path& photo, std::shared_ptr<const PhotoEditor::Session> left = nullptr);
  void photoEditAsks(FileBrowser& browser, std::shared_ptr<PhotoEditor::Session> session, PhotoEditor::Ask ask);
  // files_window_photos.cpp: several photos at once
  struct PhotoJob;
  void startPhotoJob(PhotoJob job);
  void stepPhotoJob(const std::shared_ptr<PhotoJob>& job);
  void showPhotoJob();
  void undoPaste();
  [[nodiscard]] bool pasteIsLast() const noexcept; // no file was moved or renamed since
  [[nodiscard]] bool sharesPhotos() const;
  void addCopyRows(ContextMenuControlEntry& share, std::vector<std::string>& ids) const;
  void withCopies(std::vector<std::filesystem::path> paths, std::function<void(std::vector<std::filesystem::path> files, std::filesystem::path folder)> then);
  void makeCopies(std::vector<std::filesystem::path> paths, const std::filesystem::path& folder, photo_copy::Want want,
                  std::function<void(std::vector<std::filesystem::path>)> then);
  // makeCopies' second half: `paths` are files.
  void copyFiles(std::vector<std::filesystem::path> paths, const std::filesystem::path& folder, photo_copy::Want want,
                 std::function<void(std::vector<std::filesystem::path>)> then);
  void saveCopies();
  // Says so once the copies are on the disk.
  void tellCopiesSaved(const std::filesystem::path& folder, const std::vector<std::filesystem::path>& made);
  void toggleSendAs(bool smaller);
  [[nodiscard]] static std::filesystem::path picturesFolder();
  void placeToast(); // over what floats at the bottom of the window
  void developPhoto(const std::shared_ptr<PhotoEditor::Session>& session);
  void savePhoto(FileBrowser& browser, const std::shared_ptr<PhotoEditor::Session>& session, bool copy);
  void photoToOriginal(const std::filesystem::path& photo);
  void undoPhotoSave(const std::filesystem::path& photo, const photo_save::Undo& undo);
  void photoChanged(const std::filesystem::path& photo);
  // The pane whose edit would go with the window: it has changes, or is being saved.
  [[nodiscard]] FileBrowser* unsavedPhoto() const;
  void closeAfterPhotos(); // asks about each such edit, then closes the window
  bool m_closeOnceSaved = false;
  void showPhotoProblem(photo_save::Problem problem, const std::filesystem::path& photo);
  // Send to <phone> in the Gallery: the connected paired phone, else the first paired one.
  [[nodiscard]] std::optional<LinkShare::Device> galleryPhone() const;
  // View Options (FILES-UI-SPEC §16) under `anchor`, or under the header sort button (Ctrl+J, menus).
  void openViewOptions(const Node* anchor = nullptr);
  // One slider step bigger (+1) or smaller (-1); 0 restores the default size.
  void stepIconSize(int steps);
  // Add to Sidebar / Remove from Sidebar for selected folders (FB3 pins, Finder ⌃⌘T).
  void togglePin();
  [[nodiscard]] bool selectionPinned() const;
  [[nodiscard]] bool selectionIsFolders() const;
  // For a place a worker reads: says whether its click is still the newest and the user stayed where it was made.
  [[nodiscard]] std::function<bool()> placeRequest();
  void showRecents(std::vector<std::shared_ptr<const FileInfo>> rows, const std::function<bool()>& wanted);
  // Vaults (FB-VAULT): New Vault sheet, Unlock sheet for a locked vault, Lock from the sidebar eject button.
  void askNewVault(const std::string& name = {});
  void askUnlockVault(const std::string& name);
  void lockVault(const std::string& name);
  void submitSheetPassword(const std::string& password); // sheet.password: the open Unlock/New Vault sheet
  void presentVaultSheet(VaultSheet::Mode mode, const std::string& name);
  // Drives (FB-BASICS): mount an unmounted drive (password sheet for an encrypted one), Import Photos from a DCIM
  // tree, Format a removable drive.
  void mountDrive(const std::string& id);
  [[nodiscard]] std::filesystem::path importSource() const;
  void importPhotos();
  void importFiles(const std::filesystem::path& dcim, const std::filesystem::path& dest,
                   std::vector<std::filesystem::path> files);
  [[nodiscard]] std::string formatTarget() const;
  void askFormat();
  void checkFormatDrive(); // closes the Format sheet once its drive is taken out or swapped
  void closeFormatSheet();
  void eraseDrive(); // the Erase button of the open Format sheet
  void deleteSelection(); // asks unless the settings say not to; an administrator folder always asks
  void askDeleteSelection(); // Shift+Del: delete for good after a confirm, no Trash, no undo
  [[nodiscard]] bool trashHasItems() const noexcept { return !m_trash.empty(); }
  void extractSelection(bool here);
  [[nodiscard]] bool canExtract() const;
  [[nodiscard]] bool renaming() const noexcept { return m_browser->renaming(); }
  void selectAll();
  void invertSelection();
  // Selects the rows with these names (E2E).
  void selectNames(const std::vector<std::string>& names);
  void showInGallery(const std::string& name);
  void setView(FileBrowser::View view);
  void toggleHidden();
  void groupBy(FileGroupBy group); // Tags first asks the tag index for a fresh walk
  void reload();
  void resolveConflict(FileOpsClient::Resolution resolution);
  void askConflict(const FileOpsClient::Job& job);
  void showConflict(const FileOpsClient::Job& job);
  void closeConflict();
  void toggleApplyToAll() { m_applyToAll = !m_applyToAll; }
  [[nodiscard]] bool hasSelection() const noexcept;
  [[nodiscard]] bool hasConflict() const noexcept { return m_conflictJob.has_value(); }

  void onJobChanged(const FileOpsClient::Job& job);
  void onJobRemoved(const std::string& job); // after the app's history dropped it
  // A closing window hands its running jobs to another one, so their conflicts and undo still have a home. Without one
  // they go on unattended.
  [[nodiscard]] std::set<std::string> takeJobs();
  void adoptJobs(const std::set<std::string>& jobs);

  // Picker mode (`andromeda-files --picker`): the window answers one FileChooser request, then closes.
  void setPicker(std::uint64_t id, PickerPortal::Request request);
  [[nodiscard]] bool isPicker() const noexcept { return m_picker.has_value(); }
  [[nodiscard]] bool isPhotos() const noexcept { return m_photos; }
  [[nodiscard]] std::optional<std::uint64_t> pickerId() const noexcept;
  void pickerAccept(bool confirmCopy = false);
  void pickerCancel();
  void retirePicker();
  void setPickerName(std::string name);
  void setPickerFilter(std::size_t index);

private:
  // Reads the Trash on a worker, then updates the Trash listing and the sidebar and runs `then`.
  void loadTrash(std::function<void()> then = {});
  void addAndroidPlaces(std::vector<FileBrowser::Place>& places) const;
  // For a folder of an Android app that shows nothing: sign in, no connection, or no answer.
  [[nodiscard]] std::optional<FileBrowser::EmptyPage> androidEmptyPage(const std::filesystem::path& folder, bool failed);
  void buildPlaces(bool reread = true); // reread: have FilesApp look at the drives and pins again
  [[nodiscard]] FileBrowser::Listing thisPcListing();
  void placeUsed(); // for the group "Open now" of Open and Save windows
  void presentEmptyTrashSheet();
  void rebuild();
  // A sheet with Cancel and a red button that runs `run`.
  void confirmRemoval(const std::string& question, const std::string& body, const std::string& button, std::function<void()> run);
  // `started` gets the job path once the daemon accepted it; `refused` runs when it did not.
  void startJob(const char* verb, std::size_t count, std::function<void(FileOpsClient&, FileOpsClient::Started)> start,
                std::function<void(const std::string& job)> started = {}, std::function<void()> refused = {},
                std::function<void(const FileOpsClient::Job*)> settled = {});
  // Calls `issue` makes on `ops` show a refused start as a toast of this window, with Retry when the daemon was down.
  void reportStartFailures(FileOpsClient& ops, const std::function<void()>& issue);
  // `retry` under the label Retry, or `actionLabel` when given.
  void showToast(std::string text, bool undo, std::function<void()> retry = {}, std::string actionLabel = {});
  void startToastTimer();
  void cancelCopyText();
  void showCopyTextProgress();
  void finishCopyText(CopyTextJob::Result result);
  void showActionToast(std::string text, std::string label, std::function<void()> action);
  void onBrowserChanged();
  void syncAdmin(); // the helper serves the admin folder shown; it ends when no tab shows one
  void openAdmin(const std::filesystem::path& dir);
  [[nodiscard]] std::vector<std::filesystem::path> selectedPaths() const;
  [[nodiscard]] std::unique_ptr<Node> buildContent(Renderer& renderer, float width, float height);
  void registerDropTarget();
  // D14: Ctrl+Shift = link, Ctrl = copy, Shift = move, else move on the same file system and copy across.
  enum class DropOp : std::uint8_t { Move, Copy, Link, Trash };
  [[nodiscard]] static DropOp dropOp(const FileBrowser::DropTarget& target,
                                     const std::vector<std::filesystem::path>& sources, std::uint32_t modifiers);
  // A drop into an admin folder goes to the helper (Link becomes Copy); items of an admin folder dropped elsewhere
  // copy as the user, so FileOps1 never changes the admin folder. nullopt: no drop.
  [[nodiscard]] std::optional<DropOp> adminDropOp(const FileBrowser::DropTarget& target,
                                                  const std::vector<std::filesystem::path>& sources, DropOp op) const;
  void drop(const FileBrowser::DropTarget& target, const std::string& uriList, std::uint32_t action,
            DropReceipt done);
  void dropData(const std::filesystem::path& folder, const std::string& mime, const std::string& data, DropReceipt done);
  // Writes data another app gave, by drop or paste, to a new file in the folder, then opens it in rename.
  void saveData(const std::filesystem::path& folder, const std::string& mime, const std::string& data, bool pasted,
                std::function<void(bool)> done);

  FilesApp& m_app;
  std::string m_tagShown; // the tag whose listing shows, re-listed when the index walks again
  std::shared_ptr<class TagManagerSheet> m_tagManager;
  std::unique_ptr<class TerminalPane> m_terminal; // kept while hidden, as Dolphin keeps its session
  // An ended pane that still slides out: its nodes' input callbacks reach it until they leave the scene.
  std::unique_ptr<class TerminalPane> m_terminalRetired;
  void addTerminal(Renderer& renderer, float width, float height);
  void dropTerminal();
  void closeTerminal();
  // Tag renames and deletes on files run one at a time, each after a fresh walk, so a second edit sees the first.
  struct TagFileOp {
    std::string tag;
    std::vector<std::string> tags;
    std::string mode;
  };
  std::deque<TagFileOp> m_tagOps;
  bool m_tagOpRunning = false;
  bool m_terminalOpen = false;
  std::shared_ptr<class SelectPatternSheet> m_patternSheet;
  std::string m_lastPattern = "*";
  bool m_lastPatternRegex = false;
  bool m_compareOn = false;
  bool m_photos = false;
  std::shared_ptr<class SmartFolderSheet> m_smartSheet;
  std::string m_smartShown;
  void presentSmartSheet(struct SmartFolder folder, std::string original);
  folder_compare::Result m_compare; // empty while a compare runs
  std::uint64_t m_compareRun = 0;   // a newer run drops older answers
  std::deque<std::pair<std::filesystem::path, std::vector<std::filesystem::path>>> m_syncQueue; // into, sources
  bool m_syncing = false; // from the press until the last of m_syncQueue has ended
  void runSyncQueue();
  void refreshCompare();
  std::pair<std::filesystem::path, std::filesystem::path> m_comparedDirs; // the panes' folders at the last compare's start
  void runTagOps();
  AppWindow& m_window;
  // Split view (F3, FILES-UI-SPEC §13): pane 1 exists only while split. m_browser is the active pane: it takes the
  // keys, the header accessory, the title, the path bar and the status.
  std::array<std::unique_ptr<FileBrowser>, 2> m_panes;
  // A pane that slides out. It lives until its nodes have left the scene, so its listeners (folder peeks, thumbnails)
  // never reach freed ones; until then F3 brings it back. m_panes[0] is the pane that stays.
  struct ClosingPane {
    std::unique_ptr<FileBrowser> pane;
    std::size_t slot = 1;  // its side in the scene
    bool active = false;   // it was the active pane
    bool compared = false; // Compare was on
  };
  std::optional<ClosingPane> m_closingPane;
  std::optional<std::size_t> m_arrivingPane; // slides in: F3 sends it back out
  [[nodiscard]] std::vector<FileBrowser*> browsers() const; // with the one that slides out
  [[nodiscard]] FileBrowser* paneIn(std::size_t slot) const; // by its side in the scene
  FileBrowser* m_browser = nullptr;
  std::size_t m_activePane = 0;
  bool m_active = false; // the window has the keyboard
  std::filesystem::path m_usedPlace;
  FileBrowser::Host m_host; // copied into each pane, with its own `pressed`
  void makePane(std::size_t index);
  void toggleSplit();
  void closePane(std::size_t slot);
  void reopenPane();
  void dropClosedPane();
  void animateSplit(float target);
  void beginPaneSlide();
  void setActivePane(std::size_t index);
  void refreshSplitStatus();
  [[nodiscard]] std::unique_ptr<class PaneStack> buildPanes();
  void addPane(FileBrowser& pane, std::size_t slot);
  void refreshHeader();
  void releaseFocus(const Node* part);
  // The scene's panes, set by buildPanes().
  class PaneStack* m_stack = nullptr;
  class FilePanes* m_filePanes = nullptr;
  Flex* m_paneBars = nullptr; // the path bars, one per pane; the active one shows
  bool m_hoverStale = false; // the next layout finds what is under the pointer
  // Drops: the pane under the point; our own drag's paths, whichever pane started it.
  std::optional<FileBrowser::DropTarget> dragOver(float x, float y);
  [[nodiscard]] const std::vector<std::filesystem::path>& draggedPaths() const;
  std::vector<TrashItem> m_trash;
  FileBrowser::Listing m_trashListing; // built by loadTrash() while another folder shows
  LatestRequest m_trashRequest;
  LatestRequest m_placeRead;
  std::vector<std::function<void()>> m_trashThen; // run when the newest Trash read applies
  std::vector<service_menus::Action> m_serviceActions; // the last item menu's Actions rows
  std::vector<service_menus::Script> m_scripts; // of the item menu that is open
  std::map<FileBrowser*, std::unique_ptr<GitWatch>> m_git; // [view] git_marks
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true); // D-Bus replies skip a closed window
  std::set<std::string> m_jobs; // started by this window, not finished
  void runHistory(JobHistory::Step step);
  void fillCommandBar(Flex& row, float scale);
  [[nodiscard]] std::uint32_t commandBarKey() const;
  void refreshCommandBar();
  std::uint32_t m_commandBarKey = 0;
  std::map<std::string, FileOpsClient::Job> m_phoneJobs; // Link transfers this window started, by "link:<id>"
  std::set<std::pair<std::string, std::vector<std::filesystem::path>>> m_phoneLooks; // sends whose files are looked at
  // The DCIM folder a worker found under `here`.
  struct ImportLook {
    std::filesystem::path here;
    std::filesystem::path dcim;
    std::optional<std::filesystem::path> looking; // the folder looked at now
    bool again = false;                           // it changed since
    std::uint64_t names = 0;                      // FileBrowser::namesRevision of the last look
    LatestRequest request;
  };
  ImportLook m_import;
  void lookForImport();
  std::set<std::string> m_trashReloaded; // other windows' finished jobs the Trash view reloaded for
  std::map<std::string, std::function<void(const std::string&)>> m_renameDone; // rename job -> its inline field
  struct wl_surface* m_dropSurface = nullptr;
  std::uint32_t m_dragMods = 0; // modifiers at the last drag motion
  // The window owns each sheet controller through its builder until the sheet's card leaves the scene.
  std::weak_ptr<BatchRenameSheet> m_batchRename;
  std::unique_ptr<ArchiveListing> m_archive; // the archive open as a listing
  std::unique_ptr<AdminView> m_admin;         // set while a tab shows an administrator folder
  // The administrator view while it shows in the current tab; changes then go to its helper, not FileOps1.
  [[nodiscard]] AdminView* adminHere() const;
  std::weak_ptr<CompressSheet> m_compress;
  std::weak_ptr<ExtractSheet> m_extract;
  std::string m_archivePassword; // the last password an extract was started with: a drag-out from it uses it
  struct DragExtract {
    enum class Phase : std::uint8_t { Extracting, Extracted, Failed };
    std::filesystem::path dir;
    Phase phase = Phase::Extracting;
    std::vector<std::function<void()>> waiting; // drops in this window wait while Extracting
  };
  void finishDragExtract(const std::filesystem::path& dir, bool ok);
  std::optional<DragExtract> m_dragExtract;
  [[nodiscard]] std::vector<std::filesystem::path> dragOutOfArchive(const std::vector<std::filesystem::path>& dragged);
  std::shared_ptr<class NetworkPage> m_network; // made on the first Network visit; discovery keeps running after
  std::shared_ptr<class ConnectSheet> m_connect;
  std::shared_ptr<class VaultSheet> m_vaultSheet;
  std::string m_formatName;
  std::string m_formatDevice; // set while the Format sheet is open
  Drives::Identity m_formatDrive; // the drive that sheet names
  std::weak_ptr<bool> m_formatSheet; // expires once the Format sheet is dismissed or replaced
  std::vector<std::string> m_formatTypes;
  std::size_t m_formatType = 0;
  std::string m_formatError;
  bool m_formatBusy = false;
  std::shared_ptr<class AppChooserSheet> m_openWith;
  std::shared_ptr<class ConflictSheet> m_conflict;
  std::unique_ptr<class DetailsPane> m_details;
  bool m_detailsOpen = true;
  bool m_detailsFits = false; // beside the files; else the pane covers their edge
  bool m_detailsAuto = false; // the files keep enough room for the pane to open by itself
  bool m_detailsMeasured = false;
  bool m_detailsAsked = false;           // Alt+P or the button opened it where it would not show by itself
  bool m_detailsPicked = false;          // something is selected, as the pane last took it
  std::filesystem::path m_detailsFolder; // of the last selection change
  std::optional<std::filesystem::path> m_detailsCursor; // what the wait below started for
  Timer m_detailsTimer;
  Timer m_pickerStartTimer; // runs while a worker looks for the picker's start folder
  void measureDetails(float width);
  void followSelection();
  void settleSelection(bool now);
  [[nodiscard]] bool detailsPreference(const FilesSettings& settings) const; // the key of this window's kind
  void animateDetails(float target);
  void addDetails(float width);
  void syncDetails();
  void showPanes();
  void syncPaneButtons();
  std::weak_ptr<Button*> m_detailsButton; // live while the header has them
  std::weak_ptr<Button*> m_terminalButton;
  float m_detailsMix = 1.0F;    // the shown share of the details pane (slide)
  float m_detailsTarget = 1.0F;
  AnimationManager::Id m_detailsAnim = 0;
  float m_terminalMix = 1.0F;
  AnimationManager::Id m_terminalAnim = 0;
  float m_splitAway = 1.0F; // FilePanes::show: 1 while there is no split
  std::filesystem::path m_sizesFor; // the folder whose rows ask for folder sizes
  std::string m_splitGeometry; // the last DESK_FILES_GEOMETRY line of the divider
  AnimationManager::Id m_splitAnim = 0;
  bool m_resizeJobs = false;
  // Files shows the path in its header, where it is also typed; the pickers keep the Go to Folder sheet, and Photos has
  // no path.
  [[nodiscard]] bool headerPath() const noexcept { return !m_photos && !m_picker.has_value(); }
  bool m_sidebarWanted = true; // the user's choice (F9, the header button); the Gallery hides it on top of that
  bool m_pathEditing = false;  // the header path is a text field
  bool m_pathSelectAll = false; // the field opens with its text selected (Ctrl+L), else with the caret at the end
  class Input* m_pathInput = nullptr; // the field while it shows
  int m_pathPick = -1;                // the suggestion the arrow keys chose
  [[nodiscard]] std::unique_ptr<Node> buildPathField(float scale);
  void showPathField(bool selectAll);
  void focusPathField();
  void closePathField(bool focusList); // the sheet, or the header field back to the clickable path
  void refreshPathMatches();           // the typed text or its folder's names changed
  std::string m_pathText;  // Go to Folder field
  std::string m_pathError;
  LatestRequest m_pathSubmit;       // the worker that looks at the submitted path
  std::weak_ptr<bool> m_pathSheet;  // expires once the Go to Folder sheet is dismissed or replaced
  static constexpr std::size_t kPathMatchScan = 4096; // subfolders kept per completion; 16 times as many entries read at most
  static constexpr std::size_t kPathMatchesShown = 8;
  [[nodiscard]] std::string absolutePathText() const;
  [[nodiscard]] std::vector<std::string> pathMatches(); // asks for the typed folder's names when they are not in yet
  // Go to Folder completion: the typed folder's subfolder names, listed on a worker (a hung mount must not freeze
  // typing); the sheet rebuilds when they are in.
  std::filesystem::path m_pathListDir;
  std::vector<std::string> m_pathListNames;
  std::filesystem::path m_pathListAsked; // the newest folder asked for; a hung older listing is ignored
  void completePath();
  void submitPath();
  [[nodiscard]] std::unique_ptr<Node> buildPathSheet(float scale);
  std::shared_ptr<StoragePage> m_storagePage;
  std::shared_ptr<PhonePage> m_phone;
  bool m_dragHasUris = false; // the drag over this window offers text/uri-list
  struct PendingExtract {
    std::filesystem::path archive;
    ExtractSheet::Request request;
  };
  std::map<std::string, PendingExtract> m_extracts; // by job path: each extract keeps its own retry and follow-up
  std::unique_ptr<class DragIconSurface> m_dragIcon;
  std::unique_ptr<Node> m_dragImage;
  std::unique_ptr<class GalleryVideo> m_galleryVideo; // created on the first video the Gallery plays
  std::unique_ptr<QuickLookClient> m_quickLook;
  bool m_previewOpen = false;
  void quickLook(const std::filesystem::path& path, bool toggle, std::uint64_t previous = 0);
  std::optional<std::string> m_conflictJob;
  std::uint64_t m_conflictShownIndex = 0; // the k of the conflict the sheet shows
  // Per job, the k of the last question this window closed: its State can read "conflict" until the daemon moves on.
  std::map<std::string, std::uint64_t> m_conflictClosed;
  bool m_applyToAll = false;
  WindowToast m_toast;
  void syncToast();
  void refreshSearches();
  std::unique_ptr<class PhotosPage> m_photosPage; // the Photos window
  Timer m_searchTimer;
  Timer m_toastTimer;
  bool m_ejectToast = false; // "Still writing" shows
  // Copy Text: the job runs under its progress notice; the decoder first, the job uses it.
  std::unique_ptr<preview::ImageDecoder> m_textDecoder;
  std::unique_ptr<CopyTextJob> m_copyText;
  std::shared_ptr<PhotoJob> m_photoJob;
  std::vector<photo_save::Saved> m_pasted; // by the last Paste Edit, for its Undo
  std::size_t m_pastedAfter = 0;           // file operations that can be undone at that time
  struct {
    float x = 0.0F;
    float y = 0.0F;
    AppWindow::ContextMenuOrigin origin = AppWindow::ContextMenuOrigin::Button;
  } m_shareAt; // where the menu with the ways to send stood last
  std::size_t m_copyTextAt = 0;
  std::size_t m_copyTextCount = 0;
  // Job pill (FILES-UI-SPEC §14): this window's unfinished jobs older than kPillDelay.
  static constexpr auto kPillDelay = std::chrono::milliseconds(500);
  std::map<std::string, std::chrono::steady_clock::time_point> m_jobStarted;
  Timer m_pillTimer;
  Node* m_pillAnchor = nullptr;
  class CountdownRing* m_pillRing = nullptr;
  std::size_t m_pillShown = 0;
  [[nodiscard]] std::vector<FileOpsClient::Job> pillJobs() const;
  void updateJobPill();
  void openJobsPopover();
  void armPillTimer();
  // Speed: bytes done over the last kRateWindow of Running samples; paused time and adopted progress do not count.
  static constexpr auto kRateWindow = std::chrono::seconds(3);
  std::map<std::string, std::deque<std::pair<std::chrono::steady_clock::time_point, std::uint64_t>>> m_rateSamples;
  [[nodiscard]] double jobRate(const std::string& path) const;
  void sampleRate(const FileOpsClient::Job& job);
  std::string m_popoverKey; // job_pill::layoutKey of the open popover's rows
  std::vector<job_pill::RowNodes> m_popoverRows;
  struct PickerDirectory;
  struct FolderSheet;
  std::shared_ptr<PickerDirectory> m_pickerDirectory;
  std::shared_ptr<FolderSheet> m_folderSheet;
  std::weak_ptr<class Button*> m_folderButton; // retained only by the current scene's button
  void syncPickerDirectory(bool recheck = false);
  void updateFolderButton();
  void askPickerFolder(const std::filesystem::path& destination, std::uint64_t rowInode = 0);
  void submitPickerFolder(const std::shared_ptr<FolderSheet>& sheet);
  void cancelPickerFolder();
  [[nodiscard]] std::unique_ptr<Node> buildPickerFolderSheet(const std::shared_ptr<FolderSheet>& sheet, float scale);
  // What Open or Save was pressed on.
  struct PickerPress {
    std::filesystem::path destination; // empty outside a folder
    std::filesystem::path location;    // the folder shown, empty outside one
    std::string name;
    std::vector<std::filesystem::path> selected;
    std::optional<std::size_t> filter;
    bool confirmCopy = false;
    bool operator==(const PickerPress&) const = default;
  };
  struct PickerLooked; // what a worker saw of a press's files
  struct Picker {
    std::uint64_t id = 0;
    PickerPortal::Request request;
    std::string name;
    std::optional<PickerPress> looking; // the press whose files are looked at; the same one again does nothing
    std::uint64_t looks = 0;            // only the newest look answers
    std::optional<std::size_t> filter;
    std::optional<pdfSave::Target> confirmReplace; // the target the Replace question was asked about
    std::optional<std::filesystem::path> confirmHidden; // the place in a hidden folder that was asked about
    std::filesystem::path destination;
    std::size_t anchor = 0, caret = 0;
    std::string saveError;
    bool batchPlanning = false;
    bool printConflict = false;
    struct CopyOffer {
      std::filesystem::path target;
      std::filesystem::path originalName;
    };
    std::optional<CopyOffer> proposedCopy;
    bool retiring = false; // the wire request ended before native window teardown
    std::vector<PickerPortal::Choice> choices;
    bool nameFocused = false; // the stem is selected and focused once, on the first build
    std::vector<std::string> tags; // Save: tags to set on the file once the app has written it
  };
  void openPickerStart();
  void openPickerAt(const std::filesystem::path& folder, bool callers);
  [[nodiscard]] PickerPress pickerPress(bool confirmCopy) const;
  // Answers a press from what was seen of its files.
  void pickerDecide(const PickerPress& press, PickerLooked looked);
  // True when `path` is in a hidden folder and the user has not said yes to it yet: the footer asks.
  [[nodiscard]] bool asksForHidden(const std::filesystem::path& path, bool hidden);
  ConsentPause m_pickerPause;
  void openPickerOptions(const Node* anchor, bool tags);
  class Button* m_pickerPrimary = nullptr; // relabelled in place as the selection changes ("Open 2 Items")
  class Label* m_pickerNote = nullptr;
  class Label* m_pickerDestination = nullptr;
  class Input* m_pickerName = nullptr;
  [[nodiscard]] std::filesystem::path pickerDestination() const;
  void updatePickerFooter();
  [[nodiscard]] std::string pickerPrimaryLabel() const;
  void rememberPickerFolder() const;
  std::optional<Picker> m_picker;
  void pickerAnswer(PickerPortal::Answer answer);
  void applyPickerFilter();
  [[nodiscard]] std::unique_ptr<Node> buildPickerFooter(Renderer& renderer, float scale, float width);
};
