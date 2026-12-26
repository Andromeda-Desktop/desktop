#include "media_tiles.h"

#include "cover_art.h"
#include "i18n/i18n.h"
#include "music_library.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/focus_ring.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/files/file_cells.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
  constexpr float kTileArt = 160.0F;
  constexpr float kVideoWidth = 200.0F; // of a video's picture, at least
  constexpr float kLineHeight = 4.0F;   // of the part that was watched
  constexpr float kOnPictureAlpha = 0.6F;
  constexpr float kPressedAlpha = 0.85F;
  constexpr float kPlaySide = 36.0F;

  const float& kTilePadding = Tokens::spaceP8; // two tiles side by side leave 16 between their pictures
  const float& kTextGap = Tokens::spaceP4;
} // namespace

void paintCell(Flex& cell, const CellState& state, float scale) {
  cell.setFill(state.selected ? selectionTint() : state.hovered ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec());
  cell.setBorder(state.ring ? focusRingColorSpec() : clearColorSpec(), state.ring ? Style::focusRingWidth * scale : 0.0F);
  cell.accessibleState().selected = state.selected;
}

TileText::TileText(Flex& tile, float scale) {
  const auto add = [&](ColorRole color, FontWeight weight, const auto& type) {
    auto* label = static_cast<Label*>(tile.addChild(ui::label({.fontSize = type.size * scale, .fontWeight = weight,
                                                               .color = colorSpecFromRole(color), .maxLines = 1,
                                                               .ellipsize = TextEllipsize::End})));
    label->setLineHeight(type.line * scale);
    return label;
  };
  name = add(ColorRole::Label1, FontWeight::SemiBold, Tokens::typeBody);
  detail = add(ColorRole::Label2, FontWeight::Normal, Tokens::typeFootnote);
}

void TileText::show(const std::string& nameText, const std::string& detailText, float width) {
  name->setText(nameText);
  detail->setText(detailText);
  detail->setVisible(!detailText.empty());
  detail->setParticipatesInLayout(!detailText.empty());
  for (Label* label : {name, detail}) {
    label->setMinWidth(width);
    label->setMaxWidth(width);
  }
}

float TileText::height(const Renderer& renderer, float scale, bool detail) {
  const auto line = [&](float height) { return std::round(height * scale * renderer.textScale()); };
  return kTextGap * scale + line(Tokens::typeBody.line) + (detail ? kTextGap * scale + line(Tokens::typeFootnote.line) : 0.0F);
}

namespace {
  void prepareTile(Flex& tile, float scale) {
    tile.setDirection(FlexDirection::Vertical);
    tile.setAlign(FlexAlign::Start);
    tile.setGap(kTextGap * scale);
    tile.setPadding(kTilePadding * scale);
    tile.setRadius(Style::scaledRadius(Tokens::radiusR8 + kTilePadding, scale));
    tile.accessibleState().role = AccessibleRole::ListItem;
  }

  void pressTile(Flex& tile, float pressScale) {
    tile.setTransformOrigin(tile.width() / 2.0F, tile.height() / 2.0F);
    tile.setScale(pressScale);
  }

  CoverArt* addArt(Flex& tile, float scale) {
    prepareTile(tile, scale);
    return static_cast<CoverArt*>(tile.addChild(std::make_unique<CoverArt>(scale)));
  }

  VideoPicture* addPicture(Flex& tile, ThumbnailService& pictures, float scale) {
    prepareTile(tile, scale);
    return static_cast<VideoPicture*>(tile.addChild(std::make_unique<VideoPicture>(pictures, scale)));
  }
} // namespace

CoverPlay::CoverPlay(float scale) {
  const float side = std::round(kPlaySide * scale);
  setSize(side, side);
  setParticipatesInLayout(false);
  m_circle = static_cast<Box*>(addChild(ui::box({.radius = side / 2.0F, .width = side, .height = side})));
  m_glyph = static_cast<Glyph*>(addChild(ui::glyph({.glyph = std::string("player-play-filled"), .glyphSize = Tokens::sizeSymbol * scale,
                                                    .color = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 1.0F))})));
  show(false, false);
}

