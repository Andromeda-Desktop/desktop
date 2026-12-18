#include "shell/shelf/shelf_panel.h"

#include "compositors/andromeda/andromeda_runtime.h"
#include "config/config_service.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/file_model.h"
#include "core/input/input_codes.h"
#include "core/input/key_symbols.h"
#include "dbus/preview/quick_look_client.h"
#include "net/uri.h"
#include "net/url_open.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "shell/dock/dock.h"
#include "shell/osd/toast_overlay.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/files/file_format.h"
#include "ui/files/file_icon.h"
#include "ui/controls/label.h"
#include "ui/controls/segmented.h"
#include "ui/style.h"
#include "wayland/drag_icon_surface.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <utility>
#include <glib.h>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    constexpr auto kMaxPreviews = 16U;
    constexpr int kPixels = 128;
    constexpr std::string_view kExpandedContext = "browse";
    constexpr std::string_view kCompactContext = "compact";
    constexpr auto kPlaceNames = std::array{"Home", "Downloads", "Recent", "Screenshots"};
    constexpr auto kPlaceGlyphs = std::array{"home", "download", "clock", "photo"};
    float expandedHeight() {
      return Tokens::componentShelfPanelHeight + 2.0F * (Tokens::componentShelfCellHeight + Tokens::spaceP4);
    }
    std::string displayPath(const fs::path& path, bool abbreviateHome = true) {
      const fs::path home(g_get_home_dir());
      const auto relative = path.lexically_relative(home);
      auto caption = path;
      if (abbreviateHome && !relative.empty() && *relative.begin() != "..") {
        caption = relative == "." ? fs::path("~") : fs::path("~") / relative;
      }
      auto* label = g_filename_display_name(caption.c_str());
      std::string out(label);
      g_free(label);
      return out;
    }

    struct Tile final : Node {
      fs::path binding;
      Box* highlight = nullptr;
      Box* previewWell = nullptr;
      Label* name = nullptr;
      Label* where = nullptr;
      FileIcon* art = nullptr;
      std::shared_ptr<const FileInfo> boundArt;
      Glyph* file = nullptr;
      Glyph* remove = nullptr;
      Image* photo = nullptr;
    };
  }

  class ShelfPanel::Adapter final : public VirtualGridAdapter {
  public:
    Adapter(ShelfPanel& panel, bool held) : owner(panel), tray(held) {}
    const Paths& paths() const { return tray ? owner.m_held : owner.m_listing.paths; }
    std::size_t itemCount() const override { return paths().size(); }
    std::unique_ptr<Node> createTile() override {
      auto cell = std::make_unique<Tile>();
      const float s = owner.contentScale();
      const bool expandedTile = !tray && owner.m_expanded;
      cell->addChild(ui::box({.out = &cell->highlight, .radius = Style::scaledRadius(Tokens::radiusR12, s)}));
      cell->addChild(ui::glyph({.out = &cell->file, .glyph = "file",
                                .glyphSize = (expandedTile ? Tokens::componentShelfBrowseIcon : Tokens::componentShelfFileGlyph) * s,
                                .color = colorSpecFromRole(ColorRole::AccentText)}));
      if (expandedTile) {
        cell->addChild(ui::box({.out = &cell->previewWell, .fill = colorSpecFromRole(ColorRole::Fill2),
                                 .radius = Style::scaledRadius(Tokens::radiusR8, s)}));
        auto art = std::make_unique<FileIcon>(Tokens::componentShelfBrowseIcon * s);
        cell->art = art.get();
        cell->addChild(std::move(art));
        cell->art->setVisible(false);
      }
      cell->addChild(ui::image({.out = &cell->photo, .fit = ImageFit::Contain, .radius = Style::scaledRadius(Tokens::radiusR8, s)}));
      cell->addChild(ui::label({.out = &cell->name, .fontSize = Tokens::typeCaption.size * s,
                                .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
      if (expandedTile) {
        cell->name->setTextAlign(TextAlign::Center);
        cell->addChild(ui::label({.out = &cell->where, .fontSize = Tokens::typeCaption.size * s,
                                  .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                                  .ellipsize = TextEllipsize::Start}));
        cell->where->setTextAlign(TextAlign::Center);
      }
      cell->addChild(ui::glyph({.out = &cell->remove, .glyph = "circle-x-filled", .glyphSize = Tokens::sizeSymbol * s,
                                .color = colorSpecFromRole(ColorRole::Label1), .visible = false}));
      return cell;
    }
    void bindTile(Node& tile, std::size_t i, bool selected, bool hover) override {
      auto& cell = static_cast<Tile&>(tile);
      const auto& path = paths()[i];
      const auto name = tray ? path.filename().string() : owner.m_listing.name(i);
      const float s = owner.contentScale();
      const float w = tile.width(), h = tile.height();
      const bool expandedTile = cell.where != nullptr;
      const bool showLocation = expandedTile && (owner.m_searchIndexed || owner.m_browseDirectory.empty());
      const auto info = expandedTile && i < owner.m_listing.infos.size() ? owner.m_listing.infos[i] : nullptr;
      const float side = std::max(1.0F, std::min(Tokens::componentShelfThumb * s, w - Tokens::spaceP8 * s));
      const float x = (w - side) * 0.5F;
      const float cardInset = Tokens::spaceP8 * s;
      const float previewWidth = std::max(1.0F, w - 2.0F * cardInset);
      const float previewHeight = std::max(1.0F, std::min(Tokens::componentShelfThumb * s, h - scaledTextHeight(s)));
      const float previewContentSize = std::min(previewWidth, previewHeight);
      if (expandedTile) {
        cell.previewWell->setSize(previewWidth, previewHeight);
        cell.previewWell->setPosition(cardInset, cardInset);
        cell.art->setPosition((w - Tokens::componentShelfBrowseIcon * s) * 0.5F, cardInset + (previewHeight - Tokens::componentShelfBrowseIcon * s) * 0.5F);
      }
      cell.highlight->setSize(w, h);
      cell.highlight->setFill(colorSpecFromRole(ColorRole::Accent,
          selected ? Tokens::componentShelfCellSelected : (hover ? Tokens::componentShelfCellHover : 0.0F)));
      if (expandedTile && !selected && !hover) cell.highlight->setFill(colorSpecFromRole(ColorRole::Fill1));
      cell.highlight->setBorder(colorSpecFromRole(expandedTile && !selected ? ColorRole::Stroke : ColorRole::Accent,
          selected ? Tokens::componentShelfCellSelectedBorder : (expandedTile ? 1.0F : 0.0F)), s);
      cell.file->setSize(side, side);
      cell.file->setPosition(x, expandedTile ? cardInset + (previewHeight - side) * 0.5F : Tokens::spaceP8 * s);
      cell.photo->setSize(expandedTile ? previewContentSize : side, expandedTile ? previewContentSize : side);
      cell.photo->setPosition(expandedTile ? (w - previewContentSize) * 0.5F : x,
                             expandedTile ? cardInset + (previewHeight - previewContentSize) * 0.5F : Tokens::spaceP8 * s);
      cell.file->setGlyph(!tray && owner.m_listing.isDirectory(i) ? "folder" : "file");
      if (cell.binding != path) {
        cell.binding = path;
        cell.boundArt.reset();
        if (cell.art != nullptr) cell.art->setVisible(false);
        cell.photo->setVisible(false);
        cell.file->setVisible(true);
        // A pooled cell may have been halfway through another tile's spring.
        if (tray) {
          auto* motion = cell.animationManager();
          if (motion) motion->cancelForOwner(&cell);
          cell.setTranslation(0.0F, 0.0F);
          if (motion && owner.m_reflow) {
            const auto previous = owner.m_previous.find(path);
            const bool inserting = previous == owner.m_previous.end();
            const float dx = inserting ? 0.0F : previous->second.first - cell.x();
            const float dy = inserting ? Tokens::spaceP24 * s : previous->second.second - cell.y();
            cell.setTranslation(dx, dy);
            motion->animateSpatial(1.0F, 0.0F, Style::spring(Tokens::springMove),
                [node = &cell, dx, dy](float t) { node->setTranslation(dx * t, dy * t); }, {}, &cell);
          }
        }
      }
      cell.name->setText(name);
      if (expandedTile) {
        const float textX = Tokens::spaceP4 * s;
        const float textW = std::max(1.0F, w - 2.0F * textX);
        cell.name->setMinWidth(textW);
        cell.name->setMaxWidth(textW);
        cell.name->setPosition(textX, h - (2.0F * Tokens::spaceP20 - Tokens::spaceP4) * s);
        cell.where->setMinWidth(textW);
        cell.where->setMaxWidth(textW);
        cell.where->setText(showLocation ? displayPath(path.parent_path()) : info ? fileKindLabel(*info) : std::string{});
        cell.where->setPosition(textX, h - Tokens::spaceP20 * s);
      } else {
        cell.name->setMaxWidth(std::max(1.0F, w - Tokens::spaceP8 * s));
        cell.name->setPosition(Tokens::spaceP4 * s, h - Tokens::spaceP24 * s);
      }
      cell.remove->setSize(Tokens::sizeControlS * s, Tokens::sizeControlS * s);
      cell.remove->setPosition(w - Tokens::sizeControlS * s, 0);
      cell.remove->setVisible(tray && hover);
      tile.setAccessible({.role = AccessibleRole::ListItem, .name = showLocation ? name + ", " + displayPath(path.parent_path(), false) : name,
                          .actionName = "Open"});
      // Scroll and hover rebind pooled tiles outside the panel's layout pass.
      if (owner.m_open && !std::exchange(owner.m_queued, true)) {
        DeferredCall::callLaterIfAlive(owner.m_alive, [this] {
          owner.m_queued = false;
          if (owner.m_open) PanelManager::instance().requestUpdateOnly();
        });
      }
    }
    std::unique_ptr<Node> createSectionHeader() override {
      return ui::label({.fontSize = owner.scaled(Tokens::typeCaption.size),
                        .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1});
    }
    void bindSectionHeader(Node& node, std::size_t i, float width, float) override {
      auto& label = static_cast<Label&>(node);
      label.setMaxWidth(width);
      label.setText(owner.m_listing.groups.at(i));
    }
    bool overlayHitTest(std::size_t, float x, float y, float w, float) const override {
      return tray && x >= w - owner.scaled(Tokens::sizeControlS) && y < owner.scaled(Tokens::sizeControlS);
    }
    std::string overlayTooltip(std::size_t) const override { return "Remove from Shelf"; }
    std::string itemTooltip(std::size_t i) const override {
      if (i >= paths().size()) return {};
      if (!tray && owner.m_expanded) return displayPath(paths()[i], false);
      return tray ? paths()[i].filename().string() : owner.m_listing.name(i);
    }
    bool onPointerPress(std::size_t i, float x, float y, float w, float h) override {
      remove = overlayHitTest(i, x, y, w, h);
      if (remove) owner.m_press.reset();
      pressed = paths()[i];
      parked = tray ? owner.m_ids[i] : 0;
      owner.choose(tray, i, false);
      return true;
    }
    bool onPointerDrag(std::optional<std::size_t>, float, float, float, float) override {
      if (remove) onPointerCancel();
      return false;
    }
    void onPointerCancel() override { pressed.clear(); remove = false; }
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> i) override {
      const bool valid = i && *i < paths().size() && paths()[*i] == pressed && !owner.m_transfer &&
                         (!tray || owner.m_ids[*i] == parked);
      pressed.clear();
      if (!valid) return {};
      if (!remove) return {.activateIndex = i};
      DeferredCall::callLaterIfAlive(owner.m_alive, [this, id = parked] { owner.m_store.remove({id}); });
      return {};
    }
    void onActivate(std::size_t i) override {
      if (i >= paths().size()) return;
      if (!tray && owner.m_listing.isDirectory(i)) owner.goBrowse(paths()[i]);
      else owner.open(paths()[i]);
    }
  private:
    static float scaledTextHeight(float s) { return (2.0F * Tokens::spaceP24) * s; }
    ShelfPanel& owner;
    bool tray, remove = false;
    Id parked = 0;
    fs::path pressed;
  };

  ShelfPanel::ShelfPanel(ShellWaylandConnection& connection, ConfigService& config, RenderContext& context, Dock& dock,
                         ToastOverlay& toast, ThumbnailService& thumbnails, SessionBus* bus)
      : m_wayland(connection), m_config(config), m_dock(dock), m_thumbnails(thumbnails), m_manager(bus),
        m_preview(bus ? std::make_unique<QuickLookClient>(*bus) : nullptr), m_toast(toast),
        m_store([this](auto text, auto undo) { m_undoReceipt = m_toast.show(std::move(text), std::move(undo)); },
                [this] { changed(); }), m_edge(m_store, connection, config, context, dock),
        m_parked(std::make_unique<Adapter>(*this, true)), m_results(std::make_unique<Adapter>(*this, false)) {}

  ShelfPanel::~ShelfPanel() {
    m_alive.reset();
    m_wayland.setShelfDragCallback({});
    m_dock.setShelf(nullptr, {});
    onClose();
    m_icon.reset();
  }

  void ShelfPanel::start(DirectoryWatcher& dirs) {
    m_dirs = &dirs;
    m_wayland.setShelfDragCallback([this](const auto& event) { onDrag(event); });
    m_dock.setShelf(&m_store, [this, alive = std::weak_ptr(m_alive)] {
      if (!alive.expired()) DeferredCall::callLaterIfAlive(m_alive, [this] { m_edge.sync(); });
    });
    m_store.start(dirs);
  }

  void ShelfPanel::lock(bool locked) {
    m_store.setLocked(locked);
    if (locked) {
      invalidateSearch();
      m_browseResume.reset();
      m_transition.reset();
      m_undoReceipt = 0;
      if (m_transfer) m_transfer->ids.clear();
      m_last = {};
      m_browseLocations = {};
      m_compactView.reset();
      if (m_open) PanelManager::instance().closePanelById("shelf");
    } else {
      m_store.validate();
    }
    changed();
  }

  void ShelfPanel::changed() {
    m_dock.shelfChanged();
    m_edge.sync();
    if (m_open && m_store.enabled()) {
      syncHeld(true);
      PanelManager::instance().requestLayout();
    }
  }

  float ShelfPanel::preferredWidth() const {
    const float compact = scaled(Tokens::componentShelfPanelWidth);
    if (pendingOpenContext() != kExpandedContext) return compact;
    return m_browseBounds ? std::clamp(m_browseBounds->first - 2.0F * Style::spaceSm, 1.0F, 2.0F * compact)
                          : 2.0F * compact;
  }
  float ShelfPanel::preferredHeight() const {
    if (pendingOpenContext() != kExpandedContext) return scaled(Tokens::componentShelfPanelHeight);
    const float expanded = scaled(expandedHeight());
    return m_browseBounds ? std::clamp(m_browseBounds->second - 2.0F * Style::spaceSm, 1.0F, expanded)
                          : expanded;
  }

  bool ShelfPanel::fillsWidth() const noexcept {
    return pendingOpenContext() == kExpandedContext && m_browseBounds &&
           m_browseBounds->first < 2.0F * scaled(Tokens::componentShelfPanelWidth) + 2.0F * Style::spaceSm;
  }

  bool ShelfPanel::fillsHeight() const noexcept {
    // The no-sheet reopen must use the compositor's assigned work area on short outputs too.
    return pendingOpenContext() == kExpandedContext &&
           (!m_browseBounds || m_browseBounds->second < scaled(expandedHeight()) + 2.0F * Style::spaceSm);
  }

  std::optional<Panel::CardSlotSize> ShelfPanel::modeCardSlotSize() const {
    if (pendingOpenContext() == kExpandedContext) return std::nullopt;
    return CardSlotSize{scaled(2.0F * Tokens::componentShelfPanelWidth), scaled(expandedHeight())};
  }

  void ShelfPanel::create() {
    m_expanded = pendingOpenContext() == kExpandedContext;
    m_browseRail = false;
    m_recentScopeLabel.reset();
    m_browseWidth = 0.0F;
    m_searchHeaderModeWidth = 0.0F;
    const float s = contentScale();
    auto body = ui::column({.out = &m_layout, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s,
                            .padding = Tokens::spaceP12 * s, .fillWidth = true, .fillHeight = true});
    const auto onSearchChange = [this](const std::string& query) {
      m_query = query;
      invalidateSearch();
      if (m_expanded && m_searchIndexed) {
        requestIndexed();
      } else {
        m_search.start(std::chrono::milliseconds(120), [this] { requestList(); });
      }
    };
    m_browseTitle = nullptr;
    m_searchPill = nullptr;
    auto makeExpand = [&] {
      return ui::button({.out = &m_expand, .text = m_expanded ? "Collapse" : "Browse in Shelf",
                         .glyph = m_expanded ? "arrows-minimize" : "arrows-maximize",
                         .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                         .variant = ButtonVariant::Tonal,
                         .tooltip = m_expanded ? std::optional<std::string>("Collapse Shelf (Esc)") : std::nullopt,
                         .onClick = [this] { setExpanded(!m_expanded); }});
    };
    if (m_expanded) {
      auto heading = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true});
      heading->addChild(ui::label({.out = &m_browseTitle, .text = "Shelf", .fontSize = Tokens::typeBody.size * s,
                                   .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      heading->addChild(ui::spacer());
      auto pill = ui::searchCapsule({.out = &m_input, .placeholder = "Search Shelf", .scale = s,
                                     .clearButton = true, .onChange = onSearchChange});
      m_input->accessibleState().name = "Search Shelf files";
      m_searchPill = pill.get();
      heading->addChild(std::move(pill));
      heading->addChild(makeExpand());
      body->addChild(std::move(heading));
    }
    auto row = ui::row({.out = &m_header, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true});
    row->addChild(ui::label({.text = m_expanded ? "Held files" : "Shelf", .fontSize = Tokens::typeBody.size * s, .color = colorSpecFromRole(ColorRole::Label1)}));
    row->addChild(ui::button({.out = &m_bundle, .text = "Drag all", .glyph = "stack-2", .fontSize = Tokens::typeBody.size * s,
                             .controlHeight = Tokens::componentButtonHeightM * s, .variant = ButtonVariant::Tonal, .tooltip = "Drag all parked files"}));
    row->addChild(ui::spacer());
    row->addChild(ui::button({.text = "Clear", .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .onClick = [this] { m_store.remove(m_ids); }}));
    if (!m_expanded) body->addChild(std::move(row));
    auto grid = [&](bool held) {
      return ui::virtualGridView({
          .out = held ? &m_tray : &m_grid, .contentScale = s,
          .columns = !held && m_expanded ? 0U : 4U, .minCellWidth = Tokens::componentShelfBrowseTileWidth * s,
          .cellHeight = (!held && m_expanded ? Tokens::componentShelfBrowseTileHeight : Tokens::componentShelfCellHeight) * s,
          .squareCells = held || !m_expanded,
          .columnGap = Tokens::spaceP4 * s, .rowGap = Tokens::spaceP4 * s, .overscanRows = 0,
          .adapter = held ? m_parked.get() : m_results.get(), .flexGrow = held ? 0 : 1,
          .configure = [held, s](VirtualGridView& view) {
            view.setFillWidth(true);
            view.focusArea()->setFocusable(true);
            if (held) {
              // The grid measures from constraints (not a size assigned before
              // layout). Reserve one scrollable tray row ahead of the tabs.
              const float row = Tokens::componentShelfCellHeight * s;
              view.setMinHeight(row);
              view.setMaxHeight(row);
            }
          },
      });
    };
    if (!m_expanded) body->addChild(grid(true));
    body->addChild(ui::segmented({
        .out = &m_tabs, .options = std::vector<ui::SegmentedOption>{{"Recent"}, {"Downloads"}, {"Screenshots"}},
        .fontSize = Tokens::typeBody.size * s, .scale = s, .equalSegmentWidths = true,
        .onChange = [this](std::size_t index) { if (index != std::size_t(m_tab)) select(static_cast<Tab>(index)); },
    }));
    auto path = ui::row({.out = &m_pathRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fillWidth = true});
    path->addChild(ui::button({.out = &m_back, .glyph = "arrow-left", .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .tooltip = "Back (Alt+Left)",
                              .onClick = [this] { browseBack(); }}));
    path->addChild(ui::button({.out = &m_parent, .glyph = "arrow-up", .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .tooltip = "Parent folder (Alt+Up)",
                              .onClick = [this] { goBrowse(m_browseDirectory.parent_path()); }}));
    path->addChild(ui::button({.out = &m_placesMenu, .text = "Places", .glyph = "folders",
                              .fontSize = Tokens::typeCaption.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Tonal, .onClick = [this] { openPlacesMenu(); }}));
    path->addChild(ui::row({.out = &m_crumbs, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s,
                            .clipChildren = true, .flexGrow = 1}));
    m_pathRow->setVisible(m_expanded);
    if (!m_expanded) body->addChild(std::move(path));
    if (!m_expanded) {
      body->addChild(ui::input({
          .out = &m_input, .placeholder = "Search files", .fontSize = Tokens::typeBody.size * s,
          .controlHeight = Tokens::componentFieldHeight * s, .clearButtonEnabled = true,
          .onChange = onSearchChange,
      }));
    }
    auto scope = ui::row({.out = &m_scopeRow, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true});
    scope->addChild(ui::segmented({.out = &m_scopeControl,
                                  .options = std::vector<ui::SegmentedOption>{{"This location"}, {"This PC"}},
                                  .fontSize = Tokens::typeCaption.size * s, .scale = s,
                                  .compact = true,
                                  .onChange = [this](std::size_t i) { setSearchScope(i == 1); },
                                  .configure = [](Segmented& control) {
                                    control.setOptionTooltip(1, "Search names and contents in indexed locations only");
                                  }}));
    scope->addChild(ui::label({.out = &m_scopeNote, .text = "Indexed locations only",
                              .fontSize = Tokens::typeCaption.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                              .maxLines = 1, .flexGrow = 1.0F, .visible = false}));
    m_scopeRow->setVisible(m_expanded);
    if (!m_expanded) body->addChild(std::move(scope));

    if (!m_expanded) {
      m_placesRail = nullptr;
      m_retryIndex = nullptr;
      m_resultsTitle = nullptr;
      m_resultsCount = nullptr;
      body->addChild(ui::label({.out = &m_status, .fontSize = Tokens::typeBody.size * s,
                               .color = colorSpecFromRole(ColorRole::Label2)}));
      body->addChild(grid(false));
    } else {
      auto content = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .fillWidth = true, .flexGrow = 1});
      auto places = ui::column({.out = &m_placesRail, .align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s,
                                .padding = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Fill1),
                                .radius = Style::scaledRadius(Tokens::radiusR12, s), .minWidth = Tokens::componentShelfRailWidth * s,
                                .maxWidth = Tokens::componentShelfRailWidth * s, .visible = false});
      places->addChild(ui::label({.text = "Places", .fontSize = Tokens::typeCaption.size * s,
                                 .color = colorSpecFromRole(ColorRole::Label2)}));
      for (std::size_t i = 0; i < kPlaceNames.size(); ++i) {
        places->addChild(ui::button({.out = &m_placeButtons[i], .text = kPlaceNames[i], .glyph = kPlaceGlyphs[i],
                                     .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                     .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost,
                                     .onClick = [this, i] { choosePlace(i); }}));
      }
      content->addChild(std::move(places));
      auto results = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1});
      results->addChild(std::move(path));
      results->addChild(std::move(scope));
      auto summary = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true});
      summary->addChild(ui::label({.out = &m_resultsTitle, .fontSize = Tokens::typeTitle3.size * s,
                                    .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1,
                                    .ellipsize = TextEllipsize::End, .flexGrow = 1}));
      summary->addChild(ui::label({.out = &m_resultsCount, .fontSize = Tokens::typeCaption.size * s,
                                    .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .visible = false}));
      results->addChild(std::move(summary));
      results->addChild(ui::label({.out = &m_status, .fontSize = Tokens::typeBody.size * s, .color = colorSpecFromRole(ColorRole::Label2)}));
      results->addChild(ui::button({.out = &m_retryIndex, .text = "Retry indexed search", .glyph = "refresh",
                                    .fontSize = Tokens::typeCaption.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                    .variant = ButtonVariant::Ghost, .visible = false,
                                    .onClick = [this] { requestIndexed(); }}));
      results->addChild(grid(false));
      content->addChild(std::move(results));
      body->addChild(std::move(content));
      body->addChild(std::move(row));
      body->addChild(grid(true));
    }
    auto footer = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fillWidth = true});
    if (!m_expanded) footer->addChild(makeExpand());
    footer->addChild(ui::spacer());
    footer->addChild(ui::button({.out = &m_more, .text = "Open in Files", .glyph = "external-link",
                                .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                .variant = ButtonVariant::Ghost, .onClick = [this] { showAll(); }}));
    body->addChild(std::move(footer));
    setRoot(std::move(body));
  }

  void ShelfPanel::onOpen(std::string_view context) {
    if (!m_store.enabled()) {
      DeferredCall::callLaterIfAlive(m_alive, [] { PanelManager::instance().closePanelById("shelf"); });
      return;
    }
    if (m_open) {
      if (context == "downloads") select(Tab::Downloads);
      return;
    }
    m_open = true;
    m_searchIndexed = false;
    auto transition = std::exchange(m_transition, std::nullopt);
    m_press.reset();
    m_store.validate();
    m_inTray = !m_store.files().entries().empty();
    m_selectedIndex = 0;
    syncHeld();
    if (transition && m_expanded && context == kExpandedContext) {
      m_tab = transition->tab;
      m_query = std::move(transition->query);
      m_input->setValue(m_query);
      m_searchIndexed = transition->indexed;
      goBrowse(m_browseLocations[static_cast<std::size_t>(m_tab)].value_or(
          folder(m_tab, m_config.config().shell.screenshot.directory)), false, false);
    } else if (transition && !m_expanded && context == kCompactContext && m_compactView) {
      auto previous = std::move(*m_compactView);
      m_compactView.reset();
      m_tab = previous.tab;
      m_tabs->setSelectedIndex(static_cast<std::size_t>(m_tab));
      m_query = std::move(previous.query);
      m_input->setValue(m_query);
      display(std::move(previous.listing));
      choose(previous.inTray && !m_ids.empty(), previous.index, false);
      m_grid->scrollView().setScrollOffset(previous.offset);
      syncBrowseChrome();
      requestList();
    } else {
      syncBrowseChrome();
      select(context == "downloads" ? Tab::Downloads : Tab::Recent);
    }
    m_pending = m_thumbnails.subscribePendingUpload([this] {
      if (m_open) PanelManager::instance().requestUpdateOnly();
    });
    m_target = PanelManager::instance().wlSurface();
    if (auto* dnd = m_wayland.dragAndDrop(); dnd && m_target) {
      dnd->setTarget(m_target, {
          .motion = [this](float x, float y) {
            if (m_tray->visible() && m_tray->containsScene(x, y)) m_tray->scrollView().dragHover(m_hover, x, y);
            else if (m_grid->containsScene(x, y)) m_grid->scrollView().dragHover(m_hover, x, y);
            else m_hover.reset();
            return m_store.canReceive() ? DragAndDrop::Copy : DragAndDrop::None;
          },
          .leave = [this] { m_hover.reset(); },
      });
      auto receiver = m_store.receiver([](float, float) { return true; });
      receiver.released = [this] { m_hover.reset(); };
      dnd->setReceiver(m_target, std::move(receiver));
    }
  }

  void ShelfPanel::onClose() {
    m_open = false;
    m_expanded = false;
    m_transitionPending = false;
    m_expandRequest.cancel();
    m_searchIndexed = false;
    m_browseView.reset();
    m_browseDirectory.clear();
    if (!m_transition) {
      m_compactView.reset();
      m_compactAnchor.reset();
      m_backHistory.clear();
      m_browseResume.reset();
      m_browseBounds.reset();
    }
    invalidateSearch();
    m_hover.reset();
    m_pending.disconnect();
    if (auto* dnd = m_wayland.dragAndDrop(); dnd && m_target) dnd->clearTarget(m_target);
    m_target = nullptr;
    m_press.reset();
    releaseImages();
  }

  bool ShelfPanel::isContextActive(std::string_view context) const {
    if (context == kExpandedContext) return m_expanded;
    if (context == kCompactContext) return !m_expanded;
    return context.empty() || (context == "downloads" ? m_tab == Tab::Downloads : m_tab == Tab::Recent);
  }

  InputArea* ShelfPanel::initialFocusArea() const {
    if (!m_open) return nullptr;
    return m_inTray ? m_tray->focusArea() : m_grid->focusArea();
  }

  void ShelfPanel::syncHeld(bool animate) {
    auto next = m_store.files().ids();
    if (animate && m_ids == next) return;
    m_previous.clear();
    m_reflow = animate;
    if (m_reflow) {
      for (std::size_t i = 0; i < m_held.size(); ++i) {
        if (auto* tile = m_tray->nodeForIndex(i)) {
          m_previous.emplace(m_held[i], std::pair{tile->x() + tile->translationX(), tile->y() + tile->translationY()});
        }
      }
    }
    const bool focusTray = PanelManager::instance().inputDispatcher().focusedArea() == m_tray->focusArea();
    if (animate && m_inTray && m_selectedIndex < m_ids.size()) {
      const auto active = std::ranges::find(next, m_ids[m_selectedIndex]);
      if (active != next.end()) m_selectedIndex = static_cast<std::size_t>(active - next.begin());
    }
    m_held.clear();
    m_ids = std::move(next);
    for (const auto& item : m_store.files().entries()) m_held.push_back(item.path);
    m_header->setVisible(!m_ids.empty());
    m_tray->setVisible(!m_ids.empty());
    m_bundle->setText(std::to_string(m_ids.size()) + (m_ids.size() == 1 ? " file" : " files"));
    m_tray->notifyDataChanged();
    choose(m_inTray && !m_ids.empty(), m_selectedIndex, focusTray && m_ids.empty());
  }

  void ShelfPanel::select(Tab tab) {
    m_tab = tab;
    m_tabs->setSelectedIndex(static_cast<std::size_t>(tab));
    m_query.clear();
    m_input->setValue("");
    m_search.stop();
    clearPress();
    if (m_expanded) {
      goBrowse(m_browseLocations[static_cast<std::size_t>(tab)].value_or(
          folder(tab, m_config.config().shell.screenshot.directory)), false);
      return;
    }
    display(m_last[static_cast<std::size_t>(tab)]);
    if (m_listing.paths.empty()) m_status->setText("Loading…");
    requestList();
  }

  void ShelfPanel::requestList() {
    if (!m_open) return;
    if (m_expanded && m_searchIndexed) {
      requestIndexed();
      return;
    }
    if (m_expanded && m_browseView) {
      m_browseView->setFilter(m_query);
      return;
    }
    BlockingPool::instance().run<Listing>(
        m_alive, [tab = m_tab, screenshots = m_config.config().shell.screenshot.directory, query = m_query, expanded = m_expanded] {
          return list(tab, screenshots, query, expanded);
        }, [this, request = ++m_sequence](Listing result) {
          if (!m_open || request != m_sequence) return;
          if (!m_expanded && m_query.empty()) m_last[static_cast<std::size_t>(m_tab)] = result;
          display(std::move(result), m_query.empty());
          PanelManager::instance().requestLayout();
        });
  }

  void ShelfPanel::display(Listing result, bool refresh) {
    // A warm list can already have keyboard focus when the worker returns the fresh ordering.
    std::optional<std::size_t> selected;
    if (refresh && !m_inTray && m_selectedIndex < m_listing.paths.size()) {
      const auto item = std::ranges::find(result.paths, m_listing.paths[m_selectedIndex]);
      if (item != result.paths.end()) selected = static_cast<std::size_t>(item - result.paths.begin());
    }
    m_listing = std::move(result);
    syncResultsHeading();
    m_status->setVisible(m_listing.paths.empty());
    if (m_retryIndex != nullptr) m_retryIndex->setVisible(false);
    m_status->setText(m_query.empty() ? (m_expanded && !m_browseDirectory.empty() ? "This folder is empty" : "No files yet")
                                     : "No matching files");
    m_grid->setSections(m_listing.starts, scaled(Tokens::spaceP24));
    m_grid->notifyDataChanged();
    if (!selected) m_grid->scrollView().setScrollOffset(0);
    if (!m_inTray) choose(false, selected.value_or(0), false);
  }

  void ShelfPanel::choose(bool tray, std::size_t index, bool focus) {
    const auto count = tray ? m_held.size() : m_listing.paths.size();
    m_inTray = tray;
    m_selectedIndex = count ? std::min(index, count - 1) : 0;
    m_tray->setSelectedIndex(tray && count ? std::optional(m_selectedIndex) : std::nullopt, focus);
    m_grid->setSelectedIndex(!tray && count ? std::optional(m_selectedIndex) : std::nullopt, focus);
    if (focus) PanelManager::instance().focusArea(initialFocusArea());
  }

  void ShelfPanel::releaseImages() {
    for (const auto& path : m_visible) m_thumbnails.release(path, kPixels);
    m_visible.clear();
  }

  void ShelfPanel::syncImages(Renderer& renderer) {
    if (!m_open) return;
    (void)m_thumbnails.uploadPending(renderer.textureManager());
    std::vector<std::string> next;
    for (auto* view : {m_tray, m_grid}) {
      if (!view->visible()) continue;
      const auto& paths = view == m_tray ? m_held : m_listing.paths;
      const float offset = view->scrollView().scrollOffset();
      for (const auto i : view->indicesInRect(0, offset, view->width(), offset + view->height())) {
        auto* tile = static_cast<Tile*>(view->nodeForIndex(i));
        if (!tile || i >= paths.size()) continue;
        const auto info = view == m_grid && i < m_listing.infos.size() ? m_listing.infos[i] : nullptr;
        const auto showFallback = [&](bool show) {
          tile->file->setVisible(show && !info);
          if (tile->art != nullptr) {
            tile->art->setVisible(show && info != nullptr);
            if (show && info && tile->boundArt != info) {
              tile->art->bind(renderer, *info, paths[i], nullptr);
              tile->boundArt = info;
            }
          }
        };
        if (view == m_grid && m_listing.isDirectory(i)) {
          showFallback(true);
          tile->photo->setVisible(false);
          continue;
        }
        auto path = paths[i].string();
        if (!std::ranges::contains(next, path)) {
          if (next.size() == kMaxPreviews) {
            tile->photo->setVisible(false);
            showFallback(true);
            continue;
          }
          next.push_back(path);
          if (!std::ranges::contains(m_visible, path)) (void)m_thumbnails.acquire(path, kPixels);
        }
        const auto handle = m_thumbnails.peek(path, kPixels);
        showFallback(!handle.id);
        tile->photo->setVisible(handle.id.valid());
        if (handle.id) tile->photo->setExternalTexture(renderer, handle);
      }
    }
    for (const auto& path : m_visible) if (!std::ranges::contains(next, path)) m_thumbnails.release(path, kPixels);
    m_visible = std::move(next);
  }

  void ShelfPanel::doLayout(Renderer& renderer, float width, float height) {
    m_layout->setSize(width, height);
    if (m_expanded && (m_searchHeaderModeWidth != width || m_searchHeaderTextScale != renderer.textScale())) {
      // Start with regular chrome each time. With little room, preserve the field before the adjacent text labels.
      m_searchHeaderModeWidth = width;
      m_searchHeaderTextScale = renderer.textScale();
      const auto room = [&](bool title, bool collapseLabel) {
        m_browseTitle->setVisible(title);
        m_expand->setText(collapseLabel ? "Collapse" : "");
        m_expand->accessibleState().name = "Collapse Shelf";
        const auto caption = title ? static_cast<Node*>(m_browseTitle)->measure(renderer, {}).width : 0.0F;
        const auto control = m_expand->measure(renderer, {}).width;
        return width - scaled(2.0F * Tokens::spaceP12 + (title ? 3.0F : 2.0F) * Tokens::spaceP8) - caption - control;
      };
      constexpr float keepSearch = 124.0F;
      float budget = room(true, true);
      if (budget < scaled(keepSearch)) budget = room(true, false);
      if (budget < scaled(keepSearch)) budget = room(false, false);
      const auto pillWidth = std::clamp(budget, 1.0F, scaled(Tokens::componentShelfBrowseSearchMax));
      m_searchPill->setMinWidth(pillWidth);
      m_searchPill->setMaxWidth(pillWidth);
    }
    if (m_expanded && m_browseWidth != width) {
      m_browseWidth = width;
      m_browseRail = width >= scaled(Tokens::componentShelfWideWidth);
      m_placesRail->setVisible(m_browseRail);
      m_placesMenu->setVisible(!m_browseRail);
      refreshBreadcrumbs();
    }
    m_layout->layout(renderer);
    m_reflow = false;
    m_previous.clear();
    syncImages(renderer);
    static const bool geometry = std::getenv("DESK_SHELF_GEOMETRY") != nullptr;
    if (!geometry || !m_open) return;
    float x = 0, y = 0, left = 0, top = 0;
    auto rect = PanelManager::instance().activePanelRect();
    if (!rect) return;
    Node::absolutePosition(m_layout, left, top);
    // Controls below are projected through the manager's nominal card bounds. Tests can recover actual output
    // coordinates from the surface-local content origin and the compositor's mapped layer location.
    std::fprintf(stderr, "shelf origin %d %d %d %d\n", rect->x, rect->y, int(left), int(top));
    const float inset = padsContent() && hasDecoration() ? scaled(contentPadding()) : 0.0F;
    if (const auto* contentClip = m_layout->parent(); contentClip != nullptr) {
      // The output estimate can precede a legacy surface configure. Measure the laid-out clip, not its requested extent.
      std::fprintf(stderr, "shelf bounds %d %d %d %d\n", int(std::lround(left - inset)), int(std::lround(top - inset)),
                   int(std::lround(contentClip->width() + 2.0F * inset)), int(std::lround(contentClip->height() + 2.0F * inset)));
    }
    if (!m_ids.empty() && m_tray->absoluteAnchorForIndex(0, x, y)) {
      std::fprintf(stderr, "shelf geometry %zu %d %d\n", m_ids.size(), rect->x + int(x - left), rect->y + int(y - top));
    }
    const auto control = [&](const char* name, const Node* node) {
      Node::absolutePosition(node, x, y);
      std::fprintf(stderr, "shelf control %s %d %d\n", name,
                   rect->x + int(x - left + node->width() / 2), rect->y + int(y - top + node->height() / 2));
    };
    control("expand", m_expand);
    if (m_expanded) {
      control("open-files", m_more);
      control("search", m_input);
      if (m_retryIndex->visible()) control("retry-index", m_retryIndex);
      float pillX = 0, pillY = 0, collapseX = 0, collapseY = 0;
      Node::absolutePosition(m_searchPill, pillX, pillY);
      Node::absolutePosition(m_expand, collapseX, collapseY);
      std::fprintf(stderr, "shelf search-pill %.1f %.1f %.1f %.1f %.1f %.1f %.1f\n",
                   m_searchPill->width(), m_searchPill->height(), m_searchPill->radius(),
                   pillX, pillY + m_searchPill->height() / 2.0F, collapseX, collapseY + m_expand->height() / 2.0F);
      if (m_browseRail) {
        control("place-home", m_placeButtons[0]);
        control("place-downloads", m_placeButtons[1]);
        control("place-recent", m_placeButtons[2]);
      } else {
        control("places", m_placesMenu);
      }
      Node::absolutePosition(m_scopeControl, x, y);
      const auto scopeX = rect->x + int(x - left);
      const auto scopeY = rect->y + int(y - top + m_scopeControl->height() / 2);
      std::fprintf(stderr, "shelf control scope-local %d %d\n", scopeX + int(m_scopeControl->width() / 4), scopeY);
      std::fprintf(stderr, "shelf control scope-pc %d %d\n", scopeX + int(m_scopeControl->width() * 3 / 4), scopeY);
      std::fprintf(stderr, "shelf browser %d %d %d %zu\n", rect->width, int(m_browseRail), int(m_searchIndexed),
                   m_grid->layoutColumns());
      if (m_status->visible()) std::fprintf(stderr, "shelf status %s\n", m_status->text().c_str());
    } else {
      control("downloads", m_tabs);  // equal-width middle segment
    }
    float trayTop = 0, tabTop = 0, searchTop = 0;
    Node::absolutePosition(m_tray, x, trayTop);
    Node::absolutePosition(m_tabs, x, tabTop);
    std::fprintf(stderr, "shelf tab-width %.1f\n", m_tabs->width());
    Node::absolutePosition(m_input, x, searchTop);
    std::fprintf(stderr, "shelf tray-layout %zu %d %.1f %.1f %.1f %.1f %.2f\n", m_ids.size(), m_tray->visible(),
                 m_tray->height(), trayTop, tabTop, searchTop, contentScale());
    const char* mode = m_expanded ? "expanded" : "compact";
    std::fprintf(stderr, "shelf results %s %zu %d %d\n", mode, m_listing.paths.size(), rect->height, int(height));
    const float offset = m_grid->scrollView().scrollOffset();
    for (std::size_t i : m_grid->indicesInRect(0, offset, m_grid->width(), offset + m_grid->height())) {
      if (i >= m_listing.paths.size() || !m_grid->absoluteAnchorForIndex(i, x, y)) continue;
      std::fprintf(stderr, "shelf result %s %d %d\n", m_listing.name(i).c_str(), rect->x + int(x - left), rect->y + int(y - top));
      if (m_expanded && i == 0) {
        if (const auto* tile = m_grid->nodeForIndex(i)) {
          std::fprintf(stderr, "shelf tile %.1f %.1f\n", tile->width(), tile->height());
        }
      }
      if (m_expanded && m_searchIndexed) {
        const auto uri = uri::fileUri(m_listing.paths[i].string());
        std::fprintf(stderr, "shelf indexed %s %zu %d %d\n", uri.c_str(), i, rect->x + int(x - left), rect->y + int(y - top));
      }
    }
  }

  void ShelfPanel::doUpdate(Renderer& renderer) { syncImages(renderer); }
}

