#include "wallpaper_panel.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/command_table.h"
#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/input/key_modifiers.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "tokens/button.h"
#include "tokens/grid.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/color_picker.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/files/wallpaper_tile.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "ui/tooltip/tooltip_manager.h"
#include "util/string_utils.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <random>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

  namespace wire = wallpaper_wire;
  using wallpaper_model::SortMode;

  [[nodiscard]] bool isDescendantOf(const Node* node, const Node* ancestor) {
    if (node == nullptr || ancestor == nullptr)
      return false;
    for (const Node* p = node->parent(); p != nullptr; p = p->parent()) {
      if (p == ancestor)
        return true;
    }
    return false;
  }

  constexpr Logger kLog("wallpaper");
  constexpr auto kFilterDebounceInterval = std::chrono::milliseconds(120);
  constexpr float kMinTileWidth = 180.0F;
  // Search by file name only needs room for a short name (macOS Finder search field).
  constexpr float kSearchWidth = 240.0F;
  constexpr float kPreviewWidth = 192.0F;  // 16:10, on the 4 grid
  constexpr float kPreviewHeight = 120.0F;
  constexpr auto kLoadingDelay = std::chrono::milliseconds(200); // rulebook 9.13: no spinner for fast scans
  constexpr float kTileAspect = 0.78F; // height / width, leaves room for label under widescreen thumb

  [[nodiscard]] WallpaperTile::Badge favoriteBadge(const wallpaper_model::Favorite* favorite) {
    if (favorite == nullptr || favorite->theme.empty()) {
      return WallpaperTile::Badge::None;
    }
    return favorite->theme == "light" ? WallpaperTile::Badge::Light : WallpaperTile::Badge::Dark;
  }

  bool parseColorWallpaperPath(std::string_view path, Color& out) {
    if (!path.starts_with(wire::kColorPrefix)) {
      return false;
    }
    return tryParseHexColor(path.substr(std::string_view(wire::kColorPrefix).size()), out);
  }

  std::string colorWallpaperPath(const Color& color) {
    return std::string(wire::kColorPrefix) + formatRgbHex(color);
  }

  [[nodiscard]] const char* sortModeGlyph(SortMode mode) {
    switch (mode) {
    case SortMode::NameDesc:
      return "sort-z-a";
    case SortMode::DateAsc:
      return "sort-ascending-2";
    case SortMode::DateDesc:
      return "sort-descending-2";
    case SortMode::Random:
      return "arrows-random";
    case SortMode::NameAsc:
      break;
    }
    return "sort-a-z";
  }

  [[nodiscard]] const char* sortModeTooltipKey(SortMode mode) {
    switch (mode) {
    case SortMode::NameDesc:
      return "wallpaper.panel.sort-name-desc";
    case SortMode::DateAsc:
      return "wallpaper.panel.sort-date-asc";
    case SortMode::DateDesc:
      return "wallpaper.panel.sort-date-desc";
    case SortMode::Random:
      return "wallpaper.panel.sort-random";
    case SortMode::NameAsc:
      break;
    }
    return "wallpaper.panel.sort-name-asc";
  }

  [[nodiscard]] std::uint64_t newSeed() {
    std::random_device device;
    return (static_cast<std::uint64_t>(device()) << 32U) | device();
  }

} // namespace

class WallpaperGridAdapter : public VirtualGridAdapter {
public:
  using ActivateCallback = std::function<void(const WallpaperEntry&)>;
  using StarCallback = std::function<void(const WallpaperEntry&)>;

  WallpaperGridAdapter(
      float scale, ThumbnailService& thumbnails, const std::vector<WallpaperEntry>& entries,
      std::function<const wallpaper_model::Choices&()> choices
  )
      : m_scale(scale), m_thumbnails(thumbnails), m_entries(entries), m_choices(std::move(choices)) {}

  void setRenderer(Renderer* renderer) { m_renderer = renderer; }
  void setCurrentWallpaperPath(std::string path) { m_currentWallpaperPath = std::move(path); }
  void setOnActivate(ActivateCallback callback) { m_onActivate = std::move(callback); }
  void setOnStarToggle(StarCallback callback) { m_onStarToggle = std::move(callback); }

  void refreshVisibleThumbnails(Renderer& renderer) {
    for (WallpaperTile* tile : m_pool) {
      if (tile != nullptr && tile->visible()) {
        tile->refreshThumbnail(renderer);
      }
    }
  }

  [[nodiscard]] std::size_t itemCount() const override { return m_entries.size(); }

  [[nodiscard]] std::unique_ptr<Node> createTile() override {
    auto tile = std::make_unique<WallpaperTile>(0.0F, 0.0F, m_scale);
    tile->setThumbnailService(&m_thumbnails);
    tile->setOnStarClick([this](const WallpaperEntry& entry) {
      if (m_onStarToggle) {
        m_onStarToggle(entry);
      }
    });
    m_pool.push_back(tile.get());
    return tile;
  }

  void bindTile(Node& tile, std::size_t index, bool selected, bool hovered) override {
    auto* wt = static_cast<WallpaperTile*>(&tile);
    wt->setCellSize(wt->width(), wt->height());
    if (m_renderer != nullptr && index < m_entries.size()) {
      const auto& entry = m_entries[index];
      wt->setEntry(entry, *m_renderer);
      const auto* favorite = entry.isDir ? nullptr : m_choices().favorite(entry.absPath.string());
      wt->setFavoriteState(favorite != nullptr, favoriteBadge(favorite));
    }
    wt->setSelected(selected);
    wt->setCurrent(
        index < m_entries.size() && !m_entries[index].isDir
        && wallpaper_model::samePicture(m_entries[index].absPath.string(), m_currentWallpaperPath)
    );
    wt->setHoveredVisual(hovered && !selected);
  }