LayoutRect CoverPlay::placeOn(float art, float scale) {
  const float side = std::round(kPlaySide * scale);
  const float inset = Tokens::spaceP8 * scale;
  return {.x = Style::rtl() ? inset : std::round(art - inset - side), .y = std::round(art - inset - side), .width = side, .height = side};
}

// Hidden it stays where it is: a node that comes and goes under the pointer would take the hover away and bring it back.
void CoverPlay::show(bool shown, bool over) {
  setOpacity(shown ? 1.0F : 0.0F);
  m_circle->setFill(fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, over ? kPressedAlpha : kOnPictureAlpha)));
}

void CoverPlay::doLayout(Renderer& renderer) {
  Node::doLayout(renderer);
  m_glyph->setPosition(std::round((width() - m_glyph->width()) / 2.0F), std::round((height() - m_glyph->height()) / 2.0F));
}

AlbumTile::AlbumTile(float scale) : m_scale(scale), m_art(addArt(*this, scale)), m_text(*this, scale) {
  m_play = static_cast<CoverPlay*>(m_art->addChild(std::make_unique<CoverPlay>(scale)));
}

bool AlbumTile::onPlay(float x, float y, float scale) {
  const LayoutRect play = CoverPlay::placeOn(kTileArt * scale, scale);
  const float inset = kTilePadding * scale;
  return x >= inset + play.x && x < inset + play.x + play.width && y >= inset + play.y && y < inset + play.y + play.height;
}

void AlbumTile::hoverPlay(bool over) { m_play->show(m_hovered || over, over); }

float AlbumTile::cellWidth(float scale) { return (kTileArt + 2.0F * kTilePadding) * scale; }

float AlbumTile::cellHeight(const Renderer& renderer, float scale) {
  return std::ceil((kTileArt + 2.0F * kTilePadding) * scale + TileText::height(renderer, scale, true));
}

void AlbumTile::bind(Renderer& renderer, const MusicAlbum& album, const CellState& state, float pressScale) {
  paintCell(*this, state, m_scale);
  accessibleState().name = album.title;
  accessibleState().description = album.artist;
  pressTile(*this, pressScale);
  m_art->show(renderer, album.art, kTileArt * m_scale);
  const LayoutRect play = CoverPlay::placeOn(kTileArt * m_scale, m_scale);
  m_play->setPosition(play.x, play.y);
  if (std::exchange(m_hovered, state.hovered) != state.hovered) {
    m_play->show(state.hovered, false);
  }
  m_text.show(album.title, album.artist, kTileArt * m_scale);
}

VideoPicture::VideoPicture(ThumbnailService& pictures, float scale) : m_pictures(pictures), m_scale(scale) {
  const float radius = Style::scaledRadiusSm(scale);
  m_plate = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Fill1), .radius = radius})));
  m_glyph = static_cast<Glyph*>(addChild(ui::glyph({.glyph = std::string("movie"), .glyphSize = Tokens::sizeSymbolL * scale,
                                                    .color = colorSpecFromRole(ColorRole::Label3)})));
  m_image = static_cast<Image*>(addChild(ui::image({.fit = ImageFit::Cover, .radius = radius, .visible = false})));
  // On any picture, light or dark: a dark line, and the watched part of it white.
  const float round = kLineHeight * scale / 2.0F;
  m_track = static_cast<Box*>(addChild(ui::box({.fill = fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, kOnPictureAlpha)), .radius = round, .visible = false})));
  m_seen = static_cast<Box*>(addChild(ui::box({.fill = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 1.0F)), .radius = round, .visible = false})));
  auto badge = ui::row({.out = &m_badge, .align = FlexAlign::Center, .paddingV = 0.0F, .paddingH = Tokens::spaceP8 * scale,
                        .radius = Tokens::typeFootnote.line * scale / 2.0F, .minHeight = Tokens::typeFootnote.line * scale, .visible = false});
  badge->setFill(fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, kOnPictureAlpha)));
  badge->addChild(ui::label({.out = &m_length, .fontSize = Tokens::typeCaption.size * scale, .fontWeight = FontWeight::SemiBold,
                             .fontFeatures = "tnum", .color = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 1.0F)), .maxLines = 1}));
  addChild(std::move(badge));
}

VideoPicture::~VideoPicture() { release(); }

void VideoPicture::release() {
  if (!m_path.empty()) {
    m_pictures.release(std::exchange(m_path, {}), m_px);
  }
}

