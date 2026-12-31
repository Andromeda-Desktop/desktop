#pragma once

#include "core/files/wallpaper_scanner.h"
#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "render/core/color.h"
#include "render/core/thumbnail_service.h"
#include "wallpaper_client.h"
#include "wallpaper_model.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class AppLoop;
class AppWindow;
class Box;
class Button;
class Flex;
class Glyph;
class Image;
class Input;
class InputArea;
class Label;
class Node;
class Renderer;
class Segmented;
class Select;
class Spinner;
class VirtualGridView;
class WallpaperGridAdapter;
struct KeyboardEvent;
class Toplevel;

namespace desk {
  class FileChooser;
}

// The picker in one window. The window owns the nodes; this owns what they show.
class WallpaperPanel {
public:
  // `client` is null without a session bus. `openSettings` opens the Wallpaper page of Settings.
  WallpaperPanel(
      AppWindow& window, AppLoop& loop, ThumbnailService& thumbnails, WallpaperScanner& scanner,
      WallpaperClient* client, desk::FileChooser& chooser, std::function<void()> openSettings
  );
  ~WallpaperPanel();

  WallpaperPanel(const WallpaperPanel&) = delete;
  WallpaperPanel& operator=(const WallpaperPanel&) = delete;

  [[nodiscard]] std::unique_ptr<Node> build(Renderer& renderer, float width, float height);
  // The window dropped its scene: every node pointer is dead until the next build().
  void dropNodes();
  void surfaceLost();
  // Picks for the lock screen, or for the desktop. Without a shell that offers it, the desktop.
  void showLockScreen(bool lock);
  // The link to the shell or what it says changed.
  void clientChanged();
  [[nodiscard]] bool handleKey(const KeyboardEvent& event);

private:
  void populateMonitorChoices();
  // What a pick changes: a display, "" for all of them, or the lock screen.
  [[nodiscard]] std::string target() const;
  [[nodiscard]] bool canPickLockScreen() const { return choices().lock.has_value(); }
  void targetChanged();
  void syncTarget();
  void chooseFolder();
  void setFolder(const std::filesystem::path& folder);
  void choosePictures();
  // Copies them where every picker finds them. One picture becomes the wallpaper, more are shown.
  void addPictures(std::vector<std::filesystem::path> files);
  void picturesAdded(const wallpaper_library::Added& added);
  void showNotAdded(const std::filesystem::path& file);
  void removeAdded(const std::string& path);
  // An added picture that is not in use.
  [[nodiscard]] bool canRemove(const std::string& path) const;
  void showSource(wallpaper_model::Source source);
  void acceptDrops();
  void syncFillSelect();
  // The path the preview card shows: the keyboard-selected tile, else the current wallpaper.
  [[nodiscard]] std::string previewWallpaperPath() const;
  void syncPreview(Renderer& renderer);
  void syncFlattenButton();
  // Shows the state view (no shell, loading, empty, no matches, no favourites, missing folder) in place of the grid.
  void syncStateView();
  // As the last scan saw it: no file call on the UI thread.
  [[nodiscard]] bool folderGone(const std::filesystem::path& dir) const;
  void refreshVisibleEntries();
  [[nodiscard]] wallpaper_model::Browse browse() const;
  void lookAtFiles();
  // Filters and orders again by what a worker saw.
  void applySeen();
  void refreshScan();
  void onScanComplete();
  void syncLoadingState();
  void applyFilter();
  void clearSearch();
  void syncBrowseChrome();
  void syncBackButton();
  void navigateInto(const std::filesystem::path& dir);
  void navigateUp();
  void applyWallpaperFromEntry(const WallpaperEntry& entry);
  void toggleFavoriteForPath(const std::string& path);
  [[nodiscard]] std::string selectedWallpaperPath() const;
  void syncSortButtonGlyph();
  void cycleSortMode();
  void applyColorWallpaper();
  void rebindGrid(bool resetScroll = false);
  void resetSelection();
  [[nodiscard]] bool hasVisibleSelection() const;
  void selectVisibleIndex(std::size_t index);
  void activateSelectedEntry();
  [[nodiscard]] bool handleKeyEvent(std::uint32_t sym, std::uint32_t modifiers);
  [[nodiscard]] WallpaperClient::Link link() const;
  [[nodiscard]] const wallpaper_model::Choices& choices() const;
  [[nodiscard]] std::filesystem::path activeDirectoryForSelection() const;
  [[nodiscard]] std::filesystem::path rootDirectoryForSelection() const;
  [[nodiscard]] std::string currentWallpaperPathForSelection() const;
  // Repaints after nodes changed, and brings the preview's picture up to date.
  void refresh();