  // Grid overlay owns clicks; star toggles dispatch here.
  bool
  onPointerPress(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth, float cellHeight) override {
    if (!overlayHitTest(index, cellLocalX, cellLocalY, cellWidth, cellHeight)) {
      return false;
    }
    if (m_onStarToggle) {
      m_onStarToggle(m_entries[index]);
    }
    return true;
  }

  [[nodiscard]] bool overlayHitTest(
      std::size_t index, float cellLocalX, float cellLocalY, float cellWidth, float cellHeight
  ) const override {
    if (index >= m_entries.size() || m_entries[index].isDir) {
      return false;
    }
    return WallpaperTile::hitTestStarRegion(cellWidth, cellHeight, m_scale, cellLocalX, cellLocalY);
  }

  void applyOverlayHover(Node& tile, bool hovered) override {
    static_cast<WallpaperTile&>(tile).setStarHovered(hovered);
  }

  [[nodiscard]] std::string overlayTooltip(std::size_t index) const override {
    if (index >= m_entries.size() || m_entries[index].isDir) {
      return {};
    }
    return i18n::tr(
        m_choices().favorite(m_entries[index].absPath.string()) != nullptr ? "wallpaper.panel.favorite-remove"
                                                                           : "wallpaper.panel.favorite-add"
    );
  }

  [[nodiscard]] std::optional<TooltipAnchorInsets> itemTooltipAnchorInsets(
      std::size_t index, float cellWidth, float cellHeight, bool /*overlayHovered*/
  ) const override {
    if (index >= m_entries.size() || m_entries[index].isDir) {
      return std::nullopt;
    }
    return WallpaperTile::starTooltipAnchorInsets(cellWidth, cellHeight, m_scale);
  }

  void onActivate(std::size_t index) override {
    if (!m_onActivate || index >= m_entries.size()) {
      return;
    }
    m_onActivate(m_entries[index]);
  }

private:
  float m_scale;
  ThumbnailService& m_thumbnails;
  const std::vector<WallpaperEntry>& m_entries;
  std::function<const wallpaper_model::Choices&()> m_choices;
  std::string m_currentWallpaperPath;
  Renderer* m_renderer = nullptr;

  std::vector<WallpaperTile*> m_pool;
  ActivateCallback m_onActivate;
  StarCallback m_onStarToggle;
};

WallpaperPanel::WallpaperPanel(
    AppWindow& window, AppLoop& loop, ThumbnailService& thumbnails, WallpaperScanner& scanner, WallpaperClient* client,
    std::function<void()> openSettings
)
    : m_window(window), m_loop(loop), m_thumbnails(thumbnails), m_scanner(scanner), m_client(client),
      m_openSettings(std::move(openSettings)), m_randomSeed(newSeed()) {
  m_scanner.setOnComplete([this] { onScanComplete(); });
  m_thumbnailPendingSub = m_thumbnails.subscribePendingUpload([this] {
    if (m_rootLayout == nullptr) {
      return;
    }
    m_window.updateInPlace([this](Renderer& renderer) {
      if (m_thumbnails.uploadPending(renderer.textureManager()) && m_adapter != nullptr) {
        m_adapter->setRenderer(&renderer);
        m_adapter->refreshVisibleThumbnails(renderer);
      }
      syncPreview(renderer);
    });
  });
}

WallpaperPanel::~WallpaperPanel() {
  m_scanner.setOnComplete(nullptr);
  if (!m_previewPath.empty() && m_previewPx > 0) {
    m_thumbnails.release(m_previewPath, m_previewPx);
  }
}

void WallpaperPanel::dropNodes() {
  m_rootLayout = nullptr;
  m_card = nullptr;
  m_toolbar = nullptr;
  m_backButton = nullptr;
  m_monitorSelect = nullptr;
  m_filterInput = nullptr;
  m_favoriteCurrentButton = nullptr;
  m_sortButton = nullptr;
  m_grid = nullptr;
  m_previewFrame = nullptr;
  m_previewImage = nullptr;
  m_previewName = nullptr;
  m_previewFolder = nullptr;
  m_fillSelect = nullptr;
  m_sourceChips = nullptr;
  m_flattenButton = nullptr;
  m_stateGlyph = nullptr;
  m_stateTitle = nullptr;
  m_stateBody = nullptr;
  m_stateAction = nullptr;
  m_loadingBox = nullptr;
  m_spinner = nullptr;
  m_adapter.reset();
  m_gridKeyboardActive = false;
}

