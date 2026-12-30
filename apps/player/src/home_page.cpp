#include "home_page.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "cover_art.h"
#include "i18n/i18n.h"
#include "music_library.h"
#include "platform/input_events.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "tokens/button.h"
#include "tokens/list.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <utility>

namespace {
  constexpr std::size_t kMostVideos = 6;
  constexpr std::size_t kMostAlbums = 12;
  constexpr float kAlbumArt = 116.0F; // at least
  constexpr float kWidestAlbum = 176.0F;
  constexpr float kWidestVideo = 320.0F;

  // Quieter than the heading it stands beside.
  Button::ButtonPalette quiet() {
    Button::ButtonPalette out;
    out.normal = {.bg = clearColorSpec(), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label2)};
    out.hover = {.bg = colorSpecFromRole(ColorRole::Fill1), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label1)};
    out.pressed = {.bg = colorSpecFromRole(ColorRole::Fill2), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::Label1)};
    out.disabled = out.normal;
    return out;
  }

  const float& kTilePadding = Tokens::spaceP8;
  const float& kTextGap = Tokens::spaceP4;
} // namespace

bool HomePage::any(const LibraryMedia& media) {
  return !media.watching.empty() || !media.music.albums().empty() || media.videos.count() > 0;
}

HomePage::HomePage(const LibraryMedia& media, std::shared_ptr<LibraryPlace> place, Host host, float scale)
    : m_media(media), m_place(std::move(place)), m_host(std::move(host)), m_scale(scale) {
  auto scroll = std::make_unique<ScrollView>();
  scroll->setContentScale(scale);
  // The covers start where the rows and the headings of the other pages do.
  scroll->setViewportPaddingH((Tokens::spaceP4 + Tokens::componentListRowInset - kTilePadding) * scale);
  scroll->setViewportPaddingV(Tokens::spaceP12 * scale);
  scroll->setFill(colorSpecFromRole(ColorRole::SolidRegular));
  scroll->clearBorder();
  scroll->setRadius(0.0F);
  scroll->bindState(&m_place->scroll);
  scroll->content()->setDirection(FlexDirection::Vertical);
  scroll->content()->setAlign(FlexAlign::Stretch);
  scroll->content()->setGap(Tokens::spaceP24 * scale);
  m_scroll = static_cast<ScrollView*>(addChild(std::move(scroll)));

  if (!media.watching.empty()) {
    Shelf& shelf = addShelf("player.home.watching", LibraryPage::Kind::Watching, media.watching.size());
    for (const WatchCard& card : media.watching | std::views::take(kMostVideos)) {
      addVideo(shelf, videoCard(card));
    }
  }
  if (const auto albums = latelyAdded(media.music); !albums.empty()) {
    Shelf& shelf = addShelf("player.home.lately", LibraryPage::Kind::Lately, albums.size());
    for (const std::size_t index : albums | std::views::take(kMostAlbums)) {
      addAlbum(shelf, index);
    }
  } else if (media.videos.count() > 0) {
    Shelf& shelf = addShelf("player.home.lately", LibraryPage::Kind::Videos, media.videos.count());
    for (const VideoFile* video : media.videos.newest(kMostVideos)) {
      addVideo(shelf, videoCard(*video, media), *video);
    }
  }
}