namespace shelf {
  void ShelfPanel::open(fs::path path) {
    auto& manager = PanelManager::instance();
    manager.requestActivationToken("shelf", [path = std::move(path)](const auto& token) {
      (void)net::openFile(path.string(), token);
    });
    manager.closePanelById("shelf");
  }

  void ShelfPanel::showAll() {
    const auto path = m_expanded ? m_browseDirectory : folder(m_tab, m_config.config().shell.screenshot.directory);
    const auto url = path.empty() ? "recent:///" : uri::fileUri(path.string());
    auto& manager = PanelManager::instance();
    manager.requestActivationToken("shelf", [this, url, alive = std::weak_ptr(m_alive)](const auto& token) {
      if (!alive.expired() && m_store.enabled()) m_manager.showFolder(url, token);
    });
    manager.closePanelById("shelf");
  }

  void ShelfPanel::clearPress() {
    m_press.reset();
    m_dragData.clear();
    m_dragIds.clear();
    m_hover.reset();
    m_parked->onPointerCancel();
    m_results->onPointerCancel();
  }

  void ShelfPanel::syncBrowseChrome() {
    m_tabs->setVisible(!m_expanded);
    m_pathRow->setVisible(m_expanded);
    m_scopeRow->setVisible(m_expanded);
    if (!m_expanded) return;
    m_input->setPlaceholder(m_searchIndexed ? "Search this PC" : m_browseDirectory.empty() ? "Search recent files" : "Search this folder");
    m_scopeNote->setVisible(m_searchIndexed);
    const bool recent = m_browseDirectory.empty();
    if (m_recentScopeLabel != recent) {
      m_scopeControl->clearOptions();
      m_scopeControl->addOption(recent ? "Recent only" : "This Folder");
      m_scopeControl->addOption("This PC");
      m_scopeControl->setOptionTooltip(1, "Search names and contents in indexed locations only");
      m_recentScopeLabel = recent;
    }
    m_scopeControl->setSelectedIndex(m_searchIndexed ? 1 : 0);
    syncResultsHeading();
    m_back->setEnabled(!m_backHistory.empty());
    m_parent->setEnabled(!m_browseDirectory.empty() && m_browseDirectory.has_relative_path());
    m_placeButtons[0]->setSelected(m_browseDirectory == fs::path(g_get_home_dir()));
    m_placeButtons[1]->setSelected(m_browseDirectory == folder(Tab::Downloads, {}));
    m_placeButtons[2]->setSelected(m_browseDirectory.empty());
    m_placeButtons[3]->setSelected(m_browseDirectory == folder(Tab::Screenshots, m_config.config().shell.screenshot.directory));
    refreshBreadcrumbs();
  }