std::unique_ptr<Node> WallpaperPanel::build(Renderer& renderer, float width, float height) {
  // The window destroyed the previous scene before this call.
  dropNodes();
  m_building = true;
  m_scale = m_window.uiScale();
  const float scale = m_scale;
  const float control = Tokens::sizeControlM * scale;
  const auto iconButton = [&](Button** out, std::string glyph, std::string tooltip, std::function<void()> onClick) {
    return ui::button({
        .out = out,
        .glyph = std::move(glyph),
        .glyphSize = Tokens::sizeSymbol * scale,
        .variant = ButtonVariant::Ghost,
        .tooltip = std::move(tooltip),
        .minWidth = control,
        .minHeight = control,
        .padding = Tokens::spaceP8 * scale,
        .radius = Style::scaledRadius(Tokens::componentButtonRadius, scale),
        .onClick = std::move(onClick),
    });
  };

  auto root = ui::column({
      .out = &m_rootLayout,
      .align = FlexAlign::Stretch,
      .gap = Tokens::spaceP12 * scale,
      .padding = Tokens::spaceP16 * scale,
      .fillWidth = true,
      .flexGrow = 1.0F,
  });
  root->setSize(width, height);

  // Header: title and close.
  auto header = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
  header->setMinHeight(control);
  header->addChild(ui::label({
      .text = i18n::tr("wallpaper.panel.title"),
      .fontSize = Tokens::typeTitle3.size * scale,
      .fontWeight = FontWeight::SemiBold,
      .color = colorSpecFromRole(ColorRole::Label1),
  }));
  header->addChild(ui::spacer());
  header->addChild(iconButton(nullptr, "close", i18n::tr("wallpaper.panel.close"), [this] {
    (void)m_window.commands().run("window.close");
  }));
  root->addChild(std::move(header));

  // Preview card: the focused wallpaper (or the current one) with its display and fill choices.
  auto card = ui::row({.out = &m_card, .align = FlexAlign::Center, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
  card->setPadding(Tokens::spaceP12 * scale);
  card->setRadius(Style::scaledRadius(Tokens::radiusR12, scale));
  card->setFill(colorSpecFromRole(ColorRole::GlassCard));
  card->setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F * scale);
  card->addChild(ui::box({
      .out = &m_previewFrame,
      .fill = colorSpecFromRole(ColorRole::Fill1),
      .radius = Style::scaledRadius(Tokens::radiusR8, scale),
      .configure = [](Box& box) { box.setClipChildren(true); },
  }));
  m_previewFrame->setFrameSize(kPreviewWidth * scale, kPreviewHeight * scale);
  m_previewFrame->addChild(ui::image({
      .out = &m_previewImage,
      .fit = ImageFit::Cover,
      .radius = Style::scaledRadius(Tokens::radiusR8, scale),
      .participatesInLayout = false,
  }));
  m_previewImage->setFrameSize(kPreviewWidth * scale, kPreviewHeight * scale);

  auto info = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * scale, .flexGrow = 1.0F});
  info->addChild(ui::label({
      .out = &m_previewName,
      .fontSize = Tokens::typeHeadline.size * scale,
      .fontWeight = FontWeight::SemiBold,
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = 1,
  }));
  m_previewName->setEllipsize(TextEllipsize::Middle);
  info->addChild(ui::label({
      .out = &m_previewFolder,
      .fontSize = Tokens::typeFootnote.size * scale,
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 1,
  }));
  m_previewFolder->setEllipsize(TextEllipsize::Middle);
  info->addChild(ui::spacer());

  auto choiceRow = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
  choiceRow->addChild(ui::select({
      .out = &m_monitorSelect,
      .fontSize = Tokens::typeBody.size * scale,
      .controlHeight = control,
      .onSelectionChanged =
          [this](std::size_t idx, std::string_view) {
            const auto& outputs = choices().outputs;
            m_monitor = idx == 0 || idx > outputs.size() ? std::string{} : outputs[idx - 1].connector;
            m_navStack.clear();
            refreshVisibleEntries();
            resetSelection();
            rebindGrid();
            syncBackButton();
            syncBrowseChrome();
            refresh();
          },
  }));
  {
    std::vector<std::string> fillLabels;
    for (const auto mode : wire::kFillModes) {
      fillLabels.push_back(i18n::tr("settings.options.wallpaper.fill." + std::string(mode)));
    }
    choiceRow->addChild(ui::select({
        .out = &m_fillSelect,
        .options = std::move(fillLabels),
        .fontSize = Tokens::typeBody.size * scale,
        .controlHeight = control,
        .onSelectionChanged =
            [this](std::size_t idx, std::string_view) {
              if (m_client != nullptr && idx < wire::kFillModes.size()) {
                m_client->setFillMode(std::string(wire::kFillModes[idx]));
              }
            },
    }));
    m_fillSelect->setAccessible(
        {.role = AccessibleRole::Button, .name = i18n::tr("settings.schema.wallpaper.fill-mode.label"), .actionName = "press"}
    );
  }
  choiceRow->addChild(ui::spacer());
  choiceRow->addChild(ui::button({
      .out = &m_favoriteCurrentButton,
      .text = i18n::tr("wallpaper.panel.favorite"),
      .glyph = "star",
      .fontSize = Tokens::typeBody.size * scale,
      .glyphSize = Tokens::sizeSymbol * scale,
      .controlHeight = control,
      .variant = ButtonVariant::Default,
      .paddingH = Tokens::componentButtonInsetM * scale,
      .radius = Style::scaledRadius(Tokens::componentButtonRadius, scale),
      .onClick = [this] { toggleFavoriteForPath(previewWallpaperPath()); },
  }));
  info->addChild(std::move(choiceRow));
  card->addChild(std::move(info));
  root->addChild(std::move(card));

  // Toolbar: search, source chips, then the list tools at the trailing edge.
  auto toolbar = ui::row({.out = &m_toolbar, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
  toolbar->addChild(iconButton(&m_backButton, "chevron-left", i18n::tr("wallpaper.panel.navigate-up"), [this] {
    navigateUp();
  }));
  toolbar->addChild(ui::input({
      .out = &m_filterInput,
      .value = m_pendingFilterQuery,
      .placeholder = i18n::tr("wallpaper.panel.filter-placeholder"),
      .fontSize = Tokens::typeBody.size * scale,
      .controlHeight = control,
      .horizontalPadding = Tokens::spaceP12 * scale,
      .surfaceRole = ColorRole::Fill2,
      .width = kSearchWidth * scale,
      .onChange =
          [this](const std::string& text) {
            if (text == m_pendingFilterQuery) {
              return;
            }
            m_pendingFilterQuery = text;
            m_filterDebounceTimer.start(kFilterDebounceInterval, [this] {
              if (m_pendingFilterQuery == m_filterQuery) {
                return;
              }
              m_filterQuery = m_pendingFilterQuery;
              applyFilter();
              resetSelection();
              rebindGrid();
              syncBrowseChrome();
              refresh();
            });
          },
      .onKeyEvent = [this](std::uint32_t sym, std::uint32_t modifiers) { return handleKeyEvent(sym, modifiers); },
  }));
  m_filterInput->setCapsule(true);
  toolbar->addChild(ui::segmented({
      .out = &m_sourceChips,
      .options =
          std::vector<ui::SegmentedOption>{
              {.label = i18n::tr("wallpaper.panel.all")},
              {.label = i18n::tr("wallpaper.panel.favorites")},
          },
      .selectedIndex = static_cast<std::size_t>(m_favoritesOnly ? 1 : 0),
      .scale = scale,
      .compact = true,
      .onChange =
          [this](std::size_t index) {
            m_favoritesOnly = index == 1;
            refreshVisibleEntries();
            resetSelection();
            rebindGrid();
            syncBrowseChrome();
            refresh();
          },
  }));
  toolbar->addChild(ui::spacer());
  toolbar->addChild(ui::button({
      .out = &m_flattenButton,
      .glyph = "folders",
      .glyphSize = Tokens::sizeSymbol * scale,
      .variant = ButtonVariant::Ghost,
      .tooltip = i18n::tr("wallpaper.panel.subfolders"),
      .minWidth = control,
      .minHeight = control,
      .padding = Tokens::spaceP8 * scale,
      .radius = Style::scaledRadius(Tokens::componentButtonRadius, scale),
      .onClick =
          [this] {
            if (m_client == nullptr) {
              return;
            }
            m_client->setView(choices().sort, !choices().flatten);
            syncFlattenButton();
            refreshVisibleEntries();
            resetSelection();
            rebindGrid();
            syncBrowseChrome();
            refresh();
          },
  }));
  toolbar->addChild(iconButton(
      &m_sortButton, sortModeGlyph(choices().sort), i18n::tr(sortModeTooltipKey(choices().sort)),
      [this] { cycleSortMode(); }
  ));
  toolbar->addChild(iconButton(nullptr, "color-picker", i18n::tr("wallpaper.panel.choose-color"), [this] {
    applyColorWallpaper();
  }));
  toolbar->addChild(iconButton(nullptr, "refresh", i18n::tr("wallpaper.panel.refresh"), [this] {
    m_scanner.invalidate();
    refreshVisibleEntries();
    resetSelection();
    rebindGrid();
    syncBrowseChrome();
    refresh();
  }));
  root->addChild(std::move(toolbar));

  // Body: virtualized scrolling grid.
  m_adapter = std::make_unique<WallpaperGridAdapter>(
      scale, m_thumbnails, m_visibleEntries,
      [this]() -> const wallpaper_model::Choices& { return choices(); }
  );
  m_adapter->setRenderer(&renderer);
  m_adapter->setOnActivate([this](const WallpaperEntry& entry) {
    if (entry.isDir) {
      navigateInto(entry.absPath);
    } else {
      applyWallpaperFromEntry(entry);
    }
  });
  m_adapter->setOnStarToggle([this](const WallpaperEntry& entry) {
    if (!entry.isDir) {
      toggleFavoriteForPath(entry.absPath.string());
    }
  });

  root->addChild(
      ui::virtualGridView({
          .out = &m_grid,
          .contentScale = scale,
          .minCellWidth = kMinTileWidth * scale,
          .squareCells = false,
          .columnGap = Tokens::componentGridGap * scale,
          .rowGap = Tokens::componentGridGap * scale,
          .overscanRows = 2,
          .itemCursorShape = CursorShape::Pointer,
          .adapter = m_adapter.get(),
          .flexGrow = 1.0F,
          .onSelectionChanged =
              [this](std::optional<std::size_t> idx) {
                if (m_syncingGridSelectionVisual) {
                  return;
                }
                if (idx.has_value() && *idx < m_visibleEntries.size()) {
                  m_selectedVisibleIndex = *idx;
                } else {
                  m_selectedVisibleIndex = kNoVisibleSelection;
                }
                // The preview card follows the keyboard selection.
                syncBrowseChrome();
                refresh();
              },
          .configure = [](VirtualGridView& grid) { grid.setFillWidth(true); },
      })
  );
  m_grid->setCellHeight(kMinTileWidth * scale * kTileAspect);

  if (m_grid->focusArea() != nullptr) {
    m_grid->focusArea()->setOnFocusGain([this] {
      m_gridKeyboardActive = true;
      if (m_grid != nullptr && hasVisibleSelection()) {
        m_syncingGridSelectionVisual = true;
        m_grid->setSelectedIndex(m_selectedVisibleIndex);
        m_syncingGridSelectionVisual = false;
      }
    });
    m_grid->focusArea()->setOnFocusLoss([this] {
      m_gridKeyboardActive = false;
      if (m_grid != nullptr) {
        m_syncingGridSelectionVisual = true;
        m_grid->setSelectedIndex(std::nullopt);
        m_syncingGridSelectionVisual = false;
      }
    });
  }

  // One state view replaces the grid: no shell, loading (after a short delay, so fast scans never flash), an empty
  // folder, no matches, no favourites, or a missing folder.
  root->addChild(ui::column(
      {
          .out = &m_loadingBox,
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .gap = Tokens::spaceP8 * scale,
          .fillWidth = true,
          .flexGrow = 1.0F,
          .visible = false,
      },
      ui::spinner({.out = &m_spinner, .spinnerSize = Tokens::spaceP24 * scale, .spinning = false}),
      ui::glyph({
          .out = &m_stateGlyph,
          .glyph = "photo",
          .glyphSize = Tokens::spaceP32 * scale,
          .color = colorSpecFromRole(ColorRole::Label3),
      }),
      ui::label({
          .out = &m_stateTitle,
          .fontSize = Tokens::typeHeadline.size * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .textAlign = TextAlign::Center,
      }),
      ui::label({
          .out = &m_stateBody,
          .fontSize = Tokens::typeFootnote.size * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxWidth = 320.0F * scale,
          .maxLines = 3,
          .textAlign = TextAlign::Center,
      }),
      ui::button({
          .out = &m_stateAction,
          .fontSize = Tokens::typeBody.size * scale,
          .controlHeight = control,
          .variant = ButtonVariant::Default,
          .paddingH = Tokens::componentButtonInsetM * scale,
          .radius = Style::scaledRadius(Tokens::componentButtonRadius, scale),
          .visible = false,
      })
  ));

  populateMonitorChoices();
  syncFillSelect();
  syncFlattenButton();
  refreshVisibleEntries();
  rebindGrid();
  syncBackButton();
  syncBrowseChrome();
  (void)m_thumbnails.uploadPending(renderer.textureManager());
  syncPreview(renderer);
  m_building = false;

  // The scene takes focus only once the window holds it.
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (m_filterInput != nullptr && m_window.input().focusedArea() == nullptr) {
      m_window.input().setFocus(m_filterInput->inputArea());
      m_window.invalidate();
    }
  });
  return root;
}