HomePage::Shelf& HomePage::addShelf(const char* title, LibraryPage::Kind all, std::size_t total) {
  const float s = m_scale;
  Shelf& shelf = *m_shelves.emplace_back(std::make_unique<Shelf>());
  shelf.total = total;
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
  auto heading = ui::row({.align = FlexAlign::Center, .paddingV = 0.0F, .paddingH = kTilePadding * s, .minHeight = Tokens::sizeControlM * s});
  heading->addChild(ui::label({.text = i18n::tr(title), .fontSize = Tokens::typeTitle2.size * s, .fontWeight = FontWeight::SemiBold,
                               .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End, .flexGrow = 1.0F}));
  heading->addChild(ui::button({.out = &shelf.all, .text = i18n::tr("player.home.all"), .fontSize = Tokens::typeBody.size * s,
                                .controlHeight = Tokens::sizeControlS * s, .customPalette = quiet(), .paddingH = Tokens::spaceP8 * s,
                                .radius = Style::scaledRadius(Tokens::componentButtonRadius, s),
                                .onClick = [this, all] { m_host.open({.kind = all}); }}));
  shelf.all->accessibleState().description = i18n::tr(title);
  box->addChild(std::move(heading));
  auto row = ui::row({.out = &shelf.row, .align = FlexAlign::Start, .wrap = true, .gap = 0.0F});
  box->addChild(std::move(row));
  m_scroll->content()->addChild(std::move(box));
  return shelf;
}

Flex& HomePage::addTile(Shelf& shelf, std::function<void()> onClick) {
  const float s = m_scale;
  Tile& tile = shelf.tiles.emplace_back();
  shelf.row->addChild(ui::button({.out = &tile.root, .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost,
                                  .padding = kTilePadding * s, .radius = Style::scaledRadius(Tokens::radiusR8 + kTilePadding, s),
                                  .onClick = std::move(onClick)}));
  tile.root->setFocusRingInset(true); // the page cuts off what stands out at its edge
  return *static_cast<Flex*>(tile.root->addChild(ui::column({.align = FlexAlign::Start, .gap = kTextGap * s})));
}

void HomePage::addAlbum(Shelf& shelf, std::size_t index) {
  const MusicAlbum& album = m_media.music.albums()[index];
  Flex& column = addTile(shelf, [this, page = albumPage(m_media.music, album)] { m_host.open(page); });
  Tile& tile = shelf.tiles.back();
  tile.album = index;
  tile.art = static_cast<CoverArt*>(column.addChild(std::make_unique<CoverArt>(m_scale)));
  auto area = ui::inputArea({});
  area->setParticipatesInLayout(false);
  auto* play = static_cast<CoverPlay*>(area->addChild(std::make_unique<CoverPlay>(m_scale)));
  area->setSize(play->width(), play->height());
  area->setCursorShape(CursorShape::Pointer);
  area->setTooltip(i18n::tr("player.library.play"));
  const auto over = [play, root = tile.root](bool on) {
    play->show(on, on);
    root->setHoveredVisual(on); // the pointer is still on the tile
  };
  area->setOnEnter([over](const InputArea::PointerData&) { over(true); });
  area->setOnLeave([over] { over(false); });
  area->setOnClick([this, page = albumPage(m_media.music, album)](const InputArea::PointerData&) { m_host.playAlbum(page); });
  tile.root->setOnEnter([play] { play->show(true, false); });
  tile.root->setOnLeave([play] { play->show(false, false); });
  tile.play = play;
  area->setZIndex(2); // over the button's own area
  tile.playArea = static_cast<InputArea*>(tile.root->addChild(std::move(area)));
  tile.text.emplace(column, m_scale);
  tile.root->accessibleState().name = album.title;
  tile.root->accessibleState().description = album.artist;
}

void HomePage::addVideo(Shelf& shelf, VideoCard card, std::optional<VideoFile> file) {
  Flex& column = addTile(shelf, [this, path = card.path] { m_host.watch(path); });
  Tile& tile = shelf.tiles.back();
  tile.picture = static_cast<VideoPicture*>(column.addChild(std::make_unique<VideoPicture>(m_media.pictures, m_scale)));
  tile.text.emplace(column, m_scale);
  tile.root->setOnRightClickWithPointer([this, path = card.path](float x, float y, std::uint32_t, std::uint32_t) { m_host.menu(path, x, y); });
  tile.root->accessibleState().name = card.name;
  tile.root->accessibleState().description = !card.detail.empty() ? card.detail : card.length;
  tile.card = std::move(card);
  tile.file = std::move(file);
}