  void ShelfPanel::syncResultsHeading() {
    if (!m_expanded || m_resultsTitle == nullptr || m_resultsCount == nullptr) return;
    const auto folderLabel = m_browseDirectory.empty() ? std::string("Recent")
          : m_browseDirectory == fs::path(g_get_home_dir()) ? std::string("Home") : displayPath(m_browseDirectory.filename());
    m_resultsTitle->setText(m_query.empty() ? (m_searchIndexed ? "This PC" : folderLabel) : "Results for “" + m_query + "”");
    const auto count = m_listing.paths.size();
    m_resultsCount->setVisible(!m_query.empty() && count > 0);
    m_resultsCount->setText(std::to_string(count) + (m_searchIndexed ? " shown" : count == 1 ? " match" : " matches"));
  }

  void ShelfPanel::refreshBreadcrumbs() {
    while (!m_crumbs->children().empty()) (void)m_crumbs->removeChild(m_crumbs->children().back().get());
    const float s = contentScale();
    if (m_browseDirectory.empty()) {
      m_crumbs->addChild(ui::label({.text = "Recent", .fontSize = Tokens::typeBody.size * s,
                                    .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      return;
    }
    std::vector<std::pair<fs::path, std::string>> parts;
    const fs::path home(g_get_home_dir());
    const auto relative = m_browseDirectory.lexically_relative(home);
    const bool inHome = !relative.empty() && *relative.begin() != "..";
    auto path = inHome ? home : m_browseDirectory.root_path();
    parts.emplace_back(path, inHome ? "Home" : path.string());
    const auto tail = inHome ? relative : m_browseDirectory.relative_path();
    for (const auto& part : tail) {
      if (part.empty() || part == ".") continue;
      path /= part;
      auto* label = g_filename_display_name(part.c_str());
      parts.emplace_back(path, label);
      g_free(label);
    }
    const std::size_t slots = m_browseRail ? 4 : 2;
    const auto first = parts.size() > slots ? parts.size() - slots : 0;
    const float fixed = m_browseRail ? Tokens::componentShelfRailWidth + 2.5F * Tokens::sizeControlXl : 4.0F * Tokens::sizeControlXl;
    const float partWidth = std::max(scaled(Tokens::sizeControlXl), (m_browseWidth - scaled(fixed)) / static_cast<float>(slots));
    if (first != 0) {
      m_crumbs->addChild(ui::glyph({.glyph = "dots", .glyphSize = Tokens::sizeSymbol * s,
                                   .color = colorSpecFromRole(ColorRole::Label2)}));
    }
    for (std::size_t i = first; i < parts.size(); ++i) {
      if (i != first) {
        m_crumbs->addChild(ui::glyph({.glyph = "chevron-right", .glyphSize = Tokens::sizeSymbol * s,
                                     .color = colorSpecFromRole(ColorRole::Label2)}));
      }
      m_crumbs->addChild(ui::button({.text = parts[i].second, .fontSize = Tokens::typeCaption.size * s,
          .controlHeight = Tokens::componentButtonHeightM * s,
          .variant = i + 1 == parts.size() ? ButtonVariant::Tonal : ButtonVariant::Ghost,
          .tooltip = displayPath(parts[i].first), .maxWidth = partWidth,
          .onClick = [this, target = parts[i].first] {
            auto* surface = m_target;
            DeferredCall::callLaterIfAlive(m_alive, [this, target, surface] {
              if (surface == m_target) goBrowse(target);
            });
          }}));
    }
  }

  void ShelfPanel::choosePlace(std::size_t place) {
    if (!m_open || !m_expanded || m_transfer) return;
    switch (place) {
      case 0: goBrowse(fs::path(g_get_home_dir())); break;
      case 1: m_tab = Tab::Downloads; goBrowse(folder(m_tab, {})); break;
      case 2: m_tab = Tab::Recent; goBrowse({}); break;
      case 3: m_tab = Tab::Screenshots; goBrowse(folder(m_tab, m_config.config().shell.screenshot.directory)); break;
      default: break;
    }
  }

  void ShelfPanel::openPlacesMenu() {
    if (!m_open || !m_expanded || m_transfer || m_placesMenu == nullptr) return;
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < kPlaceNames.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = kPlaceNames[i], .glyph = kPlaceGlyphs[i]});
    }
    PanelManager::instance().openPanelMenu(std::move(entries), *m_placesMenu, scaled(Tokens::componentShelfRailWidth + Tokens::spaceP24),
        [this, alive = std::weak_ptr(m_alive), surface = m_target](std::int32_t place) {
          if (!alive.expired() && surface == m_target && place >= 0) choosePlace(static_cast<std::size_t>(place));
        });
  }