void WallpaperPanel::refresh() {
  if (m_building) {
    return;
  }
  m_window.updateInPlace([this](Renderer& renderer) { syncPreview(renderer); });
}

void WallpaperPanel::clientChanged() {
  if (m_rootLayout == nullptr) {
    return;
  }
  if (!m_monitor.empty() && choices().selection(m_monitor).connector != m_monitor) {
    m_monitor.clear();
    m_navStack.clear();
  }
  populateMonitorChoices();
  syncFillSelect();
  syncFlattenButton();
  syncSortButtonGlyph();
  refreshVisibleEntries();
  rebindGrid();
  syncBackButton();
  syncBrowseChrome();
  refresh();
}

WallpaperClient::Link WallpaperPanel::link() const {
  return m_client != nullptr ? m_client->link() : WallpaperClient::Link::Absent;
}

const wallpaper_model::Choices& WallpaperPanel::choices() const {
  static const wallpaper_model::Choices kNone;
  return m_client != nullptr ? m_client->choices() : kNone;
}

bool WallpaperPanel::handleKey(const KeyboardEvent& event) {
  if (!event.pressed || event.preedit || m_rootLayout == nullptr) {
    return false;
  }
  InputArea* focused = m_window.input().focusedArea();

  // Down from the search field or the source chips goes into the grid.
  const bool fromToolbar = (m_filterInput != nullptr && focused == m_filterInput->inputArea())
      || (m_sourceChips != nullptr && focused == m_sourceChips->focusArea());
  if (fromToolbar && KeybindMatcher::matches(KeybindAction::Down, event.sym, event.modifiers) && m_grid != nullptr
      && m_grid->focusArea() != nullptr && !m_visibleEntries.empty()) {
    m_window.input().setFocus(m_grid->focusArea());
    if (!hasVisibleSelection()) {
      selectVisibleIndex(0);
    }
    refresh();
    return true;
  }

  if ((focused == nullptr || isDescendantOf(focused, m_grid)) && handleKeyEvent(event.sym, event.modifiers)) {
    return true;
  }

  if (event.sym == XKB_KEY_Escape) {
    (void)m_window.commands().run("window.close");
    return true;
  }
  return false;
}

