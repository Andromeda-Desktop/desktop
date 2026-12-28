#pragma once

#include "shell/control_center/control_center_services.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "shell/control_center/sheet/quick_tile_grid.h"
#include "shell/control_center/sheet/sheet_page.h"

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct AudioNode;
class Box;
class Button;
enum class FlexAlign : std::uint8_t;
class Flex;
class Glyph;
class Image;
class InputArea;
class Node;
class Label;
struct MprisPlayerInfo;
class ScrollView;
class Slider;
class Spinner;

// The overview combines fixed device shortcuts and user-configured toggles.
struct AccessPointInfo;

class QuickPage : public SheetPage {
public:
  using OpenTabCallback = std::function<void(std::string_view tabKey)>;

  QuickPage(const ControlCenterServices& services, OpenTabCallback openTab);

  std::unique_ptr<Flex> create() override;
  bool handleKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;
  void onClose() override;
  [[nodiscard]] bool holdsOutput() const override { return m_editing || m_tileDragging; }
  void setActive(bool active) override;
  Label* sharedTitleFor(std::string_view detailKey) override;
  Node* pieceFor(std::string_view detailKey) override;
  // Natural height of the sheet at `width`.
  [[nodiscard]] float measureHeight(Renderer& renderer, float width);

private:
  friend class QuickPageTestAccess;

  // A row of the connectivity card or a small card: round toggle icon, title, subtitle.
  struct ToggleRow {
    std::unique_ptr<Shortcut> shortcut;
    Button* icon = nullptr;
    Image* image = nullptr;
    Label* title = nullptr;
    Label* subtitle = nullptr;
    std::string glyph;     // replaces the shortcut icon when set
    std::string imagePath; // replaces the button glyph when set
    std::string id;        // shortcut type; the key stored in [control_center] quick_tiles
    Flex* card = nullptr;
    Button* body = nullptr;    // the tile row (tooltip, right-click)
    std::string detail;        // detail tab key; empty = none
    Spinner* spinner = nullptr;
    std::size_t page = 0;
    float dropSize = 0.0F;
    bool drop = false; // the icon fills a round drop: off shows the piece glass, not a tonal disc (concept C)
  };

  void doLayout(Renderer& renderer, float contentWidth, float bodyHeight) override;
  void doUpdate(Renderer& renderer) override;