void HomePage::fit(Renderer& renderer, Shelf& shelf, float room) {
  const float pad = 2.0F * kTilePadding * m_scale;
  const bool videos = shelf.tiles.front().picture != nullptr;
  std::size_t columns = videos ? VideoTile::columns(room, m_scale)
                               : static_cast<std::size_t>(std::max(1.0F, room / (kAlbumArt * m_scale + pad)));
  // A few take the room of more, but two do not grow over the page: a video that leaves does not change the others' size.
  constexpr std::size_t kFewVideos = 3;
  constexpr std::size_t kFewAlbums = 5;
  columns = std::min(columns, std::max(shelf.tiles.size(), videos ? kFewVideos : kFewAlbums));
  // A window as narrow as one video still shows a few of them.
  shelf.columns = columns;
  shelf.shown = std::min(shelf.tiles.size(), videos ? std::max<std::size_t>(columns, 3) / columns * columns : columns);
  const float cell = std::min(std::floor(room / static_cast<float>(columns)), (videos ? kWidestVideo : kWidestAlbum) * m_scale + pad);
  const float inner = cell - pad;
  for (std::size_t i = 0; i < shelf.tiles.size(); ++i) {
    Tile& tile = shelf.tiles[i];
    const bool shown = i < shelf.shown;
    tile.root->setVisible(shown);
    tile.root->setParticipatesInLayout(shown);
    if (!shown) {
      continue;
    }
    tile.root->setMinWidth(cell);
    tile.root->setMaxWidth(cell);
    if (tile.picture != nullptr) {
      tile.picture->show(renderer, tile.card, inner);
      tile.text->show(tile.card.name, tile.card.detail, inner);
    } else {
      const MusicAlbum& album = m_media.music.albums()[tile.album];
      tile.art->show(renderer, album.art, inner);
      const LayoutRect play = CoverPlay::placeOn(inner, m_scale);
      tile.playArea->setPosition(kTilePadding * m_scale + play.x, kTilePadding * m_scale + play.y);
      tile.play->layout(renderer);
      tile.text->show(album.title, album.artist, inner);
    }
  }
  const bool more = shelf.total > shelf.shown;
  shelf.all->setVisible(more);
  shelf.all->setParticipatesInLayout(more);
}

LayoutSize HomePage::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(),
                                          .height = constraints.hasMaxHeight ? constraints.maxHeight : height()});
}

void HomePage::doLayout(Renderer& renderer) {
  if (width() <= 0.0F || height() <= 0.0F) {
    return;
  }
  (void)m_media.pictures.uploadPending(renderer.textureManager());
  const float room = width() - 2.0F * m_scroll->viewportPaddingLeft();
  for (const auto& shelf : m_shelves) {
    fit(renderer, *shelf, room);
  }
  m_scroll->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = width(), .height = height()});
}

void HomePage::lengthsChanged() {
  for (const auto& shelf : m_shelves) {
    for (Tile& tile : shelf->tiles) {
      if (tile.file.has_value()) {
        tile.card = videoCard(*tile.file, m_media);
      }
    }
  }
  markLayoutDirty();
}

std::optional<HomePage::At> HomePage::at() const {
  for (std::size_t s = 0; s < m_shelves.size(); ++s) {
    const auto& tiles = m_shelves[s]->tiles;
    for (std::size_t i = 0; i < tiles.size(); ++i) {
      if (tiles[i].root->inputArea()->focused()) {
        return At{.shelf = s, .tile = i};
      }
    }
  }
  if (m_at.has_value() && m_at->shelf < m_shelves.size() && m_at->tile < std::max<std::size_t>(1, m_shelves[m_at->shelf]->shown)) {
    return m_at;
  }
  return std::nullopt;
}

InputArea* HomePage::focusArea() const noexcept {
  if (m_shelves.empty()) {
    return nullptr;
  }
  const At here = at().value_or(At{});
  return m_shelves[here.shelf]->tiles[here.tile].root->inputArea();
}