void WallpaperPanel::populateMonitorChoices() {
  if (m_monitorSelect == nullptr) {
    return;
  }
  std::vector<std::string> labels{i18n::tr("wallpaper.panel.all-displays")};
  std::size_t selected = 0;
  for (const auto& output : choices().outputs) {
    if (output.connector == m_monitor) {
      selected = labels.size();
    }
    labels.push_back(output.label);
  }
  // One display: "All Displays" and the display itself are the same choice.
  m_monitorSelect->setVisible(labels.size() > 2);
  m_monitorSelect->setOptions(std::move(labels));
  m_monitorSelect->setSelectedIndexSilently(selected);
}

void WallpaperPanel::syncFillSelect() {
  if (m_fillSelect == nullptr) {
    return;
  }
  const auto it = std::ranges::find(wire::kFillModes, std::string_view(choices().fillMode));
  if (it != wire::kFillModes.end()) {
    m_fillSelect->setSelectedIndexSilently(static_cast<std::size_t>(it - wire::kFillModes.begin()));
  }
}

std::filesystem::path WallpaperPanel::rootDirectoryForSelection() const { return choices().folder(m_monitor); }

std::filesystem::path WallpaperPanel::activeDirectoryForSelection() const {
  if (!m_navStack.empty()) {
    return m_navStack.back();
  }
  return rootDirectoryForSelection();
}

std::string WallpaperPanel::currentWallpaperPathForSelection() const {
  return choices().selection(m_monitor).wallpaper;
}

void WallpaperPanel::syncBrowseChrome() {
  if (m_backButton != nullptr) {
    m_backButton->setVisible(!m_navStack.empty());
  }
  if (m_favoriteCurrentButton != nullptr) {
    const std::string path = previewWallpaperPath();
    const bool favorite = !path.empty() && choices().favorite(path) != nullptr;
    m_favoriteCurrentButton->setEnabled(!path.empty());
    m_favoriteCurrentButton->setGlyph(favorite ? "star-filled" : "star");
    m_favoriteCurrentButton->setText(i18n::tr(favorite ? "wallpaper.panel.favorited" : "wallpaper.panel.favorite"));
  }
  syncStateView();
}

