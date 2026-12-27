#pragma once

#include "core/files/directory_watcher.h"
#include "core/timer_manager.h"
#include "photo_library.h"
#include "system/index_files.h"
#include "ui/files/file_browser.h"
#include "ui/files/photo_grid.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class AppWindow;
class FilesApp;
class Input;
class Node;
class Segmented;
struct KeyboardEvent;

// The Photos window (docs/design/rulebook/09c-launcher-lock-cc.md 9.20): the library page, its header and what keeps
// both up to date. One photo at a time is the browser's Gallery over the same rows; leaving it comes back here, to the
// photo that was in view.
class PhotosPage {
public:
  struct Host {
    std::function<void(std::size_t row, float sceneX, float sceneY)> menu; // index into the browser's rows
    std::function<bool()> drag;                                           // of the browser's selection
    std::function<void(std::string_view action, float sceneX, float sceneY)> action;
  };

  PhotosPage(FilesApp& app, AppWindow& window, FileBrowser& browser, Host host);
  ~PhotosPage();
  PhotosPage(const PhotosPage&) = delete;
  PhotosPage& operator=(const PhotosPage&) = delete;

  static constexpr const char* kListing = "photos:";
  void show();
  void load(); // reads the library again
  [[nodiscard]] std::unique_ptr<Node> buildHeader(float scale); // for AppWindow::setTitleSlotBuilder
  [[nodiscard]] bool leaveGallery(); // true: the library shows again
  void viewChanged(FileBrowser::View view);
  bool onKey(const KeyboardEvent& event);
  void selectAll();
  void focusSearch();
  void starsChanged();
  void copiedEditChanged();
  [[nodiscard]] float bottomRoom() const; // px a message leaves free over the bar
  void logGeometry(); // tests/e2e/photos_library.sh (DESK_FILES_GEOMETRY)

private:
  void ask(photo_library::Tab tab, std::string text); // shows it from the top
  void apply();
  void search(const std::string& text);
  void open(std::size_t item);
  void setRows(std::vector<std::shared_ptr<const FileInfo>> rows);
  void selectionChanged();
  void lookEverywhere();
  void watch(const std::vector<std::filesystem::path>& folders);
  void changedOnDisk();
  [[nodiscard]] std::unique_ptr<Node> buildGrid(float scale);
  void rebuildHeader();

  FilesApp& m_app;
  AppWindow& m_window;
  FileBrowser& m_browser;
  Host m_host;
  photo_library::Ask m_ask;
  std::shared_ptr<const photo_library::Photos> m_photos; // null until the first read
  photo_library::Page m_shown;
  std::shared_ptr<PhotoGrid::State> m_state = std::make_shared<PhotoGrid::State>();
  PhotoGrid* m_grid = nullptr;
  Input* m_search = nullptr;
  Segmented* m_tabs = nullptr;
  std::string m_geometry;
  bool m_one = false; // the Gallery shows
  bool m_loading = false;
  bool m_again = false; // something changed during the read
  IndexFiles m_images; // outside the Pictures folder too, from the file index
  IndexFiles m_videos;
  IndexFiles::Found m_foundImages;
  IndexFiles::Found m_foundVideos;
  Timer m_firstLoad;
  bool m_looking = false; // the index is asked
  std::vector<std::filesystem::path> m_folders;
  std::vector<DirectoryWatcher::WatchId> m_watches;
  Timer m_reload;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