  std::unique_ptr<Flex> makeCard(bool badged = false);
  void addSingleRow(Flex& card, std::unique_ptr<Button> row);
  // An empty `detailTab` makes the card toggle; otherwise the icon toggles and the body opens `detailTab`. `spinner`
  // adds a spinner that shows while connecting.
  std::unique_ptr<Button> makeToggleRow(
      ToggleRow& row, std::string_view detailTab, float iconTextGap, bool spinner = false
  );
  // The toggle row of a tile, registered in m_extras; its card is set by the caller.
  std::unique_ptr<Button> makeTileRow(std::string_view type, bool wide);
  // The tile of a shortcut in its size, kept in m_extras; null when the type has no shortcut.
  std::unique_ptr<Flex> makeTile(const quick_tiles::Tile& tile);
  // A pill half a page wide: round toggle icon, name, state; the body opens the page behind the control.
  std::unique_ptr<Flex> makeWideTile(std::string_view type);
  // A round toggle (concept C drop): symbol only, the name in its tooltip.
  std::unique_ptr<Flex> makeDropTile(std::string_view type);
  static void sizeDrop(ToggleRow& tile, float size);
  void attachTileDrag(Button& button, std::function<void(bool)> pressCard);
  void tilePress(Button* button, float x, float y, bool pressed);
  void tileMotion(Button* button, float x, float y);
  // Nodes of a control grid that follow the sheet's width.
  struct GridCells {
    std::vector<Flex*> halves; // half a page each
    std::vector<Flex*> slots;  // empty round places
  };
  // One column per page (quick_tile_grid.h), three rows of two halves, with cells[i] in the place of tiles[i].
  std::vector<std::unique_ptr<Flex>> layCells(
      const std::vector<quick_tiles::Tile>& tiles, std::vector<std::unique_ptr<Flex>> cells, FlexAlign rowAlign,
      GridCells& grid
  );
  // Fills the pager with the pages of the tiles in `order`; an unavailable tile is skipped.
  void buildPages(const std::vector<quick_tiles::Tile>& order);
  // The stored order (or the default), deduplicated; tileOrder() holds the available ones of it, or of the default when
  // none is.
  [[nodiscard]] std::vector<quick_tiles::Tile> savedTileOrder() const;
  [[nodiscard]] std::vector<quick_tiles::Tile> tileOrder() const;
  void saveEdit();
  [[nodiscard]] static const std::vector<std::string>& tileOrderDefault();
  // The default tiles and the ones only the edit gallery offers.
  [[nodiscard]] static const std::vector<std::string>& tileIdsAll();
  std::unique_ptr<Flex> makeDots();
  void fillDots(std::size_t pages);
  void colorDots();
  void goToPage(std::size_t page);
  [[nodiscard]] bool tileAvailable(std::string_view id) const;
  std::unique_ptr<Flex> makeFooter();
  // Sizes every page to the sheet width and to the height of page 1.
  void sizePages(Renderer& renderer, float width);
  void syncPager();
  void setEditing(bool editing);
  bool moveFocus(int index, bool keyboard = false);
  [[nodiscard]] int tileToward(int from, int dx, int dy) const;
  // Edit-mode motion: scale on `snap`, tile moves on `move`, badges on `fade` (rulebook 9.16).
  void animateScale(Flex& card, float to);
  void captureFlip();
  void animateFlip();
  void fadeIn(Node& node, float from = 0.0F, float to = 1.0F);
  void startStagger();
  bool focusSlider(Slider* slider);
  // The column below the tiles, top to bottom; Up and Down skip hidden steps.
  enum class ColumnStep { Tiles, Brightness, Volume, Cards };
  static constexpr std::size_t kCardRows = 2; // media, phone
  bool focusColumn(ColumnStep from, int direction);
  std::array<Button*, 3>& cardRow(std::size_t row);
  // Focuses the enabled button nearest to `column` in a shown card row; false when it has none.
  bool focusCardButton(std::size_t row, std::size_t column);
  // Left and Right move along a card row, Up and Down between rows and out to the column.
  bool handleCardKey(std::uint32_t sym, const InputArea* focused);
  // Left/Right/Up/Down on a focused slider; false when no slider holds focus.
  bool handleSliderKey(std::uint32_t sym, std::uint32_t modifiers, const InputArea* focused);
  void buildEditParts(Flex& root);
  void rebuildEdit();
  void reflowEditGrid();
  void resizeTile(std::size_t index, bool wide);
  void sizeEdit(Renderer& renderer, float width, float bodyHeight);
  [[nodiscard]] int editSlotAt(float x, float y) const;
  [[nodiscard]] bool pastLastSlot(float x, float y) const;
  [[nodiscard]] static float offsetIn(const Node* node, const Node* ancestor, bool y);
  void refreshDots(float offset);
  // A mixer card row: `icon`, a thin accent slider that grows, `trailer`.
  std::unique_ptr<Flex> makeMixerRow(Slider*& slider, std::unique_ptr<Node> icon, std::unique_ptr<Node> trailer);
  std::unique_ptr<Flex> makeMediaTile();
  std::unique_ptr<Flex> makePhoneTile();
  void syncToggleRow(ToggleRow& row, const std::string& subtitle);
  void syncSliders();
  void showVolumeIcon(const AudioNode& sink, float volume);
  void syncExtras();
  void syncFooter();
  void sizeFooter(float width);
  void syncMedia(Renderer& renderer);
  void syncPhone();
  // Media and phone tiles share the row when both show (half width each), else the one that shows spans it.
  void syncNow();
  void sizeNow(float width);
  void placeProgress();
  void syncProgress(const MprisPlayerInfo& player);

  ControlCenterServices m_services;
  OpenTabCallback m_openTab;
  Flex* m_root = nullptr;

  // Every tile on every page, in order.
  std::vector<ToggleRow> m_extras;
  ScrollView* m_pager = nullptr;
  std::vector<Flex*> m_pages; // page 1 first
  GridCells m_pageGridCells;
  std::vector<Box*> m_dots;
  Flex* m_dotsRow = nullptr;
  float m_pageStep = 0.0F; // page width + the gap between pages
  std::size_t m_page = 0;