std::string WallpaperPanel::previewWallpaperPath() const {
  const std::string selected = selectedWallpaperPath();
  return selected.empty() ? currentWallpaperPathForSelection() : selected;
}

void WallpaperPanel::syncFlattenButton() {
  if (m_flattenButton == nullptr) {
    return;
  }
  const bool flatten = choices().flatten;
  m_flattenButton->setVariant(flatten ? ButtonVariant::Default : ButtonVariant::Ghost);
  m_flattenButton->setAccessible({
      .role = AccessibleRole::ToggleButton,
      .name = i18n::tr("wallpaper.panel.subfolders"),
      .checked = flatten,
      .actionName = "press",
  });
}

void WallpaperPanel::syncPreview(Renderer& renderer) {
  if (m_previewImage == nullptr || m_previewFrame == nullptr) {
    return;
  }
  const std::string path = previewWallpaperPath();
  if (m_previewName != nullptr) {
    // Until the shell answers there is no "none" to claim.
    m_previewName->setText(
        !path.empty() ? wallpaper_model::displayName(path)
        : link() == WallpaperClient::Link::Ready ? i18n::tr("wallpaper.panel.none")
                                                 : std::string{}
    );
  }
  if (m_previewFolder != nullptr) {
    m_previewFolder->setText(
        path.empty() || path.starts_with(wire::kColorPrefix) ? std::string{}
                                                             : std::filesystem::path(path).parent_path().string()
    );
  }

  Color colorFill;
  const bool colorWallpaper = parseColorWallpaperPath(path, colorFill);
  m_previewFrame->setFill(colorWallpaper ? fixedColorSpec(colorFill) : colorSpecFromRole(ColorRole::Fill1));
  const std::string thumbPath = colorWallpaper ? std::string{} : path;
  const int px = static_cast<int>(std::lround(kPreviewWidth * m_scale * std::max(1.0F, renderer.renderScale())));
  if (thumbPath != m_previewPath || px != m_previewPx) {
    if (!m_previewPath.empty() && m_previewPx > 0) {
      m_thumbnails.release(m_previewPath, m_previewPx);
    }
    m_previewPath = thumbPath;
    m_previewPx = px;
    if (!m_previewPath.empty()) {
      (void)m_thumbnails.acquire(m_previewPath, m_previewPx);
    }
  }
  const TextureHandle handle =
      !m_previewPath.empty() ? m_thumbnails.peek(m_previewPath, m_previewPx) : TextureHandle{};
  if (handle.id != 0) {
    m_previewImage->setExternalTexture(renderer, handle);
    m_previewImage->setVisible(true);
  } else {
    m_previewImage->clear(renderer);
    m_previewImage->setVisible(false);
  }
}

void WallpaperPanel::syncStateView() {
  if (m_loadingBox == nullptr || m_grid == nullptr) {
    return;
  }
  const bool absent = link() == WallpaperClient::Link::Absent;
  if (m_card != nullptr) {
    m_card->setVisible(!absent);
  }
  if (m_toolbar != nullptr) {
    m_toolbar->setVisible(!absent);
  }
  const bool waiting = link() == WallpaperClient::Link::Waiting;
  const bool loading = !absent && m_scanPending && m_loadingShown;
  const bool scanning = waiting || (m_scanPending && !m_loadingShown);
  const auto dir = activeDirectoryForSelection();
  std::error_code ec;
  const bool missing = !m_favoritesOnly && !dir.empty() && !std::filesystem::is_directory(dir, ec);
  const bool empty = !m_scanPending && m_visibleEntries.empty();
  const bool showState = absent || loading || (!scanning && (missing || empty));

  m_grid->setVisible(!showState && !scanning);
  m_loadingBox->setVisible(showState);
  if (m_spinner != nullptr) {
    m_spinner->setVisible(loading);
    loading ? m_spinner->start() : m_spinner->stop();
  }
  if (!showState || loading) {
    if (m_stateGlyph != nullptr) {
      m_stateGlyph->setVisible(false);
    }
    if (m_stateTitle != nullptr) {
      m_stateTitle->setText(loading ? i18n::tr("wallpaper.panel.loading") : std::string{});
    }
    if (m_stateBody != nullptr) {
      m_stateBody->setVisible(false);
    }
    if (m_stateAction != nullptr) {
      m_stateAction->setVisible(false);
    }
    return;
  }

  std::string key;
  std::string glyph = "photo";
  std::function<void()> action;
  std::string actionKey;
  if (absent) {
    key = "no-shell";
  } else if (missing) {
    key = "missing-folder";
    glyph = "folder-off";
    actionKey = "wallpaper.panel.open-settings";
    action = [this] { m_openSettings(); };
  } else if (!m_filterQuery.empty()) {
    key = "no-matches";
    glyph = "search";
    actionKey = "wallpaper.panel.clear-search";
    action = [this] { clearSearch(); };
  } else if (m_favoritesOnly) {
    key = "no-favorites";
    glyph = "star";
  } else {
    key = "empty-folder";
    actionKey = "wallpaper.panel.open-settings";
    action = [this] { m_openSettings(); };
  }
  if (m_stateGlyph != nullptr) {
    m_stateGlyph->setGlyph(glyph);
    m_stateGlyph->setVisible(true);
  }
  if (m_stateTitle != nullptr) {
    m_stateTitle->setText(i18n::tr("wallpaper.panel.state." + key + ".title"));
  }
  if (m_stateBody != nullptr) {
    m_stateBody->setVisible(!absent);
    if (!absent) {
      m_stateBody->setText(i18n::tr("wallpaper.panel.state." + key + ".body", "folder", dir.string()));
    }
  }
  if (m_stateAction != nullptr) {
    m_stateAction->setVisible(static_cast<bool>(action));
    if (action) {
      m_stateAction->setText(i18n::tr(actionKey));
      m_stateAction->setOnClick(std::move(action));
    }
  }
}

