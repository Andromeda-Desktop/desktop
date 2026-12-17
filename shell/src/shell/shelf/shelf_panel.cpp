#include "shell/shelf/shelf_panel.h"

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
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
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
    // Reserve the larger slot at open so expanding never replaces the actual
    // layer surface or loses its input/drag binding.
    float expandedHeight() {
      return Tokens::componentShelfPanelHeight + 2.0F * (Tokens::componentShelfCellHeight + Tokens::spaceP4);
    }
    struct Tile final : Node {
      fs::path binding;
      Box* highlight = nullptr;
      Label* name = nullptr;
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
      cell->addChild(ui::box({.out = &cell->highlight, .radius = Style::scaledRadius(Tokens::radiusR12, s)}));
      cell->addChild(ui::glyph({.out = &cell->file, .glyph = "file", .glyphSize = Tokens::componentShelfFileGlyph * s,
                                .color = colorSpecFromRole(ColorRole::AccentText)}));
      cell->addChild(ui::image({.out = &cell->photo, .fit = ImageFit::Contain, .radius = Style::scaledRadius(Tokens::radiusR8, s)}));
      cell->addChild(ui::label({.out = &cell->name, .fontSize = Tokens::typeCaption.size * s,
                                .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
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
      const float side = std::min(Tokens::componentShelfThumb * s, w - Tokens::spaceP8 * s);
      const float x = (w - side) * 0.5F;
      cell.highlight->setSize(w, h);
      cell.highlight->setFill(colorSpecFromRole(ColorRole::Accent,
          selected ? Tokens::componentShelfCellSelected : (hover ? Tokens::componentShelfCellHover : 0.0F)));
      cell.highlight->setBorder(colorSpecFromRole(ColorRole::Accent,
          selected ? Tokens::componentShelfCellSelectedBorder : 0.0F), s);
      for (Node* face : {static_cast<Node*>(cell.file), static_cast<Node*>(cell.photo)}) {
        face->setSize(side, side);
        face->setPosition(x, Tokens::spaceP8 * s);
      }
      cell.file->setGlyph(!tray && owner.m_listing.isDirectory(i) ? "folder" : "file");
      if (cell.binding != path) {
        cell.binding = path;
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
      cell.name->setMaxWidth(std::max(1.0F, w - Tokens::spaceP8 * s));
      cell.name->setPosition(Tokens::spaceP4 * s, h - Tokens::spaceP24 * s);
      cell.remove->setSize(Tokens::sizeControlS * s, Tokens::sizeControlS * s);
      cell.remove->setPosition(w - Tokens::sizeControlS * s, 0);
      cell.remove->setVisible(tray && hover);
      tile.setAccessible({.role = AccessibleRole::ListItem, .name = name, .actionName = "Open"});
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
      ++m_sequence;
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

  float ShelfPanel::preferredWidth() const { return scaled(Tokens::componentShelfPanelWidth); }
  float ShelfPanel::preferredHeight() const { return scaled(expandedHeight()); }
  float ShelfPanel::measureContentHeight(Renderer&, float) {
    const float height = m_expanded ? expandedHeight() : Tokens::componentShelfPanelHeight;
    return scaled(height - 2.0F * contentPadding());
  }

  void ShelfPanel::create() {
    const float s = contentScale();
    auto body = ui::column({.out = &m_layout, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s,
                            .padding = Tokens::spaceP12 * s, .fillWidth = true, .fillHeight = true});
    auto row = ui::row({.out = &m_header, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true});
    row->addChild(ui::label({.text = "Shelf", .fontSize = Tokens::typeBody.size * s, .color = colorSpecFromRole(ColorRole::Label1)}));
    row->addChild(ui::button({.out = &m_bundle, .text = "Drag all", .glyph = "stack-2", .fontSize = Tokens::typeBody.size * s,
                             .controlHeight = Tokens::componentButtonHeightM * s, .variant = ButtonVariant::Tonal, .tooltip = "Drag all parked files"}));
    row->addChild(ui::spacer());
    row->addChild(ui::button({.text = "Clear", .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .onClick = [this] { m_store.remove(m_ids); }}));
    body->addChild(std::move(row));
    auto grid = [&](bool held) {
      return ui::virtualGridView({
          .out = held ? &m_tray : &m_grid, .contentScale = s, .columns = 4, .cellHeight = Tokens::componentShelfCellHeight * s,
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
    body->addChild(grid(true));
    body->addChild(ui::segmented({
        .out = &m_tabs, .options = std::vector<ui::SegmentedOption>{{"Recent"}, {"Downloads"}, {"Screenshots"}},
        .fontSize = Tokens::typeBody.size * s, .scale = s, .equalSegmentWidths = true,
        .onChange = [this](std::size_t index) { if (index != std::size_t(m_tab)) select(static_cast<Tab>(index)); },
    }));
    auto path = ui::row({.out = &m_pathRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fillWidth = true});
    path->addChild(ui::button({.glyph = "home", .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .tooltip = "Browse Home",
                              .onClick = [this] { goBrowse(fs::path(g_get_home_dir())); }}));
    path->addChild(ui::button({.out = &m_parent, .glyph = "arrow-up", .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .tooltip = "Parent folder (Alt+Up)",
                              .onClick = [this] { goBrowse(m_browseDirectory.parent_path()); }}));
    path->addChild(ui::label({.out = &m_location, .fontSize = Tokens::typeBody.size * s,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                             .ellipsize = TextEllipsize::Middle, .flexGrow = 1.0F}));
    m_pathRow->setVisible(false);
    body->addChild(std::move(path));
    body->addChild(ui::input({
        .out = &m_input, .placeholder = "Search files", .fontSize = Tokens::typeBody.size * s,
        .controlHeight = Tokens::componentFieldHeight * s,
        .clearButtonEnabled = true,
        .onChange = [this](const auto& text) {
          m_query = text;
          ++m_sequence;
          m_search.start(std::chrono::milliseconds(120), [this] { requestList(); });
        },
    }));
    body->addChild(ui::label({.out = &m_status, .fontSize = Tokens::typeBody.size * s, .color = colorSpecFromRole(ColorRole::Label2)}));
    body->addChild(grid(false));
    auto footer = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fillWidth = true});
    footer->addChild(ui::button({.out = &m_expand, .text = "Browse in Shelf", .glyph = "arrows-maximize",
                                .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                .variant = ButtonVariant::Tonal, .onClick = [this] { setExpanded(!m_expanded); }}));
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
    m_open = true;
    m_expanded = false;
    syncBrowseChrome();
    m_press.reset();
    m_store.validate();
    m_inTray = !m_store.files().entries().empty();
    m_index = 0;
    syncHeld();
    select(context == "downloads" ? Tab::Downloads : Tab::Recent);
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
    m_browseView.reset();
    m_browseDirectory.clear();
    m_compactView.reset();
    ++m_sequence;
    m_search.stop();
    m_hover.reset();
    m_pending.disconnect();
    if (auto* dnd = m_wayland.dragAndDrop(); dnd && m_target) dnd->clearTarget(m_target);
    m_target = nullptr;
    m_press.reset();
    releaseImages();
  }

  bool ShelfPanel::isContextActive(std::string_view context) const {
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
    if (animate && m_inTray && m_index < m_ids.size()) {
      const auto active = std::ranges::find(next, m_ids[m_index]);
      if (active != next.end()) m_index = static_cast<std::size_t>(active - next.begin());
    }
    m_held.clear();
    m_ids = std::move(next);
    for (const auto& item : m_store.files().entries()) m_held.push_back(item.path);
    m_header->setVisible(!m_ids.empty());
    m_tray->setVisible(!m_ids.empty());
    m_bundle->setText(std::to_string(m_ids.size()) + (m_ids.size() == 1 ? " file" : " files"));
    m_tray->notifyDataChanged();
    choose(m_inTray && !m_ids.empty(), m_index, focusTray && m_ids.empty());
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
    if (refresh && !m_inTray && m_index < m_listing.paths.size()) {
      const auto item = std::ranges::find(result.paths, m_listing.paths[m_index]);
      if (item != result.paths.end()) selected = static_cast<std::size_t>(item - result.paths.begin());
    }
    m_listing = std::move(result);
    m_status->setVisible(m_listing.paths.empty());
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
    m_index = count ? std::min(index, count - 1) : 0;
    m_tray->setSelectedIndex(tray && count ? std::optional(m_index) : std::nullopt, focus);
    m_grid->setSelectedIndex(!tray && count ? std::optional(m_index) : std::nullopt, focus);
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
        if (view == m_grid && m_listing.isDirectory(i)) {
          tile->file->setVisible(true);
          tile->photo->setVisible(false);
          continue;
        }
        auto path = paths[i].string();
        if (!std::ranges::contains(next, path)) {
          if (next.size() == kMaxPreviews) {
            tile->photo->setVisible(false);
            tile->file->setVisible(true);
            continue;
          }
          next.push_back(path);
          if (!std::ranges::contains(m_visible, path)) (void)m_thumbnails.acquire(path, kPixels);
        }
        const auto handle = m_thumbnails.peek(path, kPixels);
        tile->file->setVisible(!handle.id);
        tile->photo->setVisible(handle.id.valid());
        if (handle.id) tile->photo->setExternalTexture(renderer, handle);
      }
    }
    for (const auto& path : m_visible) if (!std::ranges::contains(next, path)) m_thumbnails.release(path, kPixels);
    m_visible = std::move(next);
  }

  void ShelfPanel::doLayout(Renderer& renderer, float width, float height) {
    m_layout->setSize(width, height);
    m_location->setMaxWidth(std::max(1.0F, width - scaled(Tokens::spaceP24 + 2.0F * Tokens::sizeControlXl)));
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
    if (!m_ids.empty() && m_tray->absoluteAnchorForIndex(0, x, y)) {
      std::fprintf(stderr, "shelf geometry %zu %d %d\n", m_ids.size(), rect->x + int(x - left), rect->y + int(y - top));
    }
    const auto control = [&](const char* name, const Node* node) {
      Node::absolutePosition(node, x, y);
      std::fprintf(stderr, "shelf control %s %d %d\n", name,
                   rect->x + int(x - left + node->width() / 2), rect->y + int(y - top + node->height() / 2));
    };
    control("expand", m_expand);
    control("downloads", m_tabs);  // equal-width middle segment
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
    m_expand->setText(m_expanded ? "Collapse" : "Browse in Shelf");
    m_expand->setGlyph(m_expanded ? "arrows-minimize" : "arrows-maximize");
    m_pathRow->setVisible(m_expanded);
    m_parent->setEnabled(!m_browseDirectory.empty() && m_browseDirectory.has_relative_path());
    if (m_browseDirectory.empty()) {
      m_location->setText("Recent files");
    } else {
      const fs::path home(g_get_home_dir());
      const auto relative = m_browseDirectory.lexically_relative(home);
      auto caption = m_browseDirectory;
      if (!relative.empty() && *relative.begin() != "..") {
        caption = relative == "." ? fs::path("~") : fs::path("~") / relative;
      }
      auto* label = g_filename_display_name(caption.c_str());
      m_location->setText(label);
      g_free(label);
    }
  }

  void ShelfPanel::setExpanded(bool expanded) {
    if (!m_open || !m_store.enabled() || m_transfer || m_expanded == expanded) return;
    m_expanded = expanded;
    clearPress();
    m_search.stop();
    if (expanded) {
      m_compactView = CompactView{m_tab, m_query, m_listing, m_index, m_grid->scrollView().scrollOffset()};
      goBrowse(m_browseLocations[static_cast<std::size_t>(m_tab)].value_or(
          folder(m_tab, m_config.config().shell.screenshot.directory)), false);
    } else {
      ++m_sequence;
      m_browseView.reset();
      m_browseDirectory.clear();
      syncBrowseChrome();
      if (m_compactView.has_value() && m_compactView->tab == m_tab) {
        auto previous = std::move(*m_compactView);
        m_query = std::move(previous.query);
        m_input->setValue(m_query);
        display(std::move(previous.listing));
        if (!m_inTray) m_index = previous.index;
        m_grid->scrollView().setScrollOffset(previous.offset);
      } else {
        m_query.clear();
        m_input->setValue("");
        display(m_last[static_cast<std::size_t>(m_tab)]);
      }
      m_compactView.reset();
      requestList();
    }
    choose(m_inTray && !m_held.empty(), m_index, true);
    PanelManager::instance().requestLayout();
  }

  void ShelfPanel::goBrowse(fs::path dir, bool resetSearch) {
    if (!m_open || !m_expanded || m_transfer) return;
    if (!dir.empty() && !validPath(dir)) return;
    ++m_sequence;
    clearPress();
    m_search.stop();
    m_browseView.reset();
    m_browseDirectory = dir.lexically_normal();
    m_browseLocations[static_cast<std::size_t>(m_tab)] = m_browseDirectory;
    if (resetSearch) {
      m_query.clear();
      m_input->setValue("");
    }
    syncBrowseChrome();
    // Do not allow opening or dragging an old row while another folder loads.
    display({});
    m_status->setText("Loading…");
    if (m_browseDirectory.empty()) {
      requestList();
    } else if (m_dirs != nullptr) {
      m_browseView = std::make_unique<FileModelView>(FileModel::open(m_browseDirectory, *m_dirs));
      m_browseView->setFilter(m_query);
      m_browseView->setChangedCallback([this] { presentFolder(true); });
      // Name sort can patch metadata in place without changing displayed rows.
      m_browseView->setRowsPatchedCallback([](auto) {});
      presentFolder(false);
    }
    if (resetSearch) choose(false, 0, true);
    PanelManager::instance().requestLayout();
  }

  void ShelfPanel::presentFolder(bool preserveSelection) {
    if (!m_open || !m_expanded || !m_browseView) return;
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
      if (m_expanded) setExpanded(false);
      else manager.closePanelById("shelf");
      return true;
    }
    if (m_expanded && mods == KeyMod::Alt && KeySymbol::isUp(key) && m_browseDirectory.has_relative_path()) {
      goBrowse(m_browseDirectory.parent_path());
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
    if (m_index >= paths.size()) return false;
    const bool directory = !m_inTray && m_listing.isDirectory(m_index);
    if (mods == KeyMod::Ctrl && key == XKB_KEY_c && dnd && !directory) {
      const auto data = uri::joinUriList({uri::fileUri(paths[m_index].string())});
      if (!dnd->setSelection(m_wayland.lastInputSerial(), {
          .mimeTypes = {uri::kUriListMime}, .data = [data](const auto&) { return data; },
      })) m_toast.show("Couldn't copy file");
      return true;
    }
    if (mods) return false;
    if (KeySymbol::isEnter(key)) {
      if (directory) goBrowse(paths[m_index]);
      else open(paths[m_index]);
    } else if (KeySymbol::isSpace(key) && !directory) {
      if (!m_preview || !m_preview->show(uri::fileUri(paths[m_index].string()), "", true)) {
        m_toast.show("Quick Look unavailable");
      }
    } else if (KeySymbol::isDelete(key) && m_inTray) {
      m_store.remove({m_ids[m_index]});
      if (m_open) choose(m_inTray, m_index, true);
    } else if (KeySymbol::isLeft(key)) choose(m_inTray, m_index ? m_index - 1 : 0, true);
    else if (KeySymbol::isRight(key)) choose(m_inTray, m_index + 1, true);
    else if (KeySymbol::isUp(key) || KeySymbol::isDown(key)) {
      const bool down = KeySymbol::isDown(key);
      auto* grid = m_inTray ? m_tray : m_grid;
      if (auto next = grid->indexInNextRow(m_index, down ? 1 : -1)) choose(m_inTray, *next, true);
      else if (m_inTray && down && !m_listing.paths.empty()) choose(false, m_index % 4, true);
      else if (!m_inTray && !down && !m_ids.empty()) choose(true, (m_ids.size() - 1) / 4 * 4 + m_index % 4, true);
    } else return false;
    return true;
  }

  void ShelfPanel::onDrag(const ShellWaylandConnection::ShelfDrag& event) {
    if (m_transfer && ((event.own && !event.ended) || m_transfer->drag == event.id)) {
      if (event.ended) m_transfer->release(event.id, event.dropped, event.alt);
      else m_transfer->drag = event.id;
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
    manager.dropClickShield();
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
    if (!dnd->startDrag(manager.wlSurface(), m_press->serial, {
        .mimeTypes = {uri::kUriListMime}, .data = [data = std::move(m_dragData)](const auto&) { return data; },
        .actions = DragAndDrop::Copy, .icon = m_icon ? m_icon->wlSurface() : nullptr, .receipt = receipt,
    })) receipt(false, false, DragAndDrop::None);
  }
}
