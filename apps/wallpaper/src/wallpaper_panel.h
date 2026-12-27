#pragma once

#include "core/files/wallpaper_scanner.h"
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

// The picker in one window. The window owns the nodes; this owns what they show.
class WallpaperPanel {
public:
  // `client` is null without a session bus. `openSettings` opens the Wallpaper page of Settings.
  WallpaperPanel(
      AppWindow& window, AppLoop& loop, ThumbnailService& thumbnails, WallpaperScanner& scanner,
      WallpaperClient* client, std::function<void()> openSettings
  );
  ~WallpaperPanel();

  WallpaperPanel(const WallpaperPanel&) = delete;
  WallpaperPanel& operator=(const WallpaperPanel&) = delete;

  [[nodiscard]] std::unique_ptr<Node> build(Renderer& renderer, float width, float height);
  // The window dropped its scene: every node pointer is dead until the next build().
  void dropNodes();
  // The link to the shell or what it says changed.
  void clientChanged();
  [[nodiscard]] bool handleKey(const KeyboardEvent& event);

private:
  void populateMonitorChoices();
  void syncFillSelect();
  // The path the preview card shows: the keyboard-selected tile, else the current wallpaper.
  [[nodiscard]] std::string previewWallpaperPath() const;
  void syncPreview(Renderer& renderer);
  void syncFlattenButton();
  // Shows the state view (no shell, loading, empty, no matches, no favourites, missing folder) in place of the grid.
  void syncStateView();
  void refreshVisibleEntries();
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
  std::function<void()> m_openSettings;

  // UI nodes (owned by the window's scene).
  Flex* m_rootLayout = nullptr;
  Flex* m_card = nullptr;
  Flex* m_toolbar = nullptr;
  Button* m_backButton = nullptr;
  Select* m_monitorSelect = nullptr;
  Input* m_filterInput = nullptr;
  Button* m_favoriteCurrentButton = nullptr;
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
  bool m_favoritesOnly = false;
  bool m_loadingShown = false;
  Timer m_loadingDelayTimer;

  std::string m_monitor; // the chosen display's connector; empty: All Displays
  std::vector<std::filesystem::path> m_navStack;
  // The grid reads this through a pointer: rebindGrid() follows every change.
  std::vector<WallpaperEntry> m_visibleEntries;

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