void WallpaperPanel::clearSearch() {
  if (m_filterInput != nullptr) {
    m_filterInput->setValue("");
  }
  m_pendingFilterQuery.clear();
  m_filterQuery.clear();
  applyFilter();
  rebindGrid();
  syncBrowseChrome();
  refresh();
}

std::string WallpaperPanel::selectedWallpaperPath() const {
  if (!hasVisibleSelection()) {
    return {};
  }
  const auto& entry = m_visibleEntries[m_selectedVisibleIndex];
  if (entry.isDir) {
    return {};
  }
  return entry.absPath.string();
}

void WallpaperPanel::refreshScan() {
  const auto dir = activeDirectoryForSelection();
  if (dir.empty()) {
    m_scanPending = false;
    return;
  }
  // requestScan() returns false when a worker scan was queued; the entries
  // arrive later via onScanComplete(). A cached/fresh dir returns true.
  m_scanPending = !m_scanner.requestScan(dir, choices().flatten);
}

void WallpaperPanel::refreshVisibleEntries() {
  refreshScan();
  applyFilter();
  syncLoadingState();
}

void WallpaperPanel::onScanComplete() {
  if (m_rootLayout == nullptr) {
    return;
  }
  const auto dir = activeDirectoryForSelection();
  const bool flatten = choices().flatten;
  m_scanPending = !dir.empty() && m_scanner.scanning(dir, flatten);
  // Another folder's late result can push the shown one out of the scanner's cache.
  if (!m_scanPending && m_scanner.cached(dir, flatten) == nullptr) {
    refreshScan();
  }

  applyFilter();
  rebindGrid();
  syncBrowseChrome();
  syncLoadingState();
  refresh();
}

void WallpaperPanel::syncLoadingState() {
  if (!m_scanPending) {
    m_loadingDelayTimer.stop();
    m_loadingShown = false;
  } else if (!m_loadingShown && !m_loadingDelayTimer.active()) {
    m_loadingDelayTimer.start(kLoadingDelay, [this] {
      if (m_rootLayout == nullptr || !m_scanPending) {
        return;
      }
      m_loadingShown = true;
      syncStateView();
      refresh();
    });
  }
  syncStateView();
}

void WallpaperPanel::applyFilter() {
  const auto dir = activeDirectoryForSelection();
  const WallpaperScanResult* scan =
      (m_favoritesOnly || dir.empty()) ? nullptr : m_scanner.cached(dir, choices().flatten);
  m_visibleEntries = wallpaper_model::visibleEntries(
      choices(),
      {.folder = dir,
       .root = rootDirectoryForSelection(),
       .favoritesOnly = m_favoritesOnly,
       .filter = m_filterQuery,
       .randomSeed = m_randomSeed},
      scan
  );
  if (m_selectedVisibleIndex >= m_visibleEntries.size()) {
    resetSelection();
  }
}

void WallpaperPanel::rebindGrid(bool resetScroll) {
  if (m_grid == nullptr) {
    return;
  }
  if (m_adapter != nullptr) {
    m_adapter->setCurrentWallpaperPath(currentWallpaperPathForSelection());
  }
  m_grid->notifyDataChanged();
  if (resetScroll || m_visibleEntries.empty()) {
    m_grid->scrollView().setScrollOffset(0.0F);
  }
  if (m_visibleEntries.empty() || !hasVisibleSelection() || !m_gridKeyboardActive) {
    m_grid->setSelectedIndex(std::nullopt);
  } else {
    m_grid->setSelectedIndex(m_selectedVisibleIndex);
  }
}

void WallpaperPanel::resetSelection() { m_selectedVisibleIndex = kNoVisibleSelection; }

bool WallpaperPanel::hasVisibleSelection() const { return m_selectedVisibleIndex < m_visibleEntries.size(); }

void WallpaperPanel::toggleFavoriteForPath(const std::string& path) {
  if (m_client == nullptr || path.empty()) {
    return;
  }
  // The shell's change signal redraws the stars.
  if (choices().favorite(path) != nullptr) {
    m_client->removeFavorite(path);
  } else {
    m_client->addFavorite(m_monitor, path);
  }
}

void WallpaperPanel::selectVisibleIndex(std::size_t index) {
  if (index >= m_visibleEntries.size()) {
    return;
  }

  m_selectedVisibleIndex = index;
  if (m_grid != nullptr) {
    m_grid->setSelectedIndex(index);
    m_grid->scrollToIndex(index);
  }
  syncBrowseChrome();
  refresh();
}

void WallpaperPanel::activateSelectedEntry() {
  if (!hasVisibleSelection()) {
    return;
  }

  const auto& entry = m_visibleEntries[m_selectedVisibleIndex];
  if (entry.isDir) {
    navigateInto(entry.absPath);
  } else {
    applyWallpaperFromEntry(entry);
  }
}