  void ShelfPanel::browseBack() {
    if (m_backHistory.empty()) return;
    auto previous = std::move(m_backHistory.back());
    m_backHistory.pop_back();
    goBrowse(std::move(previous), true, false);
  }

  bool ShelfPanel::setExpanded(bool expanded) {
    if (!m_open || !m_store.enabled() || m_transfer || m_transitionPending || m_expanded == expanded) return false;
    auto* output = PanelManager::instance().attachedPanelOutput();
    const auto* info = output != nullptr ? m_wayland.findOutputByWl(output) : nullptr;
    if (info == nullptr) return false;
    m_transitionPending = true;
    invalidateSearch();
    clearPress();
    const auto* active = m_target;
    const auto ticket = m_expandRequest.begin();
    const auto finish = [this, active, output, ticket, expanded](std::optional<std::pair<int, int>> bounds) {
      if (!m_expandRequest.current(ticket)) return;
      m_transitionPending = false;
      auto& manager = PanelManager::instance();
      if (!m_open || !m_store.enabled() || m_transfer || manager.wlSurface() != active ||
          manager.attachedPanelOutput() != output || m_wayland.findOutputByWl(output) == nullptr ||
          !manager.isOpenPanel("shelf")) return;
      auto anchor = manager.activePanelRect();
      if (expanded) {
        m_browseBounds = bounds;
        m_compactAnchor = anchor;
        m_compactView = CompactView{m_tab, m_query, m_listing, m_inTray, m_selectedIndex, m_grid->scrollView().scrollOffset()};
        m_transition = m_browseResume && m_browseResume->compactTab == m_tab && m_browseResume->compactQuery == m_query
                         ? m_browseResume->browse : Transition{m_tab, m_query};
      } else {
        if (m_compactAnchor) anchor = m_compactAnchor;
        if (m_compactView) {
          m_browseResume = BrowseResume{m_compactView->tab, m_compactView->query, Transition{m_tab, m_query, m_searchIndexed}};
        }
        m_transition = Transition{m_tab, m_query};
      }
      const auto context = expanded ? kExpandedContext : kCompactContext;
      setPendingOpenContext(context);
      const float targetWidth = preferredWidth();
      const float targetHeight = preferredHeight();
      setPendingOpenContext({});
      if (manager.morphModeCard("shelf", targetWidth, targetHeight, [this, context] {
            onClose();
            setPendingOpenContext(context);
            create();
            onOpen(context);
            setPendingOpenContext({});
          })) return;
      const std::string sourceBar(manager.attachedSourceBarName());
      PanelOpenRequest request{.output = output, .context = context,
                               .sourceBarName = sourceBar};
      if (anchor) {
        request.anchorX = static_cast<float>(anchor->x + anchor->width / 2);
        request.anchorY = static_cast<float>(anchor->y + anchor->height / 2);
        request.hasAnchorPosition = true;
      }
      manager.openPanel("shelf", request);
    };
    if (!expanded || info->connectorName.empty()) {
      DeferredCall::callLaterIfAlive(m_alive, [finish] { finish(std::nullopt); });
      return true;
    }
    // Read the real per-output work area without a socket wait on the render thread. The native top bar
    // and dock both reserve space; wl_output's logical size describes the full screen, not that usable area.
    BlockingPool::instance().run<std::optional<std::pair<int, int>>>(
        m_alive, [name = info->connectorName]() -> std::optional<std::pair<int, int>> {
          compositors::andromeda::AndromedaRuntime compositor;
          const auto reply = compositor.commandResult("outputs");
          if (!reply || !reply->is_array()) return std::nullopt;
          for (const auto& item : *reply) {
            if (!item.is_object()) continue;
            const auto connector = item.find("name");
            const auto area = item.find("usable_area");
            if (connector == item.end() || !connector->is_string() || *connector != name ||
                area == item.end() || !area->is_object()) continue;
            const auto w = area->find("width");
            const auto h = area->find("height");
            if (w == area->end() || h == area->end() || !w->is_number_integer() || !h->is_number_integer()) break;
            const auto width = w->get<std::int64_t>();
            const auto height = h->get<std::int64_t>();
            if (width > 0 && height > 0 && width <= 32768 && height <= 32768) {
              return std::pair{static_cast<int>(width), static_cast<int>(height)};
            }
            break;
          }
          return std::nullopt;
        }, finish);
    return true;
  }