  AppWindow& m_window;
  AppLoop& m_loop;
  ThumbnailService& m_thumbnails;
  WallpaperScanner& m_scanner;
  WallpaperClient* m_client = nullptr;
  desk::FileChooser& m_chooser;
  std::function<void()> m_openSettings;

  // UI nodes (owned by the window's scene).
  Flex* m_rootLayout = nullptr;
  Flex* m_card = nullptr;
  Flex* m_toolbar = nullptr;
  Button* m_backButton = nullptr;
  Select* m_monitorSelect = nullptr;
  Input* m_filterInput = nullptr;
  Button* m_favoriteCurrentButton = nullptr;
  Segmented* m_targetSwitch = nullptr;
  Button* m_followDesktopButton = nullptr;
  Button* m_removeButton = nullptr;
  Label* m_folderLabel = nullptr;
  Button* m_sortButton = nullptr;
  VirtualGridView* m_grid = nullptr;
  Box* m_previewFrame = nullptr;
  Image* m_previewImage = nullptr;
  Label* m_previewName = nullptr;
  Label* m_previewFolder = nullptr;
  Select* m_fillSelect = nullptr;
  Segmented* m_sourceChips = nullptr;
  Button* m_flattenButton = nullptr;
  Glyph* m_stateGlyph = nullptr;
  Label* m_stateTitle = nullptr;
  Label* m_stateBody = nullptr;
  Button* m_stateAction = nullptr;
  Flex* m_loadingBox = nullptr;
  Spinner* m_spinner = nullptr;
  std::unique_ptr<WallpaperGridAdapter> m_adapter;

  std::string m_previewPath;
  int m_previewPx = 0;
  float m_scale = 1.0F;
  bool m_building = false;
  wallpaper_model::Source m_source = wallpaper_model::Source::All;
  bool m_lockScreen = false;
  Toplevel* m_dropSurface = nullptr;
  bool m_loadingShown = false;
  Timer m_loadingDelayTimer;

  std::string m_monitor; // the chosen display's connector; empty: All Displays
  std::vector<std::filesystem::path> m_navStack;
  // The grid reads this through a pointer: rebindGrid() follows every change.
  std::vector<WallpaperEntry> m_visibleEntries;
  wallpaper_model::Seen m_seen;
  std::vector<std::filesystem::path> m_looking; // what a worker looks at now
  LatestRequest m_look;
  LatestRequest m_dropped;
  std::map<std::uint64_t, Timer> m_dropLooks; // single dropped items a worker still looks at, by ticket

  std::string m_filterQuery;
  std::string m_pendingFilterQuery;
  Timer m_filterDebounceTimer;

  bool m_scanPending = false;
  std::uint64_t m_randomSeed = 0;
  std::optional<Color> m_lastColor;
  bool m_syncingGridSelectionVisual = false;
  bool m_gridKeyboardActive = false;
  static constexpr std::size_t kNoVisibleSelection = std::numeric_limits<std::size_t>::max();
  std::size_t m_selectedVisibleIndex = kNoVisibleSelection;

  ThumbnailService::Subscription m_thumbnailPendingSub;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