float VideoPicture::heightFor(float width) { return std::round(width * 9.0F / 16.0F); }

void VideoPicture::show(Renderer& renderer, const VideoCard& card, float width, float height) {
  setSize(width, height > 0.0F ? height : heightFor(width));
  // The sizes that Files keeps its pictures in: one of them serves every width of a tile.
  const int px = width * renderer.renderScale() <= 256.0F ? 256 : 512;
  if (card.path.native() != m_path || px != m_px) {
    release();
    m_path = card.path.native();
    m_px = px;
    (void)m_pictures.acquire(m_path, m_px);
  }
  m_progress = card.progress;
  m_track->setVisible(card.progress >= 0.0F);
  m_seen->setVisible(card.progress >= 0.0F);
  m_badge->setVisible(!card.length.empty() && card.progress < 0.0F);
  m_length->setText(card.length);
  refresh(renderer);
  markLayoutDirty();
}

void VideoPicture::refresh(Renderer& renderer) {
  const TextureHandle handle = m_path.empty() ? TextureHandle{} : m_pictures.peek(m_path, m_px);
  const bool there = handle.id != 0 && handle.width > 0 && handle.height > 0;
  if (there) {
    m_image->setExternalTexture(renderer, handle);
  }
  m_image->setVisible(there);
  m_glyph->setVisible(!there);
}

void VideoPicture::doLayout(Renderer& renderer) {
  const float w = width();
  const float h = height();
  m_plate->setSize(w, h);
  m_image->setSize(w, h);
  const float inset = Tokens::spaceP8 * m_scale;
  const float line = kLineHeight * m_scale;
  const float room = std::max(0.0F, w - 2.0F * inset);
  m_track->setSize(room, line);
  m_track->setPosition(inset, h - inset - line);
  const float seen = std::clamp(room * m_progress, line, std::max(line, room));
  m_seen->setSize(seen, line);
  m_seen->setPosition(Style::rtl() ? inset + room - seen : inset, h - inset - line);
  if (m_badge->visible()) {
    const auto size = m_badge->measure(renderer, {});
    m_badge->arrange(renderer, {.x = Style::rtl() ? inset : w - inset - size.width, .y = h - inset - size.height,
                                .width = size.width, .height = size.height});
  }
  Node::doLayout(renderer);
  m_glyph->setPosition(std::round((w - m_glyph->width()) / 2.0F), std::round((h - m_glyph->height()) / 2.0F));
}

VideoTile::VideoTile(ThumbnailService& pictures, float scale)
    : m_scale(scale), m_picture(addPicture(*this, pictures, scale)), m_text(*this, scale) {}

std::size_t VideoTile::columns(float width, float scale) {
  return static_cast<std::size_t>(std::max(1.0F, width / ((kVideoWidth + 2.0F * kTilePadding) * scale)));
}

float VideoTile::cellHeight(const Renderer& renderer, float scale, float cellWidth, bool detail) {
  const float pad = 2.0F * kTilePadding * scale;
  return std::ceil(pad + VideoPicture::heightFor(std::floor(cellWidth - pad)) + TileText::height(renderer, scale, detail));
}

void VideoTile::bind(Renderer& renderer, const VideoCard& card, float cellWidth, const CellState& state, float pressScale) {
  paintCell(*this, state, m_scale);
  accessibleState().name = card.name;
  accessibleState().description = !card.detail.empty() ? card.detail : card.length;
  pressTile(*this, pressScale);
  const float inner = std::max(1.0F, std::floor(cellWidth - 2.0F * kTilePadding * m_scale));
  m_picture->show(renderer, card, inner);
  m_text.show(card.name, card.detail, inner);
}

std::string timeLeft(double seconds) {
  const auto minutes = static_cast<std::int64_t>(std::round(seconds / 60.0));
  if (minutes < 1) {
    return i18n::tr("player.home.left-moment");
  }
  if (minutes < 60) {
    return i18n::tr("player.home.left-minutes", "minutes", minutes);
  }
  return minutes % 60 == 0 ? i18n::tr("player.home.left-hours", "hours", minutes / 60)
                           : i18n::tr("player.home.left", "hours", minutes / 60, "minutes", minutes % 60);
}