  void ShelfPanel::goBrowse(fs::path dir, bool resetSearch, bool rememberBack) {
    if (!m_open || !m_expanded || m_transfer) return;
    if (!dir.empty() && !validPath(dir)) return;
    dir = dir.lexically_normal();
    if (rememberBack && dir != m_browseDirectory) {
      if (m_backHistory.size() == 64) m_backHistory.erase(m_backHistory.begin());
      m_backHistory.push_back(m_browseDirectory);
    }
    m_browseDirectory = std::move(dir);
    if (m_browseDirectory.empty()) m_tab = Tab::Recent;
    m_browseLocations[static_cast<std::size_t>(m_tab)] = m_browseDirectory;
    if (resetSearch) {
      m_query.clear();
      m_searchIndexed = false;
      m_input->setValue("");
    }
    showBrowseLocation();
    if (resetSearch) choose(false, 0, true);
  }

  void ShelfPanel::showBrowseLocation() {
    invalidateSearch();
    clearPress();
    m_browseView.reset();
    syncBrowseChrome();
    // Do not allow opening or dragging an old row while another folder loads.
    display({});
    m_status->setText("Loading…");
    if (m_searchIndexed || m_browseDirectory.empty()) {
      requestList();
    } else if (m_dirs != nullptr) {
      m_browseView = std::make_unique<FileModelView>(FileModel::open(m_browseDirectory, *m_dirs));
      m_browseView->setFilter(m_query);
      m_browseView->setChangedCallback([this] { presentFolder(true); });
      // Name sort can patch metadata in place without changing displayed rows.
      m_browseView->setRowsPatchedCallback([](auto) {});
      presentFolder(false);
    }
    PanelManager::instance().requestLayout();
  }