bool WallpaperPanel::handleKeyEvent(std::uint32_t sym, std::uint32_t modifiers) {
  if (m_visibleEntries.empty()) {
    return false;
  }

  const std::size_t columns = m_grid != nullptr ? std::max<std::size_t>(1, m_grid->layoutColumns()) : 1;

  // F toggles the favourite of the selected wallpaper (the star is pointer-only otherwise).
  if ((sym == XKB_KEY_f || sym == XKB_KEY_F) && (modifiers & ~KeyMod::Shift) == 0 && hasVisibleSelection()
      && !m_visibleEntries[m_selectedVisibleIndex].isDir) {
    toggleFavoriteForPath(m_visibleEntries[m_selectedVisibleIndex].absPath.string());
    return true;
  }

  if (KeybindMatcher::matches(KeybindAction::Left, sym, modifiers)) {
    if (!hasVisibleSelection()) {
      return true;
    }
    if (m_selectedVisibleIndex > 0) {
      selectVisibleIndex(m_selectedVisibleIndex - 1);
    }
    return true;
  }

  if (KeybindMatcher::matches(KeybindAction::Right, sym, modifiers)) {
    if (!hasVisibleSelection()) {
      selectVisibleIndex(0);
    } else if (m_selectedVisibleIndex + 1 < m_visibleEntries.size()) {
      selectVisibleIndex(m_selectedVisibleIndex + 1);
    }
    return true;
  }

  if (KeybindMatcher::matches(KeybindAction::Up, sym, modifiers)) {
    if (!hasVisibleSelection()) {
      selectVisibleIndex(0);
    } else if (m_selectedVisibleIndex >= columns) {
      selectVisibleIndex(m_selectedVisibleIndex - columns);
    }
    return true;
  }

  if (KeybindMatcher::matches(KeybindAction::Down, sym, modifiers)) {
    if (!hasVisibleSelection()) {
      selectVisibleIndex(0);
    } else {
      const std::size_t nextIndex = m_selectedVisibleIndex + columns;
      if (nextIndex < m_visibleEntries.size()) {
        selectVisibleIndex(nextIndex);
      }
    }
    return true;
  }

  if (KeybindMatcher::matches(KeybindAction::Validate, sym, modifiers)) {
    activateSelectedEntry();
    return true;
  }

  return false;
}

void WallpaperPanel::syncBackButton() {
  if (m_backButton == nullptr) {
    return;
  }
  const bool canNavigateUp = !m_navStack.empty();
  m_backButton->setEnabled(canNavigateUp);
  m_backButton->setVisible(canNavigateUp);
}

void WallpaperPanel::navigateInto(const std::filesystem::path& dir) {
  // `dir` points into m_visibleEntries, which the refresh replaces.
  m_navStack.emplace_back(dir);
  refreshVisibleEntries();
  resetSelection();
  rebindGrid(true);
  syncBackButton();
  syncBrowseChrome();
  refresh();
}

void WallpaperPanel::navigateUp() {
  if (m_navStack.empty()) {
    return;
  }
  m_navStack.pop_back();
  refreshVisibleEntries();
  resetSelection();
  rebindGrid(true);
  syncBackButton();
  syncBrowseChrome();
  refresh();
}

void WallpaperPanel::syncSortButtonGlyph() {
  if (m_sortButton == nullptr) {
    return;
  }
  const SortMode mode = choices().sort;
  m_sortButton->setGlyph(sortModeGlyph(mode));
  m_sortButton->setTooltip(i18n::tr(sortModeTooltipKey(mode)));

  if (!m_sortButton->hovered() || m_window.surface() == nullptr) {
    return;
  }
  InputArea* area = m_sortButton->inputArea();
  if (area == nullptr || !area->hasTooltip()) {
    return;
  }
  Toplevel& surface = *m_window.surface();
  const auto margin = static_cast<float>(surface.margin());
  TooltipManager::instance().onHoverChange(
      area, &surface, m_loop.display().outputForSurface(surface), margin, margin
  );
}

void WallpaperPanel::cycleSortMode() {
  if (m_client == nullptr) {
    return;
  }
  const SortMode next = wallpaper_model::nextSortMode(choices().sort);
  if (next == SortMode::Random) {
    m_randomSeed = newSeed();
  }
  m_client->setView(next, choices().flatten);
  syncSortButtonGlyph();
  applyFilter();
  rebindGrid();
  refresh();
}

void WallpaperPanel::applyWallpaperFromEntry(const WallpaperEntry& entry) {
  if (entry.isDir || m_client == nullptr) {
    return;
  }
  m_client->apply(m_monitor, entry.absPath.string(), true);
}

void WallpaperPanel::applyColorWallpaper() {
  if (m_client == nullptr) {
    return;
  }

  Color fill;
  const std::optional<Color> initial =
      tryParseHexColor(choices().selection(m_monitor).fillColor, fill) ? std::optional<Color>(fill) : m_lastColor;

  const auto cancel = [this] { m_window.dismissSheet(); };
  m_window.presentSheet(
      [this, initial, cancel](float scale) -> std::unique_ptr<Node> {
        const float padding = Tokens::spaceP12 * scale;
        const float width = ColorPickerSheet::preferredDialogWidth(scale);
        auto sheet = std::make_unique<ColorPickerSheet>(scale);
        sheet->setTitle(i18n::tr("wallpaper.panel.color-title"));
        sheet->colorPicker()->setColor(initial.value_or(colorForRole(ColorRole::Accent)));
        sheet->setPickerColumnWidth(width - 2.0F * padding);
        // Deferred: the sheet's own button is still running when these are called.
        sheet->setOnCancel([this, cancel] { DeferredCall::callLaterIfAlive(m_alive, cancel); });
        sheet->setOnApply([this](const Color& picked) {
          Color rgb = picked;
          rgb.a = 1.0F;
          DeferredCall::callLaterIfAlive(m_alive, [this, rgb] {
            m_window.dismissSheet();
            m_lastColor = rgb;
            m_client->apply(m_monitor, colorWallpaperPath(rgb), false);
            kLog.info("applied color wallpaper {}", colorWallpaperPath(rgb));
          });
        });
        m_window.input().setFocus(sheet->initialFocusArea());
        auto box = ui::column({.align = FlexAlign::Stretch, .padding = padding, .width = width});
        box->addChild(std::move(sheet));
        return box;
      },
      cancel
  );
}