bool HomePage::holdsFocus(const InputArea* focus) const {
  return focus != nullptr && std::ranges::any_of(m_shelves, [focus](const auto& shelf) {
    return shelf->all->inputArea() == focus
        || std::ranges::any_of(shelf->tiles, [focus](const Tile& tile) { return tile.root->inputArea() == focus; });
  });
}

void HomePage::savePlace() {
  const auto here = at();
  m_place->focused = here.has_value() && m_shelves[here->shelf]->tiles[here->tile].root->inputArea()->focused();
}

bool HomePage::onKey(const KeyboardEvent& event) {
  constexpr std::uint32_t kChord = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
  if (!event.pressed || event.preedit || (event.modifiers & kChord) != 0 || m_shelves.empty()) {
    return false;
  }
  const auto here = at();
  const auto go = [&](At to) {
    m_at = to;
    m_scroll->requestScrollIntoView(m_shelves[to.shelf]->tiles[to.tile].root);
    m_scroll->markLayoutDirty();
    return true;
  };
  const bool up = KeySymbol::isUp(event.sym);
  const bool down = KeySymbol::isDown(event.sym);
  const bool left = KeySymbol::isLeft(event.sym);
  const bool right = KeySymbol::isRight(event.sym);
  if (up || down || left || right) {
    if (!here.has_value()) {
      return go({});
    }
    const Shelf& shelf = *m_shelves[here->shelf];
    if (left || right) {
      const bool back = left != Style::rtl();
      return go({.shelf = here->shelf, .tile = back ? here->tile - std::min<std::size_t>(here->tile, 1)
                                                    : std::min(here->tile + 1, shelf.shown - 1)});
    }
    const std::size_t line = here->tile / shelf.columns;
    // The same place across the page: the rows hold different numbers of tiles.
    const float across = (static_cast<float>(here->tile % shelf.columns) + 0.5F) / static_cast<float>(shelf.columns);
    if (down && (line + 1) * shelf.columns < shelf.shown) {
      return go({.shelf = here->shelf, .tile = std::min(here->tile + shelf.columns, shelf.shown - 1)});
    }
    if (up && line > 0) {
      return go({.shelf = here->shelf, .tile = here->tile - shelf.columns});
    }
    if (up ? here->shelf == 0 : here->shelf + 1 == m_shelves.size()) {
      return true;
    }
    const std::size_t to = up ? here->shelf - 1 : here->shelf + 1;
    const Shelf& other = *m_shelves[to];
    const auto column = static_cast<std::size_t>(across * static_cast<float>(other.columns));
    const std::size_t first = up ? (other.shown - 1) / other.columns * other.columns : 0;
    return go({.shelf = to, .tile = std::min(first + column, other.shown - 1)});
  }
  if (KeySymbol::isHome(event.sym)) {
    return go({});
  }
  if (KeySymbol::isEnd(event.sym)) {
    return go({.shelf = m_shelves.size() - 1, .tile = m_shelves.back()->shown - 1});
  }
  if (KeySymbol::isEnter(event.sym) && (event.modifiers & KeyMod::Shift) != 0 && here.has_value()) {
    const Tile& tile = m_shelves[here->shelf]->tiles[here->tile];
    if (tile.art == nullptr) {
      return false;
    }
    if (!event.repeat) {
      m_host.playAlbum(albumPage(m_media.music, m_media.music.albums()[tile.album]));
    }
    return true;
  }
  if (event.sym == XKB_KEY_Menu && here.has_value()) {
    const Tile& tile = m_shelves[here->shelf]->tiles[here->tile];
    if (tile.picture != nullptr) {
      float x = 0.0F;
      float y = 0.0F;
      Node::mapToScene(tile.root, tile.root->width() / 2.0F, tile.root->height() / 2.0F, x, y);
      m_host.menu(tile.card.path, x, y);
    }
    return true;
  }
  return false;
}