  void ShelfPanel::setSearchScope(bool indexed) {
    if (!m_open || !m_expanded || m_transfer || m_searchIndexed == indexed) return;
    m_searchIndexed = indexed;
    if (indexed) {
      m_browseView.reset();
      syncBrowseChrome();
      requestIndexed();
    } else {
      showBrowseLocation();
    }
    PanelManager::instance().focusArea(m_input->inputArea());
  }

  void ShelfPanel::invalidateSearch() {
    ++m_sequence;
    m_search.stop();
    m_indexDeadline.stop();
    m_index.cancelSearch();
  }

  void ShelfPanel::showIndexUnavailable() {
    display({});
    m_status->setText("Indexed search unavailable");
    m_retryIndex->setVisible(true);
    PanelManager::instance().requestLayout();
  }

  void ShelfPanel::requestIndexed() {
    if (!m_open || !m_expanded || !m_searchIndexed || m_transfer) return;
    invalidateSearch();
    clearPress();
    display({});
    if (m_query.empty()) {
      m_status->setText("Search names and contents in indexed locations");
      PanelManager::instance().requestLayout();
      return;
    }
    m_status->setText("Searching indexed locations…");
    PanelManager::instance().requestLayout();
    const auto request = m_sequence;
    m_indexDeadline.start(std::chrono::seconds(3), [this, request] {
      if (!m_open || !m_expanded || !m_searchIndexed || request != m_sequence) return;
      invalidateSearch();
      m_index.resetAfterSearchTimeout();
      showIndexUnavailable();
    });
    m_index.searchWithStatus(m_query, {}, [this, alive = std::weak_ptr(m_alive), request](
        const std::string& text, IndexSearch::Status status, IndexSearch::Rows rows) {
      if (alive.expired() || !m_open || !m_expanded || !m_searchIndexed || request != m_sequence || text != m_query) return;
      m_indexDeadline.stop();
      if (status == IndexSearch::Status::Unavailable) {
        showIndexUnavailable();
        return;
      }
      Listing listing;
      // ID = actual absolute path (IndexSearch keeps the basename as its label).
      // Keep the daemon's ranking; do not resort by timestamp or filter content-only hits by name.
      for (const auto& row : rows) {
        const auto path = fs::path(row->name);
        if (!validPath(path)) continue;
        listing.paths.push_back(path);
        listing.names.push_back(row->displayName());
        listing.directories.push_back(row->isDir);
        listing.infos.push_back(row);
      }
      display(std::move(listing));
      if (m_listing.paths.empty()) m_status->setText("No matches in indexed locations");
      PanelManager::instance().requestLayout();
    });
  }

