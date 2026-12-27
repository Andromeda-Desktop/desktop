#include "shell/shelf/shelf_panel.h"

#include "capture/recording_folder.h"
#include "compositors/andromeda/andromeda_runtime.h"
#include "config/config_service.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/file_model.h"
#include "core/input/input_codes.h"
#include "core/input/key_symbols.h"
#include "dbus/preview/quick_look_client.h"
#include "i18n/i18n.h"
#include "net/uri.h"
#include "net/url_open.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "shell/dock/dock.h"
#include "shell/osd/toast_overlay.h"
#include "shell/panel/panel_manager.h"
#include "shell/shelf/cover.h"
#include "shell/shelf/file_card.h"
#include "shell/shelf/ledge.h"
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
#include <ctime>
#include <format>
#include <utility>
#include <glib.h>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    constexpr auto kMaxPreviews = 24U; // four boards of up to six covers
    constexpr int kPixels = 128;
    constexpr Time kJustNowSeconds = 120;
    // Longer than the 200 ms the file index waits after a change, so its answer has the new file.
    constexpr auto kFolderSettle = std::chrono::milliseconds(400);
    constexpr std::size_t kFullRow = 4; // held covers that show at once
    // The board keeps a file's name while the pointer crosses the gap to the next one.
    constexpr auto kNameLinger = std::chrono::milliseconds(150);
    constexpr std::array kTabs{Tab::Recent, Tab::Downloads, Tab::Screenshots};
    constexpr std::array kBoardNames{"shelf.places.recent", "shelf.places.downloads", "shelf.places.screenshots"};
    constexpr std::array kBoardEmpty{"shelf.board.recent-empty", "shelf.board.downloads-empty", "shelf.board.screenshots-empty"};
    constexpr std::size_t at(Tab tab) { return static_cast<std::size_t>(tab); }
    constexpr std::string_view kExpandedContext = "browse";
    constexpr std::string_view kCompactContext = "compact";
    constexpr auto kPlaceNames =
        std::array{"shelf.places.home", "shelf.places.downloads", "shelf.places.recent", "shelf.places.screenshots"};
    constexpr auto kPlaceGlyphs = std::array{"home", "download", "clock", "photo"};
    std::string noticeText(Reason reason, const std::string& name) {
      switch (reason) {
        case Reason::None: break;
        case Reason::Refused: return i18n::tr("shelf.notice.refused");
        case Reason::OnlyWeb: return i18n::tr("shelf.notice.only-web");
        case Reason::Full: return i18n::tr("shelf.notice.full");
        case Reason::ImageTooLarge: return i18n::tr("shelf.notice.image-too-large");
        case Reason::TextTooLarge: return i18n::tr("shelf.notice.text-too-large");
        case Reason::SomeRefused: return i18n::tr("shelf.notice.some-refused");
        case Reason::Unpinned: return i18n::tr("shelf.notice.unpinned", "name", name);
        case Reason::Removed: return i18n::tr("shelf.notice.removed");
        case Reason::NotRestored: return i18n::tr("shelf.notice.not-restored");
        case Reason::NotSaved: return i18n::tr("shelf.notice.not-saved");
      }
      return {};
    }
    std::string itemsText(std::size_t count) { return i18n::trp("shelf.items", static_cast<long>(count)); }
    std::string onShelfText(std::size_t count) {
      return count == 0 ? i18n::tr("shelf.on-shelf") : i18n::tr("shelf.on-shelf-count", "count", count);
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
      Image* photo = nullptr;
      Box* ring = nullptr;
      Box* check = nullptr;
    };

    struct Card final : Node {
      fs::path binding;
      Box* back = nullptr;
      Box* well = nullptr;
      Image* photo = nullptr;
      FileIcon* art = nullptr;
      std::shared_ptr<const FileInfo> boundArt;
      Box* site = nullptr;
      Label* letter = nullptr;
      Label* snippet = nullptr;
      Box* chip = nullptr;
      Label* chipText = nullptr;
      Label* name = nullptr;
      Label* sub = nullptr;
      Box* ring = nullptr;
      Box* check = nullptr;
      Box* remove = nullptr;
    };

    std::unique_ptr<Box> badge(Box** out, ColorRole fill, const char* glyph, ColorRole ink, float s) {
      const float side = Tokens::sizeSymbolL * s;
      auto box = ui::box({.out = out, .fill = colorSpecFromRole(fill), .radius = side * 0.5F,
                          .width = side, .height = side, .visible = false});
      auto mark = ui::glyph({.glyph = glyph, .glyphSize = Tokens::sizeSymbolInline * s, .color = colorSpecFromRole(ink),
                             .width = side, .height = side});
      box->addChild(std::move(mark));
      return box;
    }

    // Rulebook 9.7 thumbnail grid: a 2 px label_1 ring at a 2 px gap and an accent check badge at inset 8.
    void placeSelection(Box* ring, Box* check, float w, float h, float radius, bool selected, float s) {
      const float gap = (2.0F + Tokens::spaceP2) * s;
      ring->setPosition(-gap, -gap);
      ring->setSize(w + gap * 2.0F, h + gap * 2.0F);
      ring->setRadius(radius + gap);
      ring->setVisible(selected);
      check->setPosition(Tokens::spaceP8 * s, Tokens::spaceP8 * s);
      check->setVisible(selected);
    }

    Payload filePayload(const fs::path& path) { return payloadOf({Source{.kind = Kind::File, .path = path}}); }

    std::string sizeText(std::uintmax_t bytes) {
      auto* text = g_format_size(bytes);
      std::string out(text);
      g_free(text);
      return out;
    }

    std::string hostOf(const std::string& url) {
      auto rest = std::string_view(url);
      if (const auto scheme = rest.find("://"); scheme != std::string_view::npos) rest.remove_prefix(scheme + 3);
      rest = rest.substr(0, rest.find_first_of("/?#"));
      if (const auto at = rest.rfind('@'); at != std::string_view::npos) rest.remove_prefix(at + 1);
      if (rest.starts_with("www.")) rest.remove_prefix(4);
      return std::string(rest.substr(0, rest.rfind(':') == std::string_view::npos || rest.starts_with('[') ? rest.size() : rest.rfind(':')));
    }
  }

  namespace {
    // What a held thing is called, and one fact about it.
    std::pair<std::string, std::string> caption(const Detail& detail, const fs::path& path) {
      if (detail.kind == Kind::Link) {
        const auto host = hostOf(detail.url);
        return {detail.title.empty() ? host : detail.title, host};
      }
      if (detail.kind == Kind::Text) {
        return {i18n::tr("shelf.card.text"), i18n::trp("shelf.card.characters", static_cast<long>(detail.characters))};
      }
      return {displayPath(path.filename()), detail.directory ? i18n::tr("shelf.card.folder") : sizeText(detail.bytes)};
    }
    const char* heldAction(Kind kind) {
      return kind == Kind::Link ? "shelf.card.open-link" : kind == Kind::Text ? "shelf.card.copy" : "shelf.card.open";
    }
  }

  // What the grids of files share: the listing, presses and section headers. Each draws its own tiles.
  class ShelfPanel::Files : public VirtualGridAdapter {
  public:
    explicit Files(ShelfPanel& panel) : owner(panel) {}
    virtual const Listing& listing() const { return owner.m_listing; }
    const Paths& paths() const { return listing().paths; }
    std::size_t itemCount() const override { return paths().size(); }
    // The preview's long edge that `tile` asks for. The covers on the glass boards take theirs in syncImages.
    virtual int previewPixels(const Node&) const { return 0; }
    // `preview` is invalid while the file has none.
    virtual void showPreview(Renderer&, Node&, std::size_t, TextureHandle) {}
    // Rulebook 9.7 section header: footnote 600 label_2, 8 above its tiles; the 8 over it keeps the ring of the
    // previous section's selected tile clear of it.
    std::unique_ptr<Node> createSectionHeader() override {
      auto header = std::make_unique<Node>();
      header->addChild(ui::label({.fontSize = owner.scaled(Tokens::typeFootnote.size), .fontWeight = FontWeight::SemiBold,
                                  .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
      return header;
    }
    void bindSectionHeader(Node& node, std::size_t i, float width, float) override {
      auto& label = static_cast<Label&>(*node.children().front());
      const float inset = owner.scaled(Tokens::spaceP4);
      label.setMaxWidth(std::max(1.0F, width - 2.0F * inset));
      label.setPosition(inset, owner.scaled(Tokens::spaceP8));
      if (i < owner.m_listing.days.size()) label.setText(dayLabel(owner.m_listing.days[i]));
    }
    bool onPointerPress(std::size_t i, float, float, float, float) override {
      pressed = paths()[i];
      owner.showKeyRing(false);
      owner.choose(false, i, false);
      return true;
    }
    void onPointerCancel() override { pressed.clear(); }
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> i) override {
      const bool valid = i && *i < paths().size() && paths()[*i] == pressed && !owner.m_store.draggingOut();
      pressed.clear();
      if (!valid) return {};
      return {.activateIndex = i};
    }
    void onActivate(std::size_t i) override {
      if (i >= paths().size()) return;
      if (listing().isDirectory(i)) owner.goBrowse(paths()[i]);
      else owner.open(paths()[i]);
    }
  protected:
    ShelfPanel& owner;
    fs::path pressed;
  };

  class ShelfPanel::Browse final : public Files {
  public:
    using Files::Files;
    std::unique_ptr<Node> createTile() override {
      auto cell = std::make_unique<Tile>();
      const float s = owner.contentScale();
      cell->addChild(ui::box({.out = &cell->ring, .border = colorSpecFromRole(ColorRole::Label1),
                              .borderWidth = 2.0F * s, .visible = false}));
      cell->addChild(ui::box({.out = &cell->highlight, .radius = Style::scaledRadius(Tokens::radiusR12, s)}));
      cell->addChild(ui::glyph({.out = &cell->file, .glyph = "file", .glyphSize = Tokens::componentShelfBrowseIcon * s,
                                .color = colorSpecFromRole(ColorRole::AccentText)}));
      cell->addChild(ui::box({.out = &cell->previewWell, .fill = colorSpecFromRole(ColorRole::Fill2),
                               .radius = Style::scaledRadius(Tokens::radiusR8, s)}));
      auto art = std::make_unique<FileIcon>(Tokens::componentShelfBrowseIcon * s);
      cell->art = art.get();
      cell->addChild(std::move(art));
      cell->art->setVisible(false);
      cell->addChild(ui::image({.out = &cell->photo, .fit = ImageFit::Contain, .radius = Style::scaledRadius(Tokens::radiusR8, s)}));
      cell->addChild(ui::label({.out = &cell->name, .fontSize = Tokens::typeCaption.size * s,
                                .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::Middle}));
      cell->name->setTextAlign(TextAlign::Center);
      cell->addChild(ui::label({.out = &cell->where, .fontSize = Tokens::typeCaption.size * s,
                                .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                                .ellipsize = TextEllipsize::Start}));
      cell->where->setTextAlign(TextAlign::Center);
      cell->addChild(badge(&cell->check, ColorRole::Accent, "check", ColorRole::OnAccent, s));
      return cell;
    }
    void bindTile(Node& tile, std::size_t i, bool selected, bool hover) override {
      auto& cell = static_cast<Tile&>(tile);
      const auto& path = paths()[i];
      const auto name = owner.m_listing.name(i);
      const float s = owner.contentScale();
      const float w = tile.width(), h = tile.height();
      const bool showLocation = owner.m_searchIndexed || owner.m_browseDirectory.empty();
      const auto info = i < owner.m_listing.infos.size() ? owner.m_listing.infos[i] : nullptr;
      const float side = std::max(1.0F, std::min(Tokens::componentShelfThumb * s, w - Tokens::spaceP8 * s));
      const float cardInset = Tokens::spaceP8 * s;
      const float previewWidth = std::max(1.0F, w - 2.0F * cardInset);
      const float previewHeight = std::max(1.0F, std::min(Tokens::componentShelfThumb * s, h - 2.0F * Tokens::spaceP24 * s));
      const float previewContentSize = std::min(previewWidth, previewHeight);
      cell.previewWell->setSize(previewWidth, previewHeight);
      cell.previewWell->setPosition(cardInset, cardInset);
      cell.art->setPosition((w - Tokens::componentShelfBrowseIcon * s) * 0.5F, cardInset + (previewHeight - Tokens::componentShelfBrowseIcon * s) * 0.5F);
      const float radius = Style::scaledRadius(Tokens::radiusR12, s);
      cell.highlight->setSize(w, h);
      cell.highlight->setFill(colorSpecFromRole(hover ? ColorRole::Fill2 : ColorRole::Fill1));
      cell.highlight->setBorder(colorSpecFromRole(ColorRole::Stroke), s);
      placeSelection(cell.ring, cell.check, w, h, radius, selected, s);
      cell.file->setSize(side, side);
      cell.file->setPosition((w - side) * 0.5F, cardInset + (previewHeight - side) * 0.5F);
      cell.photo->setSize(previewContentSize, previewContentSize);
      cell.photo->setPosition((w - previewContentSize) * 0.5F, cardInset + (previewHeight - previewContentSize) * 0.5F);
      cell.file->setGlyph(owner.m_listing.isDirectory(i) ? "folder" : "file");
      if (cell.binding != path) {
        cell.binding = path;
        cell.boundArt.reset();
        cell.art->setVisible(false);
        cell.photo->setVisible(false);
        cell.file->setVisible(true);
      }
      cell.name->setText(name);
      const float textX = Tokens::spaceP4 * s;
      const float textW = std::max(1.0F, w - 2.0F * textX);
      cell.name->setMinWidth(textW);
      cell.name->setMaxWidth(textW);
      cell.name->setPosition(textX, h - (2.0F * Tokens::spaceP20 - Tokens::spaceP4) * s);
      cell.where->setMinWidth(textW);
      cell.where->setMaxWidth(textW);
      cell.where->setText(showLocation ? displayPath(path.parent_path()) : info ? fileKindLabel(*info) : std::string{});
      cell.where->setPosition(textX, h - Tokens::spaceP20 * s);
      tile.setAccessible({.role = AccessibleRole::ListItem, .name = showLocation ? name + ", " + displayPath(path.parent_path(), false) : name,
                          .actionName = i18n::tr("shelf.card.open")});
      owner.requestPreviews();
    }
    std::string itemTooltip(std::size_t i) const override {
      return i < paths().size() ? displayPath(paths()[i], false) : std::string{};
    }
    int previewPixels(const Node&) const override { return kPixels; }
    void showPreview(Renderer& renderer, Node& tile, std::size_t i, TextureHandle preview) override {
      auto& cell = static_cast<Tile&>(tile);
      const auto info = i < owner.m_listing.infos.size() ? owner.m_listing.infos[i] : nullptr;
      const bool drawn = !preview.id.valid();
      cell.file->setVisible(drawn && !info);
      cell.art->setVisible(drawn && info != nullptr);
      if (drawn && info && cell.boundArt != info) {
        cell.art->bind(renderer, *info, paths()[i], nullptr);
        cell.boundArt = info;
      }
      cell.photo->setVisible(!drawn);
      if (!drawn) cell.photo->setExternalTexture(renderer, preview);
    }
  };

  class ShelfPanel::Cards final : public Files {
  public:
    using Files::Files;
    std::unique_ptr<Node> createTile() override { return std::make_unique<FileCard>(owner.contentScale()); }
    void bindTile(Node& tile, std::size_t i, bool selected, bool hover) override {
      const auto& listing = owner.m_listing;
      const bool pictures = owner.m_tab == Tab::Screenshots;
      const bool lead = i == 0 && owner.m_query.empty();
      FileCard::File file{.name = listing.name(i), .path = paths()[i],
                          .info = i < listing.infos.size() ? listing.infos[i] : nullptr, .when = {}, .pixels = {}};
      if (lead && !listing.times.empty()) {
        const auto age = std::time(nullptr) - listing.times.front();
        file.when = age >= 0 && age < kJustNowSeconds ? i18n::tr("shelf.just-now")
                                                      : formatFileDate(listing.times.front() * std::int64_t{1'000'000'000});
      }
      if (lead && listing.pixels) file.pixels = std::format("{} × {}", listing.pixels->first, listing.pixels->second);
      const auto look = pictures ? (lead ? FileCard::Look::LeadPicture : FileCard::Look::Picture)
                                 : (lead ? FileCard::Look::Lead : FileCard::Look::Card);
      tile.setAccessible({.role = AccessibleRole::ListItem, .name = file.name, .actionName = i18n::tr("shelf.card.open")});
      static_cast<FileCard&>(tile).bind(look, std::move(file), selected && owner.m_keyRing, hover);
      owner.requestPreviews();
    }
    void bindSectionHeader(Node& node, std::size_t i, float width, float height) override {
      Files::bindSectionHeader(node, i, width, height);
      auto& label = static_cast<Label&>(*node.children().front());
      label.setText(i18n::tr("shelf.earlier"));
      label.setPosition(label.x(), 0.0F);
    }
    std::string itemTooltip(std::size_t i) const override {
      return i < paths().size() ? owner.m_listing.name(i) : std::string{};
    }
    std::string overlayTooltip(std::size_t) const override { return i18n::tr("shelf.show-in-files"); }
    bool overlayHitTest(std::size_t i, float x, float y, float, float) const override {
      const auto* card = static_cast<const FileCard*>(owner.m_grid->nodeForIndex(i));
      return card != nullptr && card->overFolderButton(x, y);
    }
    void applyOverlayHover(Node& tile, bool hovered) override { static_cast<FileCard&>(tile).setFolderHover(hovered); }
    bool onPointerPress(std::size_t i, float x, float y, float w, float h) override {
      folder = overlayHitTest(i, x, y, w, h);
      return Files::onPointerPress(i, x, y, w, h);
    }
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> i) override {
      const auto result = Files::onPointerRelease(i);
      if (!std::exchange(folder, false) || !result.activateIndex) return result;
      DeferredCall::callLaterIfAlive(owner.m_alive, [this, path = paths()[*i]] { owner.showInFiles(path); });
      return {};
    }
    int previewPixels(const Node& tile) const override { return static_cast<const FileCard&>(tile).previewPixels(); }
    void showPreview(Renderer& renderer, Node& tile, std::size_t i, TextureHandle preview) override {
      static_cast<FileCard&>(tile).showPreview(renderer, preview,
                                               owner.m_thumbnails.pending(paths()[i].string(), previewPixels(tile)));
    }
  private:
    bool folder = false;
  };

  // The round buttons on the covers of a board: which one the pointer is on, and a press of one.
  class Acts {
  public:
    using Act = Cover::Act;
    bool over(const Node* tile, float x, float y) const {
      const auto* cover = static_cast<const Cover*>(tile);
      m_over = cover != nullptr ? cover->actAt(x, y) : std::nullopt;
      return m_over.has_value();
    }
    void show(Node& tile, bool hovered) const { static_cast<Cover&>(tile).setActHover(hovered ? m_over : std::nullopt); }
    [[nodiscard]] std::string tooltip() const {
      if (!m_over) return {};
      return i18n::tr(*m_over == Act::Keep ? "shelf.card.keep" : *m_over == Act::Reveal ? "shelf.show-in-files" : "shelf.card.remove");
    }
    // The act a press starts on; a release anywhere on the same cover does it.
    void press() { m_pressed = m_over; }
    [[nodiscard]] std::optional<Act> pressed() const { return m_pressed; }
    std::optional<Act> release() { return std::exchange(m_pressed, std::nullopt); }
  private:
    mutable std::optional<Act> m_over;
    std::optional<Act> m_pressed;
  };

  // The files of one place on their board of the compact Shelf.
  class ShelfPanel::Covers final : public Files {
  public:
    Covers(ShelfPanel& panel, Tab place) : Files(panel), tab(place) {}
    const Listing& listing() const override { return board().listing; }
    std::unique_ptr<Node> createTile() override { return std::make_unique<Cover>(owner.contentScale()); }
    void bindTile(Node& tile, std::size_t i, bool selected, bool hover) override {
      const auto& path = paths()[i];
      Cover::Item item{.look = tab == Tab::Screenshots ? Cover::Look::Picture : Cover::Look::Book, .kind = Kind::File,
                       .name = listing().name(i), .text = {}, .path = path,
                       .info = i < listing().infos.size() ? listing().infos[i] : nullptr, .acts = {Cover::Act::Reveal}};
      if (!owner.m_store.files().has(path)) item.acts.push_back(Cover::Act::Keep);
      tile.setAccessible({.role = AccessibleRole::ListItem, .name = item.name, .actionName = i18n::tr("shelf.card.open")});
      static_cast<Cover&>(tile).bind(std::move(item), selected && owner.m_keyRing, hover && !owner.m_store.draggingOut());
      owner.pointAt({static_cast<int>(tab), i}, hover);
      owner.requestPreviews();
    }
    bool overlayHitTest(std::size_t i, float x, float y, float, float) const override {
      return acts.over(board().grid->nodeForIndex(i), x, y);
    }
    void applyOverlayHover(Node& tile, bool hovered) override { acts.show(tile, hovered); }
    std::string overlayTooltip(std::size_t) const override { return acts.tooltip(); }
    bool onPointerPress(std::size_t i, float x, float y, float w, float h) override {
      (void)overlayHitTest(i, x, y, w, h);
      acts.press();
      if (acts.pressed()) owner.m_press.reset();
      owner.m_tab = tab;
      return Files::onPointerPress(i, x, y, w, h);
    }
    void onPointerCancel() override {
      Files::onPointerCancel();
      (void)acts.release();
    }
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> i) override {
      const auto act = acts.release();
      const auto path = pressed;
      const auto result = Files::onPointerRelease(i);
      if (!act || !result.activateIndex) return act ? PointerReleaseResult{} : result;
      DeferredCall::callLaterIfAlive(owner.m_alive, [this, path, act] {
        if (*act == Cover::Act::Reveal) owner.showInFiles(path);
        else owner.m_store.paste(uri::kUriListMime, uri::fileUri(path.string()) + "\r\n");
      });
      return {};
    }
  private:
    Board& board() const { return owner.m_boards[at(tab)]; }
    Tab tab;
    Acts acts;
  };

  // The held things on their board of the compact Shelf, and the free place after them.
  class ShelfPanel::Kept final : public VirtualGridAdapter {
  public:
    explicit Kept(ShelfPanel& panel) : owner(panel) {}
    std::size_t itemCount() const override {
      return owner.m_held.empty() ? 0 : owner.m_held.size() + (owner.m_dropArmed ? 0 : 1);
    }
    std::unique_ptr<Node> createTile() override { return std::make_unique<Cover>(owner.contentScale()); }
    void bindTile(Node& tile, std::size_t i, bool selected, bool hover) override {
      auto& cover = static_cast<Cover&>(tile);
      if (i >= owner.m_held.size()) {
        cover.setTranslation(0.0F, 0.0F);
        cover.bind({.look = Cover::Look::Place, .kind = Kind::File, .name = {}, .text = {}, .path = {}, .info = nullptr, .acts = {}}, false, hover);
        tile.setAccessible({.role = AccessibleRole::Button, .name = i18n::tr("shelf.place"), .actionName = i18n::tr("shelf.place")});
        return;
      }
      const auto& path = owner.m_held[i];
      const auto& detail = owner.m_store.detail(path);
      const auto [name, fact] = caption(detail, path);
      if (cover.path() != path) owner.travel(cover, path, -owner.scaled(ring()));
      cover.bind({.look = Cover::Look::Book, .kind = detail.kind, .name = name,
                  .text = detail.kind == Kind::Link ? fact : detail.text, .path = path, .info = detail.info,
                  .acts = {Cover::Act::Remove}},
                 selected && owner.m_keyRing, hover && !owner.m_store.draggingOut());
      tile.setAccessible({.role = AccessibleRole::ListItem, .name = name + ", " + fact, .actionName = i18n::tr(heldAction(detail.kind))});
      owner.pointAt({kHeldBoard, i}, hover);
      owner.requestPreviews();
    }
    bool overlayHitTest(std::size_t i, float x, float y, float, float) const override {
      return acts.over(i < owner.m_held.size() ? owner.m_tray->nodeForIndex(i) : nullptr, x, y);
    }
    void applyOverlayHover(Node& tile, bool hovered) override { acts.show(tile, hovered); }
    std::string overlayTooltip(std::size_t) const override { return acts.tooltip(); }
    std::string itemTooltip(std::size_t i) const override {
      if (i >= owner.m_held.size()) return {};
      const auto& detail = owner.m_store.detail(owner.m_held[i]);
      if (detail.kind == Kind::Link) return detail.url;
      return detail.kind == Kind::Text ? i18n::tr("shelf.card.copy-tooltip") : std::string{};
    }
    bool onPointerPress(std::size_t i, float x, float y, float w, float h) override {
      (void)overlayHitTest(i, x, y, w, h);
      acts.press();
      if (acts.pressed()) owner.m_press.reset();
      place = i >= owner.m_held.size();
      if (place) return true;
      parked = owner.m_ids[i];
      owner.showKeyRing(false);
      owner.choose(true, i, false);
      return true;
    }
    void onPointerCancel() override {
      (void)acts.release();
      parked = 0;
      place = false;
    }
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> i) override {
      const auto act = acts.release();
      const auto id = std::exchange(parked, 0);
      const bool onPlace = std::exchange(place, false);
      if (!i || owner.m_store.draggingOut()) return {};
      if (onPlace) return *i >= owner.m_held.size() ? PointerReleaseResult{.activateIndex = i} : PointerReleaseResult{};
      if (*i >= owner.m_ids.size() || owner.m_ids[*i] != id) return {};
      if (!act) return {.activateIndex = i};
      DeferredCall::callLaterIfAlive(owner.m_alive, [this, id] { owner.m_store.remove({id}); });
      return {};
    }
    void onActivate(std::size_t i) override {
      if (i >= owner.m_held.size()) owner.pasteClipboard();
      else owner.activateHeld(i);
    }
  private:
    ShelfPanel& owner;
    Acts acts;
    Id parked = 0;
    bool place = false;
  };

  class ShelfPanel::Held final : public VirtualGridAdapter {
  public:
    explicit Held(ShelfPanel& panel) : owner(panel) {}
    std::size_t itemCount() const override { return owner.m_held.size(); }
    std::unique_ptr<Node> createTile() override {
      auto card = std::make_unique<Card>();
      const float s = owner.contentScale();
      const auto weight = [](const auto& type) { return static_cast<FontWeight>(Style::glassWeight(type.weight)); };
      card->addChild(ui::box({.out = &card->ring, .border = colorSpecFromRole(ColorRole::Label1),
                              .borderWidth = 2.0F * s, .visible = false}));
      card->addChild(ui::box({.out = &card->back, .fill = colorSpecFromRole(ColorRole::Fill1),
                              .radius = Style::scaledRadius(Tokens::radiusR16, s)}));
      card->addChild(ui::box({.out = &card->well, .fill = colorSpecFromRole(ColorRole::Fill2),
                              .radius = Style::scaledRadius(Tokens::radiusR8, s)}));
      card->addChild(ui::image({.out = &card->photo, .fit = ImageFit::Cover,
                                .radius = Style::scaledRadius(Tokens::radiusR8, s), .visible = false}));
      auto art = std::make_unique<FileIcon>(Tokens::componentShelfGlyphFilled * s);
      card->art = art.get();
      card->art->setVisible(false);
      card->addChild(std::move(art));
      const float site = Tokens::componentShelfGlyph * s;
      card->addChild(ui::box({.out = &card->site, .fill = colorSpecFromRole(ColorRole::Accent),
                              .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = site, .height = site,
                              .visible = false}));
      card->site->addChild(ui::label({.out = &card->letter, .fontSize = Tokens::typeHeadline.size * s,
                                      .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight), .color = colorSpecFromRole(ColorRole::OnAccent),
                                      .width = site, .maxLines = 1, .textAlign = TextAlign::Center}));
      card->addChild(ui::label({.out = &card->snippet, .fontSize = Tokens::typeCaption.size * s,
                                .fontWeight = FontWeight::Normal, .color = colorSpecFromRole(ColorRole::Label1),
                                .maxLines = 3, .ellipsize = TextEllipsize::End, .visible = false}));
      card->addChild(ui::box({.out = &card->chip, .fill = colorSpecFromRole(ColorRole::Shadow, 0.55F),
                              .radius = Style::scaledRadius(Tokens::radiusR4, s), .visible = false}));
      card->chip->addChild(ui::label({.out = &card->chipText, .fontSize = Tokens::typeCaption.size * s,
                                      .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::OnAccent),
                                      .maxLines = 1}));
      card->addChild(ui::label({.out = &card->name, .fontSize = Tokens::typeFootnote.size * s,
                                .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label1),
                                .maxLines = 1, .ellipsize = TextEllipsize::End}));
      card->addChild(ui::label({.out = &card->sub, .fontSize = Tokens::typeCaption.size * s,
                                .fontWeight = weight(Tokens::typeCaption), .color = colorSpecFromRole(ColorRole::Label2),
                                .maxLines = 1, .ellipsize = TextEllipsize::End}));
      card->addChild(badge(&card->check, ColorRole::Accent, "check", ColorRole::OnAccent, s));
      card->addChild(badge(&card->remove, ColorRole::Label1, "x", ColorRole::View, s));
      return card;
    }
    void bindTile(Node& tile, std::size_t i, bool selected, bool hover) override {
      auto& card = static_cast<Card&>(tile);
      const auto& path = owner.m_held[i];
      const auto& detail = owner.m_store.detail(path);
      const float s = owner.contentScale();
      const float w = tile.width(), h = tile.height();
      const float inset = Tokens::spaceP8 * s;
      const float wellH = std::max(1.0F, h - Tokens::componentShelfCardText * s - 2.0F * inset);
      const float radius = Style::scaledRadius(Tokens::radiusR16, s);
      card.back->setSize(w, h);
      card.back->setFill(colorSpecFromRole(hover ? ColorRole::Fill2 : ColorRole::Fill1));
      card.well->setPosition(inset, inset);
      card.well->setSize(w - inset * 2.0F, wellH);
      card.photo->setPosition(inset, inset);
      card.photo->setSize(w - inset * 2.0F, wellH);
      const bool text = detail.kind == Kind::Text;
      const bool link = detail.kind == Kind::Link;
      card.well->setFill(colorSpecFromRole(text ? ColorRole::View : ColorRole::Fill2));
      card.well->setBorder(colorSpecFromRole(ColorRole::Stroke, text ? 1.0F : 0.0F), text ? 0.5F * s : 0.0F);
      if (card.binding != path) {
        card.binding = path;
        card.photo->setVisible(false);
        card.art->setVisible(false);
        owner.travel(card, path, owner.scaled(Tokens::spaceP24));
      }
      const float art = Tokens::componentShelfGlyphFilled * s;
      card.art->setPosition((w - art) * 0.5F, inset + (wellH - art) * 0.5F);
      const auto host = link ? hostOf(detail.url) : std::string{};
      card.site->setVisible(link);
      if (link) {
        card.site->setPosition((w - card.site->width()) * 0.5F, inset + (wellH - card.site->height()) * 0.5F);
        const auto letter = host.empty() ? std::string("?") : std::string(1, g_ascii_toupper(host.front()));
        card.letter->setText(letter);
        card.letter->setPosition(0.0F, (card.site->height() - Tokens::typeHeadline.line * s) * 0.5F);
      }
      card.snippet->setVisible(text);
      if (text) {
        const float padX = Tokens::spaceP8 * s, padY = Tokens::spaceP4 * s;
        card.snippet->setMaxWidth(std::max(1.0F, w - 2.0F * (inset + padX)));
        card.snippet->setText(detail.text);
        card.snippet->setPosition(inset + padX, inset + padY);
      }
      std::string chip;
      if (detail.kind == Kind::File && !detail.directory) {
        auto ext = path.extension().string();
        if (ext.size() > 1 && ext.size() <= 5) {
          chip = ext.substr(1);
          for (auto& c : chip) c = g_ascii_toupper(c);
        }
      }
      card.chipText->setText(chip);
      card.chip->setVisible(!chip.empty() && card.photo->visible());
      const auto [name, sub] = caption(detail, path);
      const float textX = inset;
      const float textW = std::max(1.0F, w - 2.0F * inset);
      card.name->setText(name);
      card.name->setMaxWidth(textW);
      card.name->setPosition(textX, inset + wellH + inset);
      card.sub->setText(sub);
      card.sub->setMaxWidth(textW);
      card.sub->setPosition(textX, inset + wellH + inset + Tokens::typeFootnote.line * s);
      placeSelection(card.ring, card.check, w, h, radius, selected, s);
      const float side = card.remove->width();
      card.remove->setPosition(w - side + Tokens::spaceP4 * s, -Tokens::spaceP4 * s);
      card.remove->setVisible(hover && !owner.m_store.draggingOut());
      tile.setAccessible({.role = AccessibleRole::ListItem, .name = name + ", " + sub,
                          .actionName = i18n::tr(heldAction(detail.kind))});
      owner.requestPreviews();
    }
    bool overlayHitTest(std::size_t, float x, float y, float w, float) const override {
      const float side = owner.scaled(Tokens::sizeSymbolL);
      return x >= w - side && y < side;
    }
    std::string overlayTooltip(std::size_t) const override { return i18n::tr("shelf.card.remove"); }
    std::string itemTooltip(std::size_t i) const override {
      if (i >= owner.m_held.size()) return {};
      const auto& detail = owner.m_store.detail(owner.m_held[i]);
      if (detail.kind == Kind::Link) return detail.url;
      if (detail.kind == Kind::Text) return i18n::tr("shelf.card.copy-tooltip");
      return displayPath(owner.m_held[i], false);
    }
    bool onPointerPress(std::size_t i, float x, float y, float w, float h) override {
      remove = overlayHitTest(i, x, y, w, h);
      if (remove) owner.m_press.reset();
      pressed = owner.m_held[i];
      parked = owner.m_ids[i];
      owner.choose(true, i, false);
      return true;
    }
    bool onPointerDrag(std::optional<std::size_t>, float, float, float, float) override {
      if (remove) onPointerCancel();
      return false;
    }
    void onPointerCancel() override { pressed.clear(); remove = false; }
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> i) override {
      const bool valid = i && *i < owner.m_held.size() && owner.m_held[*i] == pressed && !owner.m_store.draggingOut() &&
                         owner.m_ids[*i] == parked;
      pressed.clear();
      if (!valid) return {};
      if (!remove) return {.activateIndex = i};
      DeferredCall::callLaterIfAlive(owner.m_alive, [this, id = parked] { owner.m_store.remove({id}); });
      return {};
    }
    void onActivate(std::size_t i) override { owner.activateHeld(i); }
  private:
    ShelfPanel& owner;
    bool remove = false;
    Id parked = 0;
    fs::path pressed;
  };

  ShelfPanel::ShelfPanel(ShellWaylandConnection& connection, ConfigService& config, RenderContext& context, Dock& dock,
                         ToastOverlay& toast, ThumbnailService& thumbnails, SessionBus* bus)
      : m_wayland(connection), m_config(config), m_dock(dock), m_thumbnails(thumbnails), m_manager(bus),
        m_preview(bus ? std::make_unique<QuickLookClient>(*bus) : nullptr), m_toast(toast),
        m_store([this](Reason reason, const std::string& name, auto undo) {
                  const bool done = reason == Reason::Removed || reason == Reason::Unpinned;
                  m_undoReceipt = done ? m_toast.show(noticeText(reason, name), std::move(undo))
                                       : m_toast.showProblem(noticeText(reason, name));
                },
                [this] { changed(); }), m_edge(m_store, connection, config, context, dock),
        m_parked(std::make_unique<Held>(*this)), m_kept(std::make_unique<Kept>(*this)), m_browse(std::make_unique<Browse>(*this)),
        m_cards(std::make_unique<Cards>(*this)), m_pages([this] { requestPreviews(); }) {
    for (const auto tab : kTabs) m_boards[at(tab)].files = std::make_unique<Covers>(*this, tab);
  }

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
      m_last = {};
      m_pages.clear();
      for (auto& board : m_boards) board.listing = {};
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
    if (m_onChanged) {
      m_onChanged();
    }
    if (m_open && m_store.enabled()) {
      syncHeld(true);
      PanelManager::instance().requestLayout();
    }
  }

  bool ShelfPanel::glassDesign() const noexcept {
    return m_config.config().shell.shelf.design == ShellConfig::ShelfDesign::Glass;
  }

  float ShelfPanel::preferredWidth() const {
    const float compact = scaled(Tokens::componentShelfPanelWidth);
    if (pendingOpenContext() != kExpandedContext) return compact;
    return m_browseBounds ? std::clamp(m_browseBounds->first - 2.0F * Style::spaceSm, 1.0F, 2.0F * compact)
                          : 2.0F * compact;
  }
  float ShelfPanel::preferredHeight() const {
    if (pendingOpenContext() != kExpandedContext) return scaled(Tokens::componentShelfPanelHeight);
    const float expanded = scaled(Tokens::componentShelfBrowseHeight);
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
           (!m_browseBounds || m_browseBounds->second < scaled(Tokens::componentShelfBrowseHeight) + 2.0F * Style::spaceSm);
  }

  std::optional<Panel::CardSlotSize> ShelfPanel::modeCardSlotSize() const {
    if (pendingOpenContext() == kExpandedContext) return std::nullopt;
    return CardSlotSize{scaled(2.0F * Tokens::componentShelfPanelWidth), scaled(Tokens::componentShelfBrowseHeight)};
  }

  void ShelfPanel::create() {
    m_expanded = pendingOpenContext() == kExpandedContext;
    m_glass = !m_expanded && glassDesign();
    m_browseRail = false;
    m_recentScopeLabel.reset();
    m_browseWidth = 0.0F;
    m_searchHeaderModeWidth = 0.0F;
    const float s = contentScale();
    // The glass boards run from edge to edge, and their header insets itself.
    auto body = ui::column({.out = &m_layout, .align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s,
                            .padding = m_glass ? 0.0F : Tokens::spaceP12 * s, .fillWidth = true, .fillHeight = true});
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
    const auto roundButton = [s](Button** out, const char* glyph, const char* tooltip, std::function<void()> onClick) {
      const float side = Tokens::componentButtonHeightM * s;
      return ui::button({.out = out, .glyph = glyph, .controlHeight = side, .variant = ButtonVariant::Tonal,
                         .tooltip = i18n::tr(tooltip), .minWidth = side, .maxWidth = side, .paddingH = 0.0F,
                         .radius = side * 0.5F, .onClick = std::move(onClick)});
    };
    if (m_expanded) {
      auto heading = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true});
      heading->addChild(ui::label({.out = &m_browseTitle, .text = i18n::tr("shelf.title"), .fontSize = Tokens::typeBody.size * s,
                                   .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      heading->addChild(ui::spacer());
      auto pill = ui::searchCapsule({.out = &m_input, .placeholder = i18n::tr("shelf.search.shelf"), .scale = s,
                                     .clearButton = true, .onChange = onSearchChange});
      m_input->accessibleState().name = i18n::tr("shelf.search.name");
      m_searchPill = pill.get();
      heading->addChild(std::move(pill));
      heading->addChild(ui::button({.out = &m_expand, .text = i18n::tr("shelf.collapse"), .glyph = "arrows-minimize",
                                    .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                    .variant = ButtonVariant::Tonal, .tooltip = i18n::tr("shelf.collapse-tooltip"),
                                    .onClick = [this] { setExpanded(false); }}));
      body->addChild(std::move(heading));
    }
    m_title = nullptr;
    m_count = nullptr;
    m_bundle = nullptr;
    m_clear = nullptr;
    m_heldRow = nullptr;
    m_dropSlot = nullptr;
    m_dropButton = nullptr;
    m_dropText = nullptr;
    m_rest = nullptr;
    m_heldLedge = nullptr;
    m_grid = nullptr;
    m_tabsRow = nullptr;
    m_searchButton = nullptr;
    m_onShelfButton = nullptr;
    m_searchOpen = false;
    m_dropArmed = false;
    m_listFrom.reset();
    m_listMotion = 0;
    m_shift = 0;
    m_recede = 0;
    // The selection ring and remove badge sit outside a cell; keep them inside the clip at every edge.
    const float ring = (2.0F + Tokens::spaceP2) * s;
    if (!m_expanded) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true,
                          .configure = [this, s, ring](Flex& header) {
                            header.setPadding(0.0F, ring, 0.0F, Tokens::spaceP8 * s);
                            if (!m_glass) return;
                            header.setPadding(0.0F, Tokens::spaceP16 * s, 0.0F, Tokens::spaceP20 * s);
                            header.setMinHeight(Tokens::componentShelfHeaderHeight * s);
                            header.setMaxHeight(Tokens::componentShelfHeaderHeight * s);
                          }});
      row->addChild(ui::label({.out = &m_title, .text = i18n::tr("shelf.title"), .fontSize = Tokens::typeTitle2.size * s,
                               .fontWeight = static_cast<FontWeight>(Tokens::typeTitle2.weight),
                               .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      row->addChild(ui::label({.out = &m_count, .fontSize = Tokens::typeFootnote.size * s,
                               .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .flexGrow = 1.0F}));
      auto field = ui::searchCapsule({.out = &m_input, .placeholder = i18n::tr("shelf.search.files"), .scale = s,
                                      .clearButton = true, .onChange = onSearchChange});
      m_input->accessibleState().name = i18n::tr("shelf.search.name");
      m_searchPill = field.get();
      m_searchPill->setFlexGrow(1.0F);
      m_searchPill->setVisible(false);
      row->addChild(std::move(field));
      row->addChild(roundButton(&m_bundle, "stack-2", "shelf.drag-all-tooltip", {}));
      row->addChild(roundButton(&m_clear, "eraser", "shelf.clear", [this] { m_store.remove(m_ids); }));
      row->addChild(roundButton(&m_searchButton, "search", "shelf.search.open", [this] { setSearchOpen(!m_searchOpen); }));
      row->addChild(roundButton(&m_expand, "arrows-maximize", "shelf.browse", [this] { setExpanded(true); }));
      body->addChild(std::move(row));
    }
    if (m_glass) {
      createBoards(*body);
      setRoot(std::move(body));
      return;
    }
    auto grid = [&](bool held) {
      return ui::virtualGridView({
          .out = held ? &m_tray : &m_grid, .contentScale = s,
          .minCellWidth = (held ? (m_expanded ? Tokens::componentShelfBrowseCardWidth : Tokens::componentShelfCardWidth)
                                : Tokens::componentShelfBrowseTileWidth) * s,
          .cellHeight = (held ? Tokens::componentShelfCardHeight
                              : m_expanded ? Tokens::componentShelfBrowseTileHeight : Tokens::componentShelfCellHeight) * s,
          .squareCells = false,
          .columnGap = (held ? Tokens::spaceP8 : Tokens::spaceP4) * s, .rowGap = (held ? Tokens::spaceP8 : Tokens::spaceP4) * s,
          .overscanRows = 0,
          .strip = held && !m_expanded,
          .adapter = held          ? static_cast<VirtualGridAdapter*>(m_parked.get())
                     : m_expanded ? static_cast<VirtualGridAdapter*>(m_browse.get())
                                  : m_cards.get(),
          .flexGrow = 1,
          .configure = [s, ring](VirtualGridView& view) {
            view.setFillWidth(true);
            view.focusArea()->setFocusable(true);
            view.scrollView().setViewportPaddingH(ring);
            view.scrollView().setViewportPaddingV(ring);
            view.scrollView().setEdgeFade(Tokens::spaceP24 * s);
          },
      });
    };
    if (!m_expanded) {
      auto row = ui::row({.out = &m_heldRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fillWidth = true,
                          .visible = false});
      row->addChild(grid(true));
      const float slotHeight = Tokens::componentShelfCardHeight * s;
      auto slot = ui::column({.out = &m_dropSlot, .align = FlexAlign::Center, .justify = FlexJustify::Center,
                              .gap = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Accent, 0.25F),
                              .radius = Style::scaledRadius(Tokens::radiusR16, s), .border = colorSpecFromRole(ColorRole::Accent),
                              .borderWidth = 2.0F * s, .minWidth = Tokens::componentShelfCardWidth * s, .minHeight = slotHeight,
                              .maxHeight = slotHeight, .visible = false});
      slot->addChild(ui::glyph({.glyph = "inbox", .glyphSize = Tokens::sizeSymbolL * s,
                                .color = colorSpecFromRole(ColorRole::Label1)}));
      slot->addChild(ui::label({.text = i18n::tr("shelf.drop-release"), .fontSize = Tokens::typeFootnote.size * s,
                                .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      row->addChild(std::move(slot));
      body->addChild(std::move(row));
    }
    auto tabs = ui::row({.out = &m_tabsRow, .align = FlexAlign::Center, .fillWidth = true, .configure = [ring](Flex& row) {
                           row.setPadding(0.0F, ring);
                         }});
    tabs->addChild(ui::segmented({
        .out = &m_tabs,
        .options = std::vector<ui::SegmentedOption>{{i18n::tr("shelf.places.recent")}, {i18n::tr("shelf.places.downloads")},
                                                    {i18n::tr("shelf.places.screenshots")}},
        .scale = s, .equalSegmentWidths = true, .flexGrow = 1.0F,
        .onChange = [this](std::size_t index) { if (index != std::size_t(m_tab)) select(static_cast<Tab>(index)); },
        .configure = [](Segmented& control) { control.setGlassThumb(true); },
    }));
    body->addChild(std::move(tabs));
    auto path = ui::row({.out = &m_pathRow, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .fillWidth = true});
    path->addChild(ui::button({.out = &m_back, .glyph = "arrow-left", .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("shelf.browser.back"),
                              .onClick = [this] { browseBack(); }}));
    path->addChild(ui::button({.out = &m_parent, .glyph = "arrow-up", .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("shelf.browser.parent"),
                              .onClick = [this] { goBrowse(m_browseDirectory.parent_path()); }}));
    path->addChild(ui::button({.out = &m_placesMenu, .text = i18n::tr("shelf.browser.places"), .glyph = "folders",
                              .fontSize = Tokens::typeCaption.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                              .variant = ButtonVariant::Tonal, .onClick = [this] { openPlacesMenu(); }}));
    path->addChild(ui::row({.out = &m_crumbs, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * s,
                            .clipChildren = true, .flexGrow = 1}));
    if (m_expanded) {
      path->addChild(ui::button({.out = &m_more, .glyph = "external-link", .controlHeight = Tokens::componentButtonHeightM * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("shelf.open-in-files"),
                                .onClick = [this] { showAll(); }}));
    }
    m_pathRow->setVisible(m_expanded);
    if (!m_expanded) body->addChild(std::move(path));
    auto scope = ui::row({.out = &m_scopeRow, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fillWidth = true});
    scope->addChild(ui::segmented({.out = &m_scopeControl,
                                  .options = std::vector<ui::SegmentedOption>{{i18n::tr("shelf.browser.this-location")},
                                                                              {i18n::tr("shelf.browser.this-pc")}},
                                  .fontSize = Tokens::typeCaption.size * s, .scale = s,
                                  .compact = true,
                                  .onChange = [this](std::size_t i) { setSearchScope(i == 1); },
                                  .configure = [](Segmented& control) {
                                    control.setGlassThumb(true);
                                    control.setOptionTooltip(1, i18n::tr("shelf.browser.indexed-tooltip"));
                                  }}));
    scope->addChild(ui::label({.out = &m_scopeNote, .text = i18n::tr("shelf.browser.indexed-only"),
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
      places->addChild(ui::button({.out = &m_onShelfButton, .text = onShelfText(0), .glyph = "inbox",
                                   .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                   .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost,
                                   .onClick = [this] { showOnShelf(true); }}));
      places->addChild(ui::label({.text = i18n::tr("shelf.browser.places"), .fontSize = Tokens::typeCaption.size * s,
                                 .color = colorSpecFromRole(ColorRole::Label2)}));
      for (std::size_t i = 0; i < kPlaceNames.size(); ++i) {
        places->addChild(ui::button({.out = &m_placeButtons[i], .text = i18n::tr(kPlaceNames[i]), .glyph = kPlaceGlyphs[i],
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
      results->addChild(ui::button({.out = &m_retryIndex, .text = i18n::tr("shelf.browser.retry-index"), .glyph = "refresh",
                                    .fontSize = Tokens::typeCaption.size * s, .controlHeight = Tokens::componentButtonHeightM * s,
                                    .variant = ButtonVariant::Ghost, .visible = false,
                                    .onClick = [this] { requestIndexed(); }}));
      results->addChild(grid(false));
      results->addChild(grid(true));
      content->addChild(std::move(results));
      body->addChild(std::move(content));
    }
    if (!m_expanded) {
      const float height = Tokens::componentShelfDropButtonHeight * s;
      m_grid->setEndRoom(height + Tokens::spaceP8 * s);
      m_grid->scrollView().setScrollbarVisible(false);
      // Opaque: files scroll under it.
      auto drop = ui::row({.out = &m_dropButton, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * s,
                           .paddingH = Tokens::spaceP16 * s, .fill = colorSpecFromRole(ColorRole::Popover), .radius = height * 0.5F,
                           .border = colorSpecFromRole(ColorRole::Stroke), .minHeight = height, .maxHeight = height,
                           .participatesInLayout = false, .onClick = [this] { pasteClipboard(); },
                           .hoverFill = colorSpecFromRole(ColorRole::SolidRegular)});
      drop->addChild(ui::glyph({.glyph = "inbox", .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label1)}));
      drop->addChild(ui::label({.text = i18n::tr("shelf.drop-hint"), .fontSize = Tokens::typeBody.size * s,
                                .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      drop->addChild(ui::label({.text = i18n::tr("shelf.paste-hint"), .fontSize = Tokens::typeFootnote.size * s,
                                .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
      body->addChild(std::move(drop));
    }
    setRoot(std::move(body));
  }

  void ShelfPanel::createBoards(Flex& body) {
    const float s = contentScale();
    m_named = {};
    const auto row = [s](VirtualGridView** out, float width, VirtualGridAdapter* files) {
      auto view = ui::virtualGridView({.out = out, .contentScale = s, .minCellWidth = width * s, .squareCells = false,
                                       .columnGap = Tokens::spaceP8 * s, .overscanRows = 0, .strip = true, .adapter = files});
      view->focusArea()->setFocusable(true);
      view->scrollView().setViewportPaddingH(Tokens::spaceP16 * s);
      view->scrollView().setViewportPaddingV(ring() * s);
      view->scrollView().setScrollbarVisible(false);
      view->setParticipatesInLayout(false);
      return view;
    };
    // Things stand on the surface of their board, so each board draws first.
    auto held = std::make_unique<Ledge>(s, i18n::tr("shelf.board.held"), std::function<void()>{});
    held->setParticipatesInLayout(false);
    m_heldLedge = held.get();
    body.addChild(std::move(held));
    auto slot = ui::row({.out = &m_dropSlot, .align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = Tokens::spaceP8 * s,
                         .radius = Style::scaledRadius(Tokens::radiusR8, s), .visible = false, .participatesInLayout = false,
                         .onClick = [this] { pasteClipboard(); }});
    slot->addChild(ui::glyph({.glyph = "inbox", .glyphSize = Tokens::sizeSymbol * s,
                              .color = colorSpecFromRole(ColorRole::Label1)}));
    slot->addChild(ui::label({.out = &m_dropText, .fontSize = Tokens::typeFootnote.size * s,
                              .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
    body.addChild(std::move(slot));
    body.addChild(row(&m_tray, Tokens::componentShelfCoverWidth, m_kept.get()));

    auto rest = std::make_unique<Node>();
    rest->setParticipatesInLayout(false);
    m_rest = rest.get();
    for (const auto tab : kTabs) {
      auto& board = m_boards[at(tab)];
      board.loaded = false;
      auto ledge = std::make_unique<Ledge>(s, i18n::tr(kBoardNames[at(tab)]), [this, tab] { openPlace(tab); });
      board.ledge = ledge.get();
      rest->addChild(std::move(ledge));
      rest->addChild(ui::label({.out = &board.empty, .fontSize = Tokens::typeFootnote.size * s,
                                .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1, .visible = false}));
      rest->addChild(row(&board.grid, tab == Tab::Screenshots ? Tokens::componentShelfFrameWidth : Tokens::componentShelfCoverWidth,
                         board.files.get()));
    }
    body.addChild(std::move(rest));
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
    // Browse hides the held row until On Shelf is chosen, so the keyboard starts on the folder grid there.
    m_inTray = !m_expanded && !m_store.files().entries().empty();
    m_keyRing = false;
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
      m_query = std::move(previous.query);
      m_input->setValue(m_query);
      setSearchOpen(!m_query.empty());
      if (m_glass) {
        for (const auto tab : kTabs) {
          displayBoard(tab, std::move(previous.listings[at(tab)]), false);
          m_boards[at(tab)].grid->scrollView().setScrollOffset(previous.offsets[at(tab)]);
        }
      } else {
        m_tabs->setSelectedIndex(at(m_tab));
        display(std::move(previous.listings[at(m_tab)]));
        m_grid->scrollView().setScrollOffset(previous.offsets[at(m_tab)]);
      }
      choose(previous.inTray && !m_ids.empty(), previous.index, false);
      syncBrowseChrome();
      requestList();
    } else {
      syncBrowseChrome();
      if (m_glass && context == "downloads") m_inTray = false;
      select(context == "downloads" ? Tab::Downloads : Tab::Recent);
    }
    watchFolders();
    m_pending = m_thumbnails.subscribePendingUpload([this] {
      if (m_open) PanelManager::instance().requestUpdateOnly();
    });
    m_target = PanelManager::instance().wlSurface();
    if (auto* dnd = m_wayland.dragAndDrop(); dnd && m_target) {
      dnd->setTarget(m_target, {
          .motion = [this](float x, float y) {
            if (m_tray->visible() && m_tray->containsScene(x, y)) m_tray->scrollView().dragHover(m_hover, x, y);
            else if (m_grid != nullptr && m_grid->visible() && m_grid->containsScene(x, y)) m_grid->scrollView().dragHover(m_hover, x, y);
            else m_hover.reset();
            const bool receive = m_store.canReceive();
            if (receive != m_dropArmed) armDrop(receive);
            return receive ? DragAndDrop::Copy : DragAndDrop::None;
          },
          .leave = [this] { m_hover.reset(); armDrop(false); },
      });
      auto receiver = m_store.receiver([](float, float) { return true; });
      receiver.released = [this] { m_hover.reset(); armDrop(false); };
      dnd->setReceiver(m_target, std::move(receiver));
    }
  }

  void ShelfPanel::onClose() {
    m_open = false;
    m_expanded = false;
    m_onShelf = false;
    m_dropArmed = false;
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
    m_settle.stop();
    for (const auto id : std::exchange(m_watches, {})) m_dirs->unwatch(id);
    m_hover.reset();
    m_pending.disconnect();
    if (auto* dnd = m_wayland.dragAndDrop(); dnd && m_target) dnd->clearTarget(m_target);
    m_target = nullptr;
    m_press.reset();
    m_leave.stop();
    m_named = {};
    releaseImages();
  }

  bool ShelfPanel::isContextActive(std::string_view context) const {
    if (context == kExpandedContext) return m_expanded;
    if (context == kCompactContext) return !m_expanded;
    return context.empty() || (context == "downloads" ? m_tab == Tab::Downloads : m_tab == Tab::Recent);
  }

  InputArea* ShelfPanel::initialFocusArea() const {
    if (!m_open) return nullptr;
    return m_inTray ? m_tray->focusArea() : grid().focusArea();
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
    const bool any = !m_ids.empty();
    if (m_expanded) {
      m_onShelfButton->setText(onShelfText(m_ids.size()));
      m_tray->setVisible(m_onShelf);
      if (m_onShelf) syncResultsHeading();
    } else {
      m_count->setText(any && !m_glass ? itemsText(m_ids.size()) : std::string{});
      m_bundle->setVisible(any && !m_searchOpen);
      m_clear->setVisible(any && !m_searchOpen);
      if (!m_glass) syncHeldRow();
    }
    if (m_glass) {
      m_heldLedge->setTitle(m_ids.size() > kFullRow ? i18n::tr("shelf.board.held-count", "count", m_ids.size())
                                                    : i18n::tr("shelf.board.held"));
      // A cover that joined the held ones no longer offers to keep its file.
      for (auto& board : m_boards) board.grid->notifyDataChanged();
      syncDropSlot();
    }
    m_tray->notifyDataChanged();
    choose(m_inTray && any, m_selectedIndex, focusTray && !any);
    if (m_glass) leaveEmptyBoard();
  }

  void ShelfPanel::travel(Node& tile, const fs::path& path, float enter) {
    auto* motion = tile.animationManager();
    if (motion) motion->cancelForOwner(&tile);
    tile.setTranslation(0.0F, 0.0F);
    if (!motion || !m_reflow) return;
    const auto previous = m_previous.find(path);
    const bool inserting = previous == m_previous.end();
    const float dx = inserting ? 0.0F : previous->second.first - tile.x();
    const float dy = inserting ? enter : previous->second.second - tile.y();
    tile.setTranslation(dx, dy);
    motion->animateSpatial(1.0F, 0.0F, Style::spring(Tokens::springMove),
                           [node = &tile, dx, dy](float t) { node->setTranslation(dx * t, dy * t); }, {}, &tile);
  }

  void ShelfPanel::syncDropSlot() {
    const bool any = !m_ids.empty();
    m_dropSlot->setVisible(!any || m_dropArmed);
    m_dropText->setVisible(!any);
    m_dropText->setText(i18n::tr(m_dropArmed ? "shelf.drop-release" : "shelf.board.held-empty"));
    m_dropSlot->setFill(m_dropArmed ? colorSpecFromRole(ColorRole::Accent, 0.25F) : colorSpecFromRole(ColorRole::Fill1));
    m_dropSlot->setBorder(colorSpecFromRole(m_dropArmed ? ColorRole::Accent : ColorRole::Label3), m_dropArmed ? scaled(2.0F) : 1.0F);
    const float dash = m_dropArmed ? 0.0F : scaled(Tokens::spaceP4);
    m_dropSlot->setBorderDash(dash, dash);
    m_heldLedge->setEnd(any && !m_dropArmed ? i18n::tr("shelf.drag-all") : std::string{});
    m_tray->setVisible(any);
  }

  void ShelfPanel::syncHeldRow() {
    const bool any = !m_ids.empty();
    const bool shown = any || m_dropArmed;
    if (shown != m_heldRow->visible() && m_open && m_tabsRow->height() > 0.0F) {
      m_listFrom = m_tabsRow->y() + m_tabsRow->translationY();
    }
    m_heldRow->setVisible(shown);
    m_tray->setVisible(any);
    m_dropSlot->setVisible(m_dropArmed);
    m_dropSlot->setFlexGrow(any ? 0.0F : 1.0F);
    const float ring = scaled(2.0F + Tokens::spaceP2);
    m_heldRow->setPadding(0.0F, m_dropArmed ? ring : 0.0F, 0.0F, any ? 0.0F : ring);
  }

  void ShelfPanel::armDrop(bool armed) {
    if (m_dropArmed == armed) return;
    m_dropArmed = armed;
    if (m_onShelfButton != nullptr) m_onShelfButton->setSelected(armed || m_onShelf);
    if (m_glass && m_rest != nullptr) armBoards(armed);
    if (!m_expanded && m_heldRow != nullptr) {
      syncHeldRow();
      m_dropButton->setVisible(!armed);
      const auto recede = [this](float opacity) {
        m_tabsRow->setOpacity(opacity);
        m_grid->setOpacity(opacity);
      };
      const float target = armed ? Tokens::componentShelfReceding : 1.0F;
      if (auto* motion = m_layout->animationManager(); motion != nullptr && m_open) {
        const auto& spring = armed ? Tokens::springFadeOut : Tokens::springFade;
        m_recede = motion->drive(m_recede, m_grid->opacity(), target, Style::spring(spring), recede,
                                 [this, recede, target] { m_recede = 0; recede(target); }, m_layout);
        if (armed) {
          motion->cancelForOwner(m_dropSlot);
          motion->animateSpring(0.0F, 1.0F, Style::spring(Tokens::springFade),
                                [slot = m_dropSlot](float shown) { slot->setOpacity(shown); }, {}, m_dropSlot);
        }
      } else {
        recede(target);
      }
    }
    if (m_open) PanelManager::instance().requestLayout();
  }

  void ShelfPanel::armBoards(bool armed) {
    syncDropSlot();
    m_tray->notifyDataChanged();
    if (armed) m_tray->scrollView().setScrollOffset(0.0F);
    auto* motion = m_open ? m_layout->animationManager() : nullptr;
    const auto recede = [this](float opacity) { m_rest->setOpacity(opacity); };
    // The held covers step aside, so the new one has its place at the front, where it will stand.
    const auto shift = [this](float x) { m_tray->setTranslation(x, 0.0F); };
    const float dim = armed ? Tokens::componentShelfReceding : 1.0F;
    const float aside = armed ? scaled(Tokens::componentShelfCoverWidth + Tokens::spaceP8) * (Style::rtl() ? -1.0F : 1.0F) : 0.0F;
    if (motion != nullptr) {
      m_recede = motion->drive(m_recede, m_rest->opacity(), dim, Style::spring(armed ? Tokens::springFadeOut : Tokens::springFade),
                               recede, [this, recede, dim] { m_recede = 0; recede(dim); }, m_layout);
      m_shift = motion->drive(m_shift, m_tray->translationX(), aside, Style::spring(Tokens::springMove), shift,
                              [this, shift, aside] { m_shift = 0; shift(aside); }, m_layout, 0.0F, Unit::Px, true);
      motion->cancelForOwner(m_dropSlot);
      m_dropSlot->setOpacity(1.0F);
      if (armed && !m_ids.empty()) {
        motion->animateSpring(0.0F, 1.0F, Style::spring(Tokens::springFade),
                              [slot = m_dropSlot](float shown) { slot->setOpacity(shown); }, {}, m_dropSlot);
      }
    } else {
      recede(dim);
      shift(aside);
    }
  }

  void ShelfPanel::requestPreviews() {
    if (!m_open || std::exchange(m_queued, true)) return;
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_queued = false;
      if (m_open) PanelManager::instance().requestUpdateOnly();
    });
  }

  void ShelfPanel::pointAt(Named item, bool over) {
    if (over) {
      m_leave.stop();
      m_named = item;
    } else if (m_named == item && !m_leave.active()) {
      m_leave.start(kNameLinger, [this] {
        m_named = {};
        requestPreviews();
      });
    }
  }

  void ShelfPanel::nameOnBoards() {
    // The pointer comes first; without it a board names what the arrow keys are on.
    const Named keys = m_keyRing ? Named{m_inTray ? kHeldBoard : static_cast<int>(m_tab), m_selectedIndex} : Named{};
    const Named named = m_named.board ? m_named : keys;
    const auto say = [&](int index, Ledge& ledge, std::size_t count, const auto& describe) {
      std::pair<std::string, std::string> shown;
      if (named.board == index && named.index < count && !m_dropArmed) shown = describe(named.index);
      static const bool trace = std::getenv("DESK_SHELF_GEOMETRY") != nullptr;
      if (trace && shown.first != ledge.said()) std::fprintf(stderr, "shelf named %d %s\n", index, shown.first.c_str());
      ledge.say(std::move(shown.first), std::move(shown.second));
    };
    say(kHeldBoard, *m_heldLedge, m_held.size(), [this](std::size_t i) { return caption(m_store.detail(m_held[i]), m_held[i]); });
    for (const auto tab : kTabs) {
      const auto& board = m_boards[at(tab)];
      say(static_cast<int>(tab), *board.ledge, board.listing.paths.size(), [&](std::size_t i) {
        const auto info = i < board.listing.infos.size() ? board.listing.infos[i] : nullptr;
        return std::pair{board.listing.name(i), info ? formatFileSize(info->size) : std::string{}};
      });
    }
  }

  void ShelfPanel::setSearchOpen(bool open) {
    if (m_expanded || m_searchOpen == open) return;
    m_searchOpen = open;
    m_searchPill->setVisible(open);
    m_title->setVisible(!open);
    m_count->setVisible(!open);
    m_bundle->setVisible(!open && !m_ids.empty());
    m_clear->setVisible(!open && !m_ids.empty());
    m_searchButton->setGlyph(open ? "x" : "search");
    m_searchButton->setTooltip(i18n::tr(open ? "shelf.search.close" : "shelf.search.open"));
    auto& manager = PanelManager::instance();
    if (open) {
      manager.focusArea(m_input->inputArea());
    } else {
      m_search.stop();
      if (!m_query.empty()) {
        m_query.clear();
        m_input->setValue("");
        if (m_glass) for (const auto tab : kTabs) displayBoard(tab, m_last[at(tab)], false);
        else display(m_last[static_cast<std::size_t>(m_tab)]);
        requestList();
      }
      choose(!m_ids.empty() && m_inTray, m_selectedIndex, false);
      manager.focusArea(initialFocusArea());
    }
    manager.requestLayout();
  }

  void ShelfPanel::pasteClipboard() {
    auto* dnd = m_wayland.dragAndDrop();
    if (!dnd) return;
    const auto& types = Store::acceptedTypes();
    if (dnd->ownsSelection()) {
      dnd->readOwnedSelection(types, [this, alive = std::weak_ptr(m_alive)](const std::string& mime, std::string bytes) {
        if (!alive.expired() && !mime.empty() && !bytes.empty()) m_store.paste(mime, std::move(bytes));
      });
      return;
    }
    std::size_t limit = 0;
    for (const auto& mime : types) limit = std::max(limit, byteLimit(mime));
    dnd->readSelection(types, [this, alive = std::weak_ptr(m_alive), seq = m_sequence](const auto& mime, auto bytes) {
      if (alive.expired() || !m_open || seq != m_sequence) return;
      if (mime.empty()) m_toast.showProblem(i18n::tr("shelf.paste-nothing"));
      else m_store.paste(mime, std::move(bytes));
    }, limit + 1);
  }

  void ShelfPanel::showInFiles(const fs::path& path) {
    auto& manager = PanelManager::instance();
    manager.requestActivationToken("shelf", [this, path, alive = std::weak_ptr(m_alive)](const auto& token) {
      if (!alive.expired() && m_store.enabled()) m_manager.showItem(path, token);
    });
    manager.closePanelById("shelf");
  }

  void ShelfPanel::showOnShelf(bool show) {
    if (!m_expanded) return;
    m_onShelf = show;
    m_onShelfButton->setSelected(show);
    m_tray->setVisible(show);
    m_grid->setVisible(!show);
    m_scopeRow->setVisible(!show);
    m_back->setVisible(!show);
    m_parent->setVisible(!show);
    m_crumbs->setVisible(!show);
    m_status->setVisible(!show && !m_status->text().empty());
    syncResultsHeading();
    choose(show && !m_ids.empty(), 0, true);
    PanelManager::instance().requestLayout();
  }

  void ShelfPanel::copySelection() {
    auto* dnd = m_wayland.dragAndDrop();
    const auto& paths = m_inTray ? m_held : listing().paths;
    if (!dnd || m_selectedIndex >= paths.size()) return;
    const auto kind = m_inTray ? m_store.detail(paths[m_selectedIndex]).kind : Kind::File;
    auto payload = m_inTray ? m_store.payload({m_ids[m_selectedIndex]}) : filePayload(paths[m_selectedIndex]);
    if (payload.mimes.empty() ||
        !dnd->setSelection(m_wayland.lastInputSerial(), {.mimeTypes = std::move(payload.mimes), .data = std::move(payload.data),
                                                         .dataLater = std::move(payload.later)})) {
      m_toast.showProblem(i18n::tr(kind == Kind::Text ? "shelf.copy-text-failed"
                                   : kind == Kind::Link ? "shelf.copy-link-failed" : "shelf.copy-file-failed"));
      return;
    }
    if (kind == Kind::Text) m_toast.show(i18n::tr("shelf.copied"));
    else if (kind == Kind::Link) m_toast.show(i18n::tr("shelf.link-copied"));
  }

  void ShelfPanel::activateHeld(std::size_t index) {
    if (index >= m_held.size()) return;
    const auto& detail = m_store.detail(m_held[index]);
    if (detail.kind == Kind::Link) {
      if (!net::openInBrowser(detail.url)) m_toast.showProblem(i18n::tr("shelf.open-link-failed"));
      else PanelManager::instance().closePanelById("shelf");
    } else if (detail.kind == Kind::Text) {
      copySelection();
    } else {
      open(m_held[index]);
    }
  }

  void ShelfPanel::select(Tab tab) {
    m_tab = tab;
    if (!m_glass) m_tabs->setSelectedIndex(static_cast<std::size_t>(tab));
    m_query.clear();
    m_input->setValue("");
    m_search.stop();
    clearPress();
    if (m_expanded) {
      goBrowse(m_browseLocations[static_cast<std::size_t>(tab)].value_or(
          folder(tab, m_config.config().shell.screenshot.directory)), false);
      return;
    }
    if (m_glass) {
      for (const auto place : kTabs) displayBoard(place, m_last[at(place)], false);
      choose(m_inTray, 0, false);
      requestList();
      return;
    }
    display(m_last[static_cast<std::size_t>(tab)]);
    if (m_listing.paths.empty()) m_status->setText(i18n::tr("shelf.status.loading"));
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
    if (m_glass) {
      const auto request = ++m_sequence;
      for (const auto tab : kTabs) {
        BlockingPool::instance().run<Listing>(
            m_alive, [tab, screenshots = m_config.config().shell.screenshot.directory, query = m_query] {
              return list(tab, screenshots, query);
            }, [this, request, tab](Listing result) {
              if (!m_open || request != m_sequence) return;
              if (m_query.empty()) m_last[at(tab)] = result;
              m_boards[at(tab)].loaded = true;
              displayBoard(tab, std::move(result), m_query.empty());
              leaveEmptyBoard();
              PanelManager::instance().requestLayout();
            });
      }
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

  void ShelfPanel::displayBoard(Tab tab, Listing result, bool refresh) {
    auto& board = m_boards[at(tab)];
    std::optional<std::size_t> selected;
    const bool current = !m_inTray && m_tab == tab;
    if (refresh && current && m_selectedIndex < board.listing.paths.size()) {
      const auto item = std::ranges::find(result.paths, board.listing.paths[m_selectedIndex]);
      if (item != result.paths.end()) selected = static_cast<std::size_t>(item - result.paths.begin());
    }
    board.listing = std::move(result);
    const bool empty = board.listing.paths.empty();
    board.empty->setVisible(empty && board.loaded);
    board.empty->setText(i18n::tr(m_query.empty() ? kBoardEmpty[at(tab)] : "shelf.status.no-matches"));
    board.grid->setVisible(!empty);
    board.grid->notifyDataChanged();
    if (!selected && !refresh) board.grid->scrollView().setScrollOffset(0.0F);
    if (current) choose(false, selected.value_or(0), false);
  }

  void ShelfPanel::leaveEmptyBoard() {
    if (m_inTray || !m_boards[at(m_tab)].loaded || !listing().paths.empty()) return;
    const auto next = std::ranges::find_if(kTabs, [this](Tab tab) { return !m_boards[at(tab)].listing.paths.empty(); });
    if (next == kTabs.end()) return;
    const bool focused = onGrid(PanelManager::instance().inputDispatcher().focusedArea());
    m_tab = *next;
    choose(false, 0, focused);
  }

  bool ShelfPanel::onGrid(const InputArea* area) const {
    if (area == nullptr) return false;
    if (area == m_tray->focusArea()) return true;
    if (!m_glass) return area == m_grid->focusArea();
    return std::ranges::any_of(m_boards, [&](const auto& board) { return board.grid->focusArea() == area; });
  }

  void ShelfPanel::openPlace(Tab tab) {
    m_tab = tab;
    setExpanded(true);
  }

  void ShelfPanel::watchFolders() {
    if (m_dirs == nullptr) return;
    std::vector<std::filesystem::path> folders{
        folder(Tab::Downloads, {}), folder(Tab::Screenshots, m_config.config().shell.screenshot.directory), recording::folder()
    };
    std::ranges::sort(folders);
    const auto same = std::ranges::unique(folders);
    folders.erase(same.begin(), same.end());
    for (const auto& dir : folders) {
      const auto id = m_dirs->watch(dir, [this](DirectoryWatcher::Event event, const std::string&, const std::string&) {
        // A download changes its file many times a second; only a name that comes or goes, or a finished write, counts.
        if (event != DirectoryWatcher::Event::Changed) m_settle.start(kFolderSettle, [this] { listChanged(); });
      }, DirectoryWatcher::Follow::Path);
      if (id >= 0) m_watches.push_back(id);
    }
  }

  void ShelfPanel::listChanged() {
    // Browse follows its folder by itself, and results of the index stand until the next search.
    if (!m_open || m_browseView || m_searchIndexed) return;
    const auto* dnd = m_wayland.dragAndDrop();
    if (m_press || (dnd != nullptr && dnd->dragging())) {
      m_settle.start(kFolderSettle, [this] { listChanged(); });
      return;
    }
    requestList();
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
    m_status->setText(i18n::tr(!m_query.empty() ? "shelf.status.no-matches"
                               : m_expanded && !m_browseDirectory.empty() ? "shelf.status.folder-empty" : "shelf.status.no-files"));
    if (m_expanded) {
      m_grid->setSections(m_listing.starts, scaled(2.0F * Tokens::spaceP8 + Tokens::typeFootnote.line));
    } else {
      const bool pictures = m_tab == Tab::Screenshots;
      const bool lead = m_query.empty();
      m_grid->setColumns(pictures ? 2 : 3);
      m_grid->setCellHeight(scaled(pictures ? Tokens::componentShelfPictureHeight : Tokens::componentShelfCellHeight));
      m_grid->setColumnGap(scaled(Tokens::spaceP8));
      m_grid->setRowGap(scaled(pictures ? Tokens::spaceP8 : Tokens::spaceP12));
      m_grid->setLead(!lead ? 0.0F : scaled(pictures ? Tokens::componentShelfPictureLeadHeight : Tokens::componentShelfLeadHeight));
      m_grid->setSections(lead && !pictures ? std::vector<std::size_t>{0, 1} : std::vector<std::size_t>{},
                          scaled(Tokens::typeFootnote.line + Tokens::spaceP8));
    }
    m_grid->notifyDataChanged();
    if (!selected && !(refresh && m_inTray)) m_grid->scrollView().setScrollOffset(0);
    if (!m_inTray) choose(false, selected.value_or(0), false);
  }

  void ShelfPanel::choose(bool tray, std::size_t index, bool focus) {
    const auto count = tray ? m_held.size() : listing().paths.size();
    m_inTray = tray;
    m_selectedIndex = count ? std::min(index, count - 1) : 0;
    m_tray->setSelectedIndex(tray && count ? std::optional(m_selectedIndex) : std::nullopt, focus);
    const auto selected = !tray && count ? std::optional(m_selectedIndex) : std::nullopt;
    if (!m_glass) m_grid->setSelectedIndex(selected, focus);
    else for (const auto tab : kTabs) m_boards[at(tab)].grid->setSelectedIndex(tab == m_tab ? selected : std::nullopt, focus);
    if (focus) PanelManager::instance().focusArea(initialFocusArea());
  }

  void ShelfPanel::showKeyRing(bool show) {
    if (std::exchange(m_keyRing, show) == show || m_expanded) return;
    if (!m_glass) return m_grid->notifyDataChanged();
    m_tray->notifyDataChanged();
    for (auto& board : m_boards) board.grid->notifyDataChanged();
  }

  void ShelfPanel::releaseImages() {
    for (const auto& [path, pixels] : m_visible) m_thumbnails.release(path, pixels);
    m_visible.clear();
  }

  void ShelfPanel::syncImages(Renderer& renderer) {
    if (!m_open) return;
    (void)m_thumbnails.uploadPending(renderer.textureManager());
    decltype(m_visible) next;
    // The file's preview; invalid while it has none, or past the limit.
    const auto claim = [&](const std::string& path, int pixels) -> TextureHandle {
      const std::pair wanted{path, pixels};
      if (!std::ranges::contains(next, wanted)) {
        if (next.size() == kMaxPreviews) return {};
        next.push_back(wanted);
        if (!std::ranges::contains(m_visible, wanted)) (void)m_thumbnails.acquire(path, pixels);
      }
      return m_thumbnails.peek(path, pixels);
    };
    // The covers in view of one board: a first page read here, or a thumbnail.
    const auto dress = [&](VirtualGridView& view) {
      if (!view.visible()) return;
      const float offset = view.scrollView().scrollOffset();
      for (const auto i : view.indicesInRect(offset, 0.0F, offset + view.width(), view.height())) {
        auto* cover = static_cast<Cover*>(view.nodeForIndex(i));
        if (cover == nullptr) continue;
        const int pixels = cover->previewPixels();
        const bool reads = pixels > 0 && hasFirstPage(*cover->info());
        const auto path = cover->path().string();
        const auto handle = pixels > 0 && !reads ? claim(path, pixels) : TextureHandle{};
        cover->showPreview(renderer, handle, pixels > 0 && !reads && m_thumbnails.pending(path, pixels),
                           reads ? m_pages.get(cover->path(), *cover->info()) : nullptr);
        if (cover->layoutDirty()) cover->layout(renderer);
      }
    };
    if (m_glass) {
      dress(*m_tray);
      for (auto& board : m_boards) dress(*board.grid);
      nameOnBoards();
      for (auto* ledge : {m_heldLedge, m_boards[0].ledge, m_boards[1].ledge, m_boards[2].ledge}) {
        if (ledge->layoutDirty()) ledge->layout(renderer);
      }
    }
    if (!m_glass && m_tray->visible()) {
      for (std::size_t i = 0; i < m_held.size(); ++i) {
        auto* card = static_cast<Card*>(m_tray->nodeForIndex(i));
        if (!card) continue;
        const auto& detail = m_store.detail(m_held[i]);
        const bool file = detail.kind == Kind::File && !detail.directory;
        const auto handle = file ? claim(m_held[i].string(), kPixels) : TextureHandle{};
        const bool photo = handle.id.valid();
        card->photo->setVisible(photo);
        if (photo) card->photo->setExternalTexture(renderer, handle);
        const bool drawn = detail.kind == Kind::File && !photo && detail.info != nullptr;
        card->art->setVisible(drawn);
        if (drawn && card->boundArt != detail.info) {
          card->art->bind(renderer, *detail.info, m_held[i], nullptr);
          card->boundArt = detail.info;
        }
        card->chip->setVisible(photo && !card->chipText->text().empty());
        if (card->chip->visible()) {
          const float s = contentScale();
          const float pad = Tokens::spaceP4 * s;
          card->chipText->measure(renderer);
          const float chipW = card->chipText->width() + 2.0F * pad;
          const float chipH = Tokens::typeCaption.line * s;
          card->chip->setSize(chipW, chipH);
          card->chip->setPosition(card->photo->x() + pad, card->photo->y() + card->photo->height() - chipH - pad);
          card->chipText->setPosition(pad, 0.0F);
        }
      }
    }
    if (!m_glass) {
      auto* view = m_grid;
      const auto& paths = m_listing.paths;
      const float offset = view->scrollView().scrollOffset();
      for (const auto i : view->visible() ? view->indicesInRect(0, offset, view->width(), offset + view->height())
                                          : std::vector<std::size_t>{}) {
        auto* tile = view->nodeForIndex(i);
        if (!tile || i >= paths.size()) continue;
        Files& files = m_expanded ? static_cast<Files&>(*m_browse) : *m_cards;
        files.showPreview(renderer, *tile, i, m_listing.isDirectory(i) ? TextureHandle{}
                                                                      : claim(paths[i].string(), files.previewPixels(*tile)));
        if (tile->layoutDirty()) tile->layout(renderer);
      }
    }
    for (const auto& held : m_visible) if (!std::ranges::contains(next, held)) m_thumbnails.release(held.first, held.second);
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
        m_expand->setText(collapseLabel ? i18n::tr("shelf.collapse") : std::string{});
        m_expand->accessibleState().name = i18n::tr("shelf.collapse-name");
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
    if (m_listMotion != 0 && !m_listFrom) m_listFrom = m_tabsRow->y() + m_tabsRow->translationY();
    m_layout->layout(renderer);
    if (m_glass) {
      layoutBoards(renderer, width, height);
    } else if (!m_expanded) {
      m_dropButton->measure(renderer, {});
      m_dropButton->layout(renderer);
      m_dropButton->setPosition(std::round((width - m_dropButton->width()) * 0.5F),
                                height - scaled(Tokens::spaceP12) - m_dropButton->height());
      if (const auto from = std::exchange(m_listFrom, std::nullopt)) {
        // In panel coordinates: a file dropped mid-way moves the resting place, and the motion goes on from where it is.
        const auto slide = [this](float y) {
          const float offset = y - m_tabsRow->y();
          m_tabsRow->setTranslation(0.0F, offset);
          m_grid->setTranslation(0.0F, offset);
          // The list's lower edge stays at the panel's.
          m_grid->scrollView().showRoom(0.0F, -offset);
        };
        const float rest = m_tabsRow->y();
        if (auto* motion = m_layout->animationManager(); motion != nullptr && (m_listMotion != 0 || *from != rest)) {
          slide(*from);
          m_listMotion = motion->drive(m_listMotion, *from, rest, Style::spring(Tokens::springMove), slide,
                                       [this, slide] { m_listMotion = 0; slide(m_tabsRow->y()); }, m_layout, 0.0F,
                                       Unit::Px, true);
        }
      }
    }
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
    const auto control = [&](const char* name, const Node* node, float moved = 0.0F) {
      Node::absolutePosition(node, x, y);
      y -= moved;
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
        control("on-shelf", m_onShelfButton);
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
      control("search-open", m_searchButton);
    }
    if (m_glass) {
      traceBoards(static_cast<float>(rect->x) - left, static_cast<float>(rect->y) - top);
      return;
    }
    if (!m_expanded) {
      control("drop", m_dropButton);
      constexpr std::array names{"recent", "downloads", "screenshots"};
      for (std::size_t i = 0; i < names.size(); ++i) control(names[i], m_tabs->segment(i), m_tabsRow->translationY());
    }
    // Where they rest, also while the list still moves there.
    float trayTop = 0, tabTop = 0, listTop = 0;
    Node::absolutePosition(m_tray, x, trayTop);
    Node::absolutePosition(m_tabs, x, tabTop);
    Node::absolutePosition(m_grid, x, listTop);
    std::fprintf(stderr, "shelf tray-layout %zu %d %.1f %.1f %.1f %.1f %.2f\n", m_ids.size(), m_tray->visible(),
                 m_tray->height(), trayTop, tabTop - m_tabsRow->translationY(), listTop - m_grid->translationY(),
                 contentScale());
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

  void ShelfPanel::layoutBoards(Renderer& renderer, float width, float height) {
    // On a short panel the boards move together, and the covers give up some of their page.
    const float ledge = scaled(Tokens::componentShelfLedgeTop + Tokens::componentShelfLedgeFront);
    const float last = height - scaled(Tokens::componentShelfBoardFoot) - ledge;
    const float feet = scaled(Tokens::componentShelfLedgeTop * 0.5F);
    const float fullPitch = scaled(Tokens::componentShelfBoardPitch), fullCover = scaled(Tokens::componentShelfCoverHeight);
    // The held covers stand clear of the header. A cover loses what the pitch loses, so the held board counts as one more.
    const float first = scaled(Tokens::componentShelfHeaderHeight + Tokens::componentShelfCoverLift + ring()) - feet;
    const float pitch = std::min(fullPitch, (last - first - fullCover + fullPitch) / static_cast<float>(kTabs.size() + 1));
    const float coverH = std::max(1.0F, fullCover - (fullPitch - pitch));
    const float cellH = coverH + scaled(Tokens::componentShelfCoverLift);
    const float gridH = cellH + 2.0F * scaled(ring());
    const auto place = [&](float top, Ledge& board, VirtualGridView& view) {
      board.setPosition(0.0F, top);
      board.setSize(width, ledge);
      board.layout(renderer);
      view.setCellHeight(cellH);
      view.setPosition(0.0F, top + feet + scaled(ring()) - gridH);
      view.setSize(width, gridH);
      view.layout(renderer);
    };
    const float heldTop = last - pitch * static_cast<float>(kTabs.size());
    place(heldTop, *m_heldLedge, *m_tray);
    const bool gap = !m_ids.empty();
    const float inset = scaled(Tokens::spaceP16);
    const float slotW = gap ? scaled(Tokens::componentShelfCoverWidth) : width - 2.0F * inset;
    const float slotH = gap ? coverH : coverH - scaled(Tokens::spaceP16);
    m_dropSlot->setPosition(Style::rtl() ? width - inset - slotW : inset, heldTop + feet - slotH);
    m_dropSlot->setSize(slotW, slotH);
    m_dropSlot->layout(renderer);
    m_rest->setSize(width, height);
    for (const auto tab : kTabs) {
      const float top = last - pitch * static_cast<float>(kTabs.size() - 1 - at(tab));
      auto& board = m_boards[at(tab)];
      place(top, *board.ledge, *board.grid);
      board.empty->measure(renderer);
      board.empty->setPosition((width - board.empty->width()) * 0.5F, top - board.empty->height() - scaled(Tokens::spaceP12));
    }
    m_layout->setClipChildren(true);
    m_layout->setClipRadii(Radii(Style::scaledRadius(Tokens::componentSheetRadius, contentScale())));
  }

  // For the tests, as doLayout: where the boards and their files are, moved by the panel's place on the output.
  void ShelfPanel::traceBoards(float dx, float dy) {
    float x = 0, y = 0;
    constexpr std::array names{"recent", "downloads", "screenshots"};
    const auto control = [&](const char* name, const Node* node) {
      Node::absolutePosition(node, x, y);
      std::fprintf(stderr, "shelf control %s %d %d\n", name, int(x + dx + node->width() / 2), int(y + dy + node->height() / 2));
    };
    if (m_dropSlot->visible()) control("drop", m_dropSlot);
    else if (const auto* place = m_tray->nodeForIndex(m_held.size())) control("drop", place);
    for (const auto tab : kTabs) {
      const auto& [files, found, loaded, view, ledge, empty] = m_boards[at(tab)];
      control(names[at(tab)], ledge->button());
      Node::absolutePosition(view, x, y);
      std::fprintf(stderr, "shelf board %s %zu %.1f %.1f\n", names[at(tab)], found.paths.size(), y, view->height());
    }
    // The held board's covers, its front edge and the board under it.
    float trayTop = 0, boardTop = 0, listTop = 0;
    Node::absolutePosition(m_tray, x, trayTop);
    Node::absolutePosition(m_heldLedge, x, boardTop);
    Node::absolutePosition(m_boards[at(m_tab)].grid, x, listTop);
    std::fprintf(stderr, "shelf tray-layout %zu %d %.1f %.1f %.1f %.1f %.2f\n", m_ids.size(), m_tray->visible(),
                 m_tray->height(), trayTop, boardTop, listTop, contentScale());
    for (const auto tab : kTabs) {
      const auto& board = m_boards[at(tab)];
      std::fprintf(stderr, "shelf results compact %zu %d %d\n", board.listing.paths.size(), int(m_layout->height()), int(m_layout->height()));
      if (!board.grid->visible()) continue;
      const float offset = board.grid->scrollView().scrollOffset();
      for (const auto i : board.grid->indicesInRect(offset, 0, offset + board.grid->width(), board.grid->height())) {
        if (i >= board.listing.paths.size() || !board.grid->absoluteAnchorForIndex(i, x, y)) continue;
        std::fprintf(stderr, "shelf result %s %d %d\n", board.listing.name(i).c_str(), int(x + dx), int(y + dy));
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
    m_dragPayload = {};
    m_dragIds.clear();
    m_hover.reset();
    m_parked->onPointerCancel();
    m_browse->onPointerCancel();
    m_cards->onPointerCancel();
    m_kept->onPointerCancel();
    for (auto& board : m_boards) board.files->onPointerCancel();
  }

  void ShelfPanel::syncBrowseChrome() {
    if (m_glass) return;
    m_tabs->setVisible(!m_expanded);
    m_pathRow->setVisible(m_expanded);
    m_scopeRow->setVisible(m_expanded);
    if (!m_expanded) return;
    m_input->setPlaceholder(i18n::tr(m_searchIndexed ? "shelf.search.pc"
                                     : m_browseDirectory.empty() ? "shelf.search.recent" : "shelf.search.folder"));
    m_scopeNote->setVisible(m_searchIndexed);
    const bool recent = m_browseDirectory.empty();
    if (m_recentScopeLabel != recent) {
      m_scopeControl->clearOptions();
      m_scopeControl->addOption(i18n::tr(recent ? "shelf.browser.recent-only" : "shelf.browser.this-folder"));
      m_scopeControl->addOption(i18n::tr("shelf.browser.this-pc"));
      m_scopeControl->setOptionTooltip(1, i18n::tr("shelf.browser.indexed-tooltip"));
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
    if (m_onShelf) {
      m_resultsTitle->setText(i18n::tr(m_ids.empty() ? "shelf.on-shelf-empty" : "shelf.on-shelf"));
      m_resultsCount->setVisible(!m_ids.empty());
      m_resultsCount->setText(itemsText(m_ids.size()));
      return;
    }
    const auto folderLabel = m_browseDirectory.empty() ? i18n::tr("shelf.places.recent")
          : m_browseDirectory == fs::path(g_get_home_dir()) ? i18n::tr("shelf.places.home") : displayPath(m_browseDirectory.filename());
    m_resultsTitle->setText(!m_query.empty() ? i18n::tr("shelf.browser.results-for", "query", m_query)
                            : m_searchIndexed ? i18n::tr("shelf.browser.this-pc") : folderLabel);
    const auto count = m_listing.paths.size();
    m_resultsCount->setVisible(!m_query.empty() && count > 0);
    m_resultsCount->setText(i18n::trp(m_searchIndexed ? "shelf.browser.shown" : "shelf.browser.matches", static_cast<long>(count)));
  }

  void ShelfPanel::refreshBreadcrumbs() {
    while (!m_crumbs->children().empty()) (void)m_crumbs->removeChild(m_crumbs->children().back().get());
    const float s = contentScale();
    if (m_browseDirectory.empty()) {
      m_crumbs->addChild(ui::label({.text = i18n::tr("shelf.places.recent"), .fontSize = Tokens::typeBody.size * s,
                                    .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      return;
    }
    std::vector<std::pair<fs::path, std::string>> parts;
    const fs::path home(g_get_home_dir());
    const auto relative = m_browseDirectory.lexically_relative(home);
    const bool inHome = !relative.empty() && *relative.begin() != "..";
    auto path = inHome ? home : m_browseDirectory.root_path();
    parts.emplace_back(path, inHome ? i18n::tr("shelf.places.home") : path.string());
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
    if (!m_open || !m_expanded || m_store.draggingOut()) return;
    switch (place) {
      case 0: goBrowse(fs::path(g_get_home_dir())); break;
      case 1: m_tab = Tab::Downloads; goBrowse(folder(m_tab, {})); break;
      case 2: m_tab = Tab::Recent; goBrowse({}); break;
      case 3: m_tab = Tab::Screenshots; goBrowse(folder(m_tab, m_config.config().shell.screenshot.directory)); break;
      default: break;
    }
  }

  void ShelfPanel::openPlacesMenu() {
    if (!m_open || !m_expanded || m_store.draggingOut() || m_placesMenu == nullptr) return;
    constexpr std::int32_t kOnShelf = -2;
    std::vector<ContextMenuControlEntry> entries;
    entries.push_back({.id = kOnShelf, .label = onShelfText(m_ids.size()), .glyph = "inbox"});
    for (std::size_t i = 0; i < kPlaceNames.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i), .label = i18n::tr(kPlaceNames[i]), .glyph = kPlaceGlyphs[i]});
    }
    PanelManager::instance().openPanelMenu(std::move(entries), *m_placesMenu, scaled(Tokens::componentShelfRailWidth + Tokens::spaceP24),
        [this, alive = std::weak_ptr(m_alive), surface = m_target](std::int32_t place) {
          if (alive.expired() || surface != m_target) return;
          if (place == kOnShelf) showOnShelf(true);
          else if (place >= 0) choosePlace(static_cast<std::size_t>(place));
        });
  }

  void ShelfPanel::browseBack() {
    if (m_backHistory.empty()) return;
    auto previous = std::move(m_backHistory.back());
    m_backHistory.pop_back();
    goBrowse(std::move(previous), true, false);
  }

  bool ShelfPanel::setExpanded(bool expanded) {
    if (!m_open || !m_store.enabled() || m_store.draggingOut() || m_transitionPending || m_expanded == expanded) return false;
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
      if (!m_open || !m_store.enabled() || m_store.draggingOut() || manager.wlSurface() != active ||
          manager.attachedPanelOutput() != output || m_wayland.findOutputByWl(output) == nullptr ||
          !manager.isOpenPanel("shelf")) return;
      auto anchor = manager.activePanelRect();
      if (expanded) {
        m_browseBounds = bounds;
        m_compactAnchor = anchor;
        m_compactView = CompactView{.tab = m_tab, .query = m_query, .listings = {}, .inTray = m_inTray, .index = m_selectedIndex, .offsets = {}};
        for (const auto tab : kTabs) {
          if (!m_glass && tab != m_tab) continue;
          m_compactView->listings[at(tab)] = m_glass ? m_boards[at(tab)].listing : m_listing;
          m_compactView->offsets[at(tab)] = (m_glass ? *m_boards[at(tab)].grid : *m_grid).scrollView().scrollOffset();
        }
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
    if (!m_open || !m_expanded || m_store.draggingOut()) return;
    if (!dir.empty() && !validPath(dir)) return;
    dir = dir.lexically_normal();
    if (rememberBack && dir != m_browseDirectory) {
      if (m_backHistory.size() == 64) m_backHistory.erase(m_backHistory.begin());
      m_backHistory.push_back(m_browseDirectory);
    }
    if (m_onShelf) showOnShelf(false);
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
    m_status->setText(i18n::tr("shelf.status.loading"));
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
    if (!m_open || !m_expanded || m_store.draggingOut() || m_searchIndexed == indexed) return;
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
    m_status->setText(i18n::tr("shelf.status.index-unavailable"));
    m_retryIndex->setVisible(true);
    PanelManager::instance().requestLayout();
  }

  void ShelfPanel::requestIndexed() {
    if (!m_open || !m_expanded || !m_searchIndexed || m_store.draggingOut()) return;
    invalidateSearch();
    clearPress();
    display({});
    if (m_query.empty()) {
      m_status->setText(i18n::tr("shelf.status.index-hint"));
      PanelManager::instance().requestLayout();
      return;
    }
    m_status->setText(i18n::tr("shelf.status.index-searching"));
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
      if (m_listing.paths.empty()) m_status->setText(i18n::tr("shelf.status.index-none"));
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
      case FileModel::Status::Loading: m_status->setText(i18n::tr("shelf.status.loading")); break;
      case FileModel::Status::Missing: m_status->setText(i18n::tr("shelf.status.missing")); break;
      case FileModel::Status::Denied: m_status->setText(i18n::tr("shelf.status.denied")); break;
      case FileModel::Status::Error: m_status->setText(i18n::tr("shelf.status.unreadable")); break;
      case FileModel::Status::Ready: break;
    }
    PanelManager::instance().requestLayout();
  }

  bool ShelfPanel::handleGlobalKey(std::uint32_t key, std::uint32_t mods, bool pressed, bool preedit) {
    if (!pressed || preedit || !m_open || !m_store.enabled() || m_store.draggingOut()) return false;
    auto& manager = PanelManager::instance();
    auto* focused = manager.inputDispatcher().focusedArea();
    if (KeySymbol::isEscape(key) && m_searchOpen) {
      setSearchOpen(false);
      return true;
    }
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
      setSearchOpen(true);
      manager.focusArea(m_input->inputArea());
      return true;
    }
    if (focused == m_input->inputArea()) {
      if (!KeySymbol::isDown(key)) return false;
      showKeyRing(true);
      if (m_glass) m_tab = Tab::Recent;
      choose(false, 0, true);
      if (m_glass) leaveEmptyBoard();
      return true;
    }
    if (mods == KeyMod::Ctrl && key == XKB_KEY_z) return m_toast.undo(m_undoReceipt);
    if (mods == KeyMod::Ctrl && key == XKB_KEY_v) {
      pasteClipboard();
      return true;
    }
    if (focused && !onGrid(focused)) return false;
    if (m_glass) followFocus(focused);
    const auto& paths = m_inTray ? m_held : listing().paths;
    if (m_selectedIndex >= paths.size()) return false;
    const bool directory = !m_inTray && listing().isDirectory(m_selectedIndex);
    if (mods == KeyMod::Ctrl && key == XKB_KEY_c && !directory) {
      copySelection();
      return true;
    }
    if (mods) return false;
    if (KeySymbol::isLeft(key) || KeySymbol::isRight(key) || KeySymbol::isUp(key) || KeySymbol::isDown(key)) showKeyRing(true);
    if (KeySymbol::isEnter(key)) {
      if (m_inTray) activateHeld(m_selectedIndex);
      else if (directory) goBrowse(paths[m_selectedIndex]);
      else open(paths[m_selectedIndex]);
    } else if (KeySymbol::isSpace(key) && !directory) {
      if (!m_preview || !m_preview->show(uri::fileUri(paths[m_selectedIndex].string()), "", true)) {
        m_toast.showProblem(i18n::tr("shelf.quick-look-unavailable"));
      }
    } else if (KeySymbol::isDelete(key) && m_inTray) {
      m_store.remove({m_ids[m_selectedIndex]});
      if (m_open) choose(m_inTray, m_selectedIndex, true);
    } else if (KeySymbol::isLeft(key)) choose(m_inTray, m_selectedIndex ? m_selectedIndex - 1 : 0, true);
    else if (KeySymbol::isRight(key)) choose(m_inTray, m_selectedIndex + 1, true);
    else if (KeySymbol::isUp(key) || KeySymbol::isDown(key)) {
      const bool down = KeySymbol::isDown(key);
      if (m_glass) {
        changeBoard(down);
        return true;
      }
      auto* grid = m_inTray ? m_tray : m_grid;
      // Compact: the held row sits above the results. Browse shows one of them at a time.
      if (auto next = grid->indexInNextRow(m_selectedIndex, down ? 1 : -1)) choose(m_inTray, *next, true);
      else if (!m_expanded && !m_inTray && !down && !m_ids.empty()) choose(true, 0, true);
      else if (!m_expanded && m_inTray && down && !m_listing.paths.empty()) choose(false, 0, true);
    } else return false;
    return true;
  }

  // The Tab key moves the focus alone; the arrow keys go on from the board it is on.
  void ShelfPanel::followFocus(const InputArea* focused) {
    if (focused == nullptr || focused == initialFocusArea()) return;
    if (focused == m_tray->focusArea()) return choose(true, 0, false);
    for (const auto tab : kTabs) {
      if (focused != m_boards[at(tab)].grid->focusArea()) continue;
      m_tab = tab;
      choose(false, 0, false);
    }
  }

  // Up and down go to the board next to this one that holds anything, to the thing nearest across.
  void ShelfPanel::changeBoard(bool down) {
    const int step = down ? 1 : -1;
    for (int next = (m_inTray ? kHeldBoard : static_cast<int>(m_tab)) + step; next >= kHeldBoard && next < static_cast<int>(kTabs.size());
         next += step) {
      const bool tray = next == kHeldBoard;
      auto& from = m_inTray ? *m_tray : grid();
      auto& to = tray ? *m_tray : *m_boards[static_cast<std::size_t>(next)].grid;
      const auto count = tray ? m_held.size() : m_boards[static_cast<std::size_t>(next)].listing.paths.size();
      if (count == 0) continue;
      float x = 0, first = 0, second = 0, y = 0;
      std::size_t index = 0;
      if (count > 1 && from.absoluteAnchorForIndex(m_selectedIndex, x, y) && to.absoluteAnchorForIndex(0, first, y) &&
          to.absoluteAnchorForIndex(1, second, y) && second != first) {
        index = static_cast<std::size_t>(std::clamp(std::lround((x - first) / (second - first)), 0L, static_cast<long>(count) - 1));
      }
      if (!tray) m_tab = kTabs[static_cast<std::size_t>(next)];
      return choose(tray, index, true);
    }
  }

  void ShelfPanel::onDrag(const ShellWaylandConnection::ShelfDrag& event) {
    if (m_store.outgoing(event.id, event.own, event.ended, event.dropped, event.alt)) return;
    m_edge.drag(event);
  }

  bool ShelfPanel::interceptPointerEvent(const PointerEvent& event, float, float) {
    if (!m_open || !m_store.enabled() || m_store.draggingOut()) return false;
    if (event.type == PointerEvent::Type::Button && event.button == BTN_LEFT) {
      m_press.reset();
      if (!event.pressed) return false;
      m_dragIds.clear();
      m_dragPayload = {};
      const auto sx = static_cast<float>(event.sx), sy = static_cast<float>(event.sy);
      float x = 0, y = 0;
      if (m_bundle != nullptr && m_bundle->visible() && Node::mapFromScene(m_bundle, sx, sy, x, y) &&
          x >= 0 && y >= 0 && x < m_bundle->width() && y < m_bundle->height()) {
        m_dragIds = m_ids;
      } else if (auto i = m_tray->indexAtScene(sx, sy); m_tray->visible() && i && *i < m_ids.size()) {
        m_dragIds = {m_ids[*i]};
      } else if (m_glass && m_heldLedge->end()->visible() && Node::mapFromScene(m_heldLedge->end(), sx, sy, x, y) &&
                 x >= 0 && x < m_heldLedge->end()->width() && y >= 0 && y < m_heldLedge->end()->height()) {
        m_dragIds = m_ids;
      } else {
        const auto take = [&](const Listing& files, const VirtualGridView& view) {
          const auto row = view.visible() ? view.indexAtScene(sx, sy) : std::nullopt;
          if (row && *row < files.paths.size() && !files.isDirectory(*row)) m_dragPayload = filePayload(files.paths[*row]);
        };
        if (!m_glass) take(m_listing, *m_grid);
        else for (const auto& board : m_boards) take(board.listing, *board.grid);
        if (m_dragPayload.mimes.empty()) return false;
      }
      if (!m_dragIds.empty()) m_dragPayload = m_store.payload(m_dragIds);
      if (!m_dragPayload.mimes.empty()) m_press = event;
    } else if (event.type == PointerEvent::Type::Motion && m_press &&
               std::hypot(event.sx - m_press->sx, event.sy - m_press->sy) >= scaled(Style::dragStartThreshold)) {
      beginDrag();
      m_press.reset();
      return true;
    }
    return false;
  }

  void ShelfPanel::beginDrag() {
    auto& manager = PanelManager::instance();
    auto* dnd = m_wayland.dragAndDrop();
    if (!dnd || dnd->dragging() || !manager.wlSurface() || !m_press) return;
    if (auto* context = manager.renderContext()) {
      m_icon = DragIconSurface::fan(m_wayland, *context, static_cast<std::uint32_t>(std::ceil(scaled(Tokens::spaceP64))),
                                    std::max(1, int(std::ceil(contentScale()))),
                                    m_dragIds.size() > 1 ? m_store.fan() : std::vector<std::string>{});
    }
    auto* origin = manager.wlSurface();
    const bool started = m_store.dragOut(
        *dnd, origin, m_press->serial, std::move(m_dragIds), std::exchange(m_dragPayload, {}),
        m_icon ? m_icon->wlSurface() : nullptr, [this, alive = std::weak_ptr(m_alive)] {
          if (alive.expired()) return;
          m_icon.reset();
          m_edge.sync();
          PanelManager::instance().closePanelById("shelf");
        });
    if (started) manager.suspendInputForOutgoingDrag(origin);
    else m_icon.reset();
  }
}