  Flex* m_footer = nullptr;
  Flex* m_footerStatus = nullptr;
  Flex* m_footerActions = nullptr;
  float m_footerWidth = 0.0F;
  Button* m_editButton = nullptr;
  Button* m_powerButton = nullptr;
  bool m_editing = false;
  std::vector<Node*> m_normalParts;
  Flex* m_editHeader = nullptr;
  Flex* m_editGrid = nullptr;
  Flex* m_editGallery = nullptr;
  InputArea* m_editArea = nullptr;
  InputArea* m_galleryArea = nullptr;
  ScrollView* m_editScroll = nullptr; // the grid and the gallery
  std::vector<quick_tiles::Tile> m_editOrder;
  std::vector<Flex*> m_editCards; // cells of m_editOrder, same order
  GridCells m_editGridCells;
  GridCells m_galleryGridCells;
  Renderer* m_renderer = nullptr; // of the last layout, for a tile that changes size between two
  bool m_editReflowPending = false;
  bool m_editRebuildPending = false;
  bool m_focusFirstTile = false;
  bool m_staggerPending = false;
  // A part of edit mode as it was before a reflow or rebuild: a tile by its id, or the title or hint below the tiles.
  struct FlipFrom {
    std::string id;
    float x = 0.0F;
    float y = 0.0F;
    float speedX = 0.0F; // of the slide it was still on
    float speedY = 0.0F;
    float width = 0.0F; // the tile's, and how it looked
    float height = 0.0F;
    float opacity = 1.0F;
    bool addMode = false;
  };
  [[nodiscard]] FlipFrom flipFrom(std::string id, const Node& node) const;
  void slideFrom(Node& node, const FlipFrom& from);
  std::vector<FlipFrom> m_flipFrom;
  Label* m_galleryTitle = nullptr;
  Label* m_editHint = nullptr;
  Button* m_notificationsButton = nullptr;
  Box* m_unreadBadge = nullptr; // accent dot on the footer bell while there are unread notifications
  std::vector<std::pair<float, float>> m_slotPos; // edit slot origins in the grid from the last layout (not animated)
  float m_grabX = 0.0F; // pointer offset inside the dragged tile
  float m_grabY = 0.0F;
  float m_dragX = 0.0F; // last pointer position in the grid
  float m_dragY = 0.0F;
  void placeDraggedTile();
  struct EditMotion {
    AnimationManager::Id x = 0; // the slide to its slot
    AnimationManager::Id y = 0;
    AnimationManager::Id scale = 0;
  };
  std::unordered_map<const Node*, EditMotion> m_editMotion;
  Timer m_progressTimer;
  Timer m_holdTimer;
  bool m_active = false;
  Button* m_tileSource = nullptr;
  bool m_tileDragging = false;
  bool m_swallowClick = false;
  float m_tilePressX = 0.0F;
  float m_tilePressY = 0.0F;
  std::vector<std::string> m_galleryIds;
  std::vector<Flex*> m_galleryCards;
  int m_dragIndex = -1;
  Box* m_liftShadow = nullptr;
  void syncLiftShadow();
  [[nodiscard]] float editGridMargin() const;
  int m_pressedIndex = -1;
  bool m_pressedBadge = false;
  bool m_pressedHandle = false;
  int m_dragOver = -1; // the slot that came under the pointer with the last reflow
  float m_pressY = 0.0F;
  float m_pressX = 0.0F;
  bool m_dragMoved = false;
  Flex* m_batteryBox = nullptr;
  Glyph* m_batteryGlyph = nullptr;
  Label* m_batteryText = nullptr;
  Button* m_profileBox = nullptr;
  Label* m_profileText = nullptr;
  std::unique_ptr<Shortcut> m_profile;

  bool m_syncingSliders = false;
  Flex* m_mixerCard = nullptr;
  Flex* m_brightnessRow = nullptr;
  Flex* m_volumeRow = nullptr;
  Slider* m_brightnessSlider = nullptr;
  Button* m_brightnessIcon = nullptr; // toggles automatic brightness
  Button* m_brightnessValue = nullptr; // the level; opens the Display page
  Slider* m_volumeSlider = nullptr;
  Glyph* m_volumeIcon = nullptr;
  Button* m_volumeChip = nullptr; // the output device; opens the Sound page
  std::string m_volumeChipText;

  Flex* m_nowRow = nullptr;
  bool m_nowHalf = false; // both tiles show: half width, the compact face
  Flex* m_mediaCard = nullptr;
  Label* m_mediaTitle = nullptr;
  Label* m_mediaArtist = nullptr;
  Image* m_mediaArt = nullptr;
  std::string m_mediaArtUrl;
  std::unordered_set<std::string> m_pendingArt;
  std::shared_ptr<int> m_aliveGuard = std::make_shared<int>(0);
  Button* m_playButton = nullptr;    // in the full-width controls
  Button* m_artPlayButton = nullptr; // over the art at half width
  Flex* m_mediaControls = nullptr;
  Box* m_mediaProgress = nullptr;
  float m_mediaProgressFraction = 0.0F;

  Flex* m_phoneCard = nullptr;
  Button* m_phoneBody = nullptr;
  Flex* m_phoneActions = nullptr;
  std::array<Button*, 3> m_mediaKeys{};     // prev, play, next
  std::array<Button*, 3> m_phoneKeys{};     // ring, mirror, open
  std::array<Button*, 3> m_halfKeys{};      // half width: art play, then the phone body, in one row
  std::array<Button*, 3> m_noKeys{};        // the empty second row at half width
  Label* m_phoneName = nullptr;
  Label* m_phoneStatus = nullptr;
  std::string m_phoneId;
  std::unique_ptr<Shortcut> m_phoneRing;
};