  void ShelfPanel::presentFolder(bool preserveSelection) {
    if (!m_open || !m_expanded || m_searchIndexed || !m_browseView) return;
    Listing listing;
    const auto status = m_browseView->model().status();
    if (status == FileModel::Status::Ready) {
      const auto& rows = m_browseView->rows();
      listing.paths.reserve(rows.size());
      listing.names.reserve(rows.size());
      listing.directories.reserve(rows.size());
      for (const auto& row : rows) {
        listing.paths.push_back(m_browseDirectory / row->name);
        listing.names.push_back(row->displayName());
        listing.directories.push_back(row->isDir);
        listing.infos.push_back(row);
      }
    }
    display(std::move(listing), preserveSelection);
    switch (status) {
      case FileModel::Status::Loading: m_status->setText("Loading…"); break;
      case FileModel::Status::Missing: m_status->setText("Folder not found"); break;
      case FileModel::Status::Denied: m_status->setText("Permission denied"); break;
      case FileModel::Status::Error: m_status->setText("Couldn’t read this folder"); break;
      case FileModel::Status::Ready: break;
    }
    PanelManager::instance().requestLayout();
  }

  bool ShelfPanel::handleGlobalKey(std::uint32_t key, std::uint32_t mods, bool pressed, bool preedit) {
    if (!pressed || preedit || !m_open || !m_store.enabled() || m_transfer) return false;
    auto& manager = PanelManager::instance();
    auto* focused = manager.inputDispatcher().focusedArea();
    if (KeySymbol::isEscape(key)) {
      if (!m_expanded || !setExpanded(false)) manager.closePanelById("shelf");
      return true;
    }
    if (m_expanded && mods == KeyMod::Alt && KeySymbol::isUp(key) && m_browseDirectory.has_relative_path()) {
      goBrowse(m_browseDirectory.parent_path());
      return true;
    }
    if (m_expanded && mods == KeyMod::Alt && KeySymbol::isLeft(key) && !m_backHistory.empty()) {
      browseBack();
      return true;
    }
    if (mods == KeyMod::Ctrl && key == XKB_KEY_f) {
      manager.focusArea(m_input->inputArea());
      return true;
    }
    if (focused == m_input->inputArea()) {
      if (!KeySymbol::isDown(key)) return false;
      choose(false, 0, true);
      return true;
    }
    auto* dnd = m_wayland.dragAndDrop();
    if (mods == KeyMod::Ctrl && key == XKB_KEY_z) return m_toast.undo(m_undoReceipt);
    if (mods == KeyMod::Ctrl && key == XKB_KEY_v && dnd) {
      if (dnd->ownsSelection()) {
        m_store.paste(dnd->ownedSelectionData(uri::kUriListMime));
      } else {
        dnd->readSelection({uri::kUriListMime}, [this, alive = std::weak_ptr(m_alive), seq = m_sequence](const auto&, auto bytes) {
          if (!alive.expired() && m_open && seq == m_sequence) m_store.paste(std::move(bytes));
        }, byteLimit(uri::kUriListMime));
      }
      return true;
    }
    if (focused && focused != m_tray->focusArea() && focused != m_grid->focusArea()) return false;
    const auto& paths = m_inTray ? m_held : m_listing.paths;
    if (m_selectedIndex >= paths.size()) return false;
    const bool directory = !m_inTray && m_listing.isDirectory(m_selectedIndex);
    if (mods == KeyMod::Ctrl && key == XKB_KEY_c && dnd && !directory) {
      const auto data = uri::joinUriList({uri::fileUri(paths[m_selectedIndex].string())});
      if (!dnd->setSelection(m_wayland.lastInputSerial(), {
          .mimeTypes = {uri::kUriListMime}, .data = [data](const auto&) { return data; },
      })) m_toast.show("Couldn't copy file");
      return true;
    }
    if (mods) return false;
    if (KeySymbol::isEnter(key)) {
      if (directory) goBrowse(paths[m_selectedIndex]);
      else open(paths[m_selectedIndex]);
    } else if (KeySymbol::isSpace(key) && !directory) {
      if (!m_preview || !m_preview->show(uri::fileUri(paths[m_selectedIndex].string()), "", true)) {
        m_toast.show("Quick Look unavailable");
      }
    } else if (KeySymbol::isDelete(key) && m_inTray) {
      m_store.remove({m_ids[m_selectedIndex]});
      if (m_open) choose(m_inTray, m_selectedIndex, true);
    } else if (KeySymbol::isLeft(key)) choose(m_inTray, m_selectedIndex ? m_selectedIndex - 1 : 0, true);
    else if (KeySymbol::isRight(key)) choose(m_inTray, m_selectedIndex + 1, true);
    else if (KeySymbol::isUp(key) || KeySymbol::isDown(key)) {
      const bool down = KeySymbol::isDown(key);
      auto* grid = m_inTray ? m_tray : m_grid;
      const std::size_t columns = std::max<std::size_t>(1, m_grid->layoutColumns());
      // The held tray is above the results when compact and below them when expanded.
      if (auto next = grid->indexInNextRow(m_selectedIndex, down ? 1 : -1)) choose(m_inTray, *next, true);
      else if (!m_inTray && down == m_expanded && !m_ids.empty()) {
        const auto column = std::min(m_selectedIndex % columns, 3UZ);
        choose(true, m_expanded ? column : (m_ids.size() - 1) / 4 * 4 + column, true);
      } else if (m_inTray && down != m_expanded && !m_listing.paths.empty()) {
        const auto column = m_selectedIndex % 4;
        choose(false, m_expanded ? (m_listing.paths.size() - 1) / columns * columns + column : std::min(column, columns - 1), true);
      }
    } else return false;
    return true;
  }

  void ShelfPanel::onDrag(const ShellWaylandConnection::ShelfDrag& event) {
    if (m_transfer && ((event.own && !event.ended) || m_transfer->drag == event.id)) {
      if (event.ended) {
        m_transfer->release(event.id, event.dropped, event.alt);
      } else if (m_transfer->drag != event.id) {
        m_transfer->drag = event.id;
        static const bool trace = std::getenv("DESK_SHELF_GEOMETRY") != nullptr;
        if (trace) std::fprintf(stderr, "shelf outgoing-drag active\n");
      }
      return;
    }
    m_edge.drag(event);
  }

  bool ShelfPanel::interceptPointerEvent(const PointerEvent& event, float, float) {
    if (!m_open || !m_store.enabled() || m_transfer) return false;
    if (event.type == PointerEvent::Type::Button && event.button == BTN_LEFT) {
      m_press.reset();
      if (!event.pressed) return false;
      m_dragIds.clear();
      m_dragData.clear();
      const auto sx = static_cast<float>(event.sx), sy = static_cast<float>(event.sy);
      float x = 0, y = 0;
      if (m_header->visible() && Node::mapFromScene(m_bundle, sx, sy, x, y) &&
          x >= 0 && y >= 0 && x < m_bundle->width() && y < m_bundle->height()) {
        m_dragIds = m_ids;
      } else if (auto i = m_tray->indexAtScene(sx, sy); m_tray->visible() && i && *i < m_ids.size()) {
        m_dragIds = {m_ids[*i]};
      } else if (auto row = m_grid->indexAtScene(sx, sy); row && *row < m_listing.paths.size() &&
                 !m_listing.isDirectory(*row)) {
        m_dragData = uri::joinUriList({uri::fileUri(m_listing.paths[*row].string())});
      } else return false;
      if (!m_dragIds.empty()) m_dragData = m_store.files().uris(m_dragIds);
      if (!m_dragData.empty()) m_press = event;
    } else if (event.type == PointerEvent::Type::Motion && m_press &&
               std::hypot(event.sx - m_press->sx, event.sy - m_press->sy) >= scaled(Style::dragStartThreshold)) {
      beginDrag();
      m_press.reset();
      return true;
    }
    return false;
  }

  void ShelfPanel::prepareIcon(RenderContext& context) {
    const int size = static_cast<int>(std::ceil(scaled(Tokens::spaceP64)));
    auto icon = std::make_unique<DragIconSurface>(m_wayland, size, size, std::max(1, int(std::ceil(contentScale()))));
    icon->setRenderContext(&context);
    m_face = ui::node({});
    m_face->setSize(static_cast<float>(size), static_cast<float>(size));
    auto faces = m_dragIds.size() > 1 ? m_store.fan() : std::vector<std::string>{""};
    icon->setPrepareFrameCallback([this, &context, raw = icon.get(), faces = std::move(faces), size](bool, bool) {
      if (!m_face || !m_face->children().empty()) return;
      context.makeCurrent(raw->renderTarget());
      auto fan = DragIconSurface::fileFan(raw->renderTarget().renderer(), faces, static_cast<float>(size));
      fan->setScale(1.04F);
      m_face->addChild(std::move(fan));
    });
    icon->setSceneRoot(m_face.get());
    if (icon->initialize()) m_icon = std::move(icon);
  }

  void ShelfPanel::beginDrag() {
    auto& manager = PanelManager::instance();
    auto* dnd = m_wayland.dragAndDrop();
    if (!dnd || dnd->dragging() || !manager.wlSurface() || !m_press) return;
    if (auto* context = manager.renderContext()) prepareIcon(*context);
    m_transfer = std::make_shared<Transfer>();
    m_transfer->ids = std::move(m_dragIds);
    m_store.draggingOut = true;
    auto* origin = manager.wlSurface();
    auto receipt = [this, alive = std::weak_ptr(m_alive), transfer = m_transfer](bool performed, bool finished, std::uint32_t action) {
      if (alive.expired() || transfer != m_transfer) return;
      m_store.finish(*transfer, performed, finished, action);
      DeferredCall::callLaterIfAlive(m_alive, [this, transfer] {
        if (transfer != m_transfer) return;
        m_transfer.reset();
        m_store.draggingOut = false;
        m_icon.reset();
        m_face.reset();
        m_edge.sync();
        PanelManager::instance().closePanelById("shelf");
      });
    };
    if (dnd->startDrag(origin, m_press->serial, {
        .mimeTypes = {uri::kUriListMime}, .data = [data = std::move(m_dragData)](const auto&) { return data; },
        .actions = DragAndDrop::Copy, .icon = m_icon ? m_icon->wlSurface() : nullptr, .receipt = receipt,
    })) {
      manager.suspendInputForOutgoingDrag(origin);
    } else {
      receipt(false, false, DragAndDrop::None);
    }
  }
}
