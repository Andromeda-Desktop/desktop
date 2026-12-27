#include "now_playing_page.h"

#include "cover_art.h"
#include "render/core/renderer.h"
#include "solid_text.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
  constexpr float kArt = 280.0F;
  constexpr float kArtMost = 340.0F; // beside the words
  constexpr float kArtLeast = 96.0F;
  constexpr float kBeside = 600.0F;  // the least width for the cover and the words
} // namespace

NowPlayingPage::NowPlayingPage(float scale) : m_scale(scale) {
  const float s = scale;
  setFlexGrow(1.0F);
  setClipChildren(true);
  m_fill = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::SolidRegular)})));
  m_art = static_cast<CoverArt*>(addChild(std::make_unique<CoverArt>(s)));
  addChild(ui::label({.out = &m_title, .fontSize = Tokens::typeTitle2.size * s, .fontWeight = FontWeight::SemiBold,
                      .maxLines = 1, .ellipsize = TextEllipsize::End}));
  addChild(ui::label({.out = &m_detail, .fontSize = Tokens::typeBody.size * s,
                      .maxLines = 1, .ellipsize = TextEllipsize::End}));
  paint();
  m_palette = paletteChanged().connect([this] { paint(); });
}

void NowPlayingPage::paint() {
  m_title->setColor(solidText(ColorRole::Label1));
  m_detail->setColor(solidText(ColorRole::Label2));
}

void NowPlayingPage::show(const NowPlaying& song) {
  m_song = song;
  m_title->setText(song.title);
  m_detail->setText(song.artist + (song.artist.empty() || song.album.empty() ? "" : ", ") + song.album);
  markLayoutDirty();
}

void NowPlayingPage::setLyrics(std::unique_ptr<LyricsView> lyrics) {
  if (m_lyrics != nullptr) {
    removeChild(std::exchange(m_lyrics, nullptr));
  }
  if (lyrics != nullptr) {
    m_lyrics = static_cast<LyricsView*>(addChild(std::move(lyrics)));
  }
  markLayoutDirty();
}

LayoutSize NowPlayingPage::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(),
                                          .height = constraints.hasMaxHeight ? constraints.maxHeight : height()});
}

void NowPlayingPage::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float h = height();
  const float edge = Tokens::spaceP24 * s;
  const float gap = Tokens::spaceP12 * s;
  const float names = gap + (Tokens::typeTitle2.line + Tokens::spaceP2 + Tokens::typeBody.line) * s;
  const bool beside = m_lyrics != nullptr && w >= kBeside * s;
  const bool song = m_lyrics == nullptr || beside;
  m_fill->setSize(w, h);
  for (Node* node : {static_cast<Node*>(m_art), static_cast<Node*>(m_title), static_cast<Node*>(m_detail)}) {
    node->setVisible(song);
  }
  m_detail->setVisible(song && !m_detail->text().empty());
  const float room = h - names - 2.0F * edge;
  const float art = std::round(std::max(kArtLeast * s, beside ? std::min({w * 0.34F, room, kArtMost * s})
                                                              : std::min({w - 2.0F * edge, room, kArt * s})));
  const float left = beside ? 2.0F * edge : std::round((w - art) / 2.0F);
  if (song) {
    m_art->show(renderer, m_song.art, art);
    m_title->setMaxWidth(beside ? art : w - 2.0F * edge);
    m_detail->setMaxWidth(beside ? art : w - 2.0F * edge);
  }
  Node::doLayout(renderer);
  if (song) {
    const float top = std::round(std::max(edge, (h - art - names) / 2.0F));
    const auto place = [&](Node& node, float y) {
      const LayoutSize size = node.measure(renderer, {});
      node.arrange(renderer, {.x = beside ? left : std::round((w - size.width) / 2.0F), .y = y, .width = size.width, .height = size.height});
      return y + size.height;
    };
    place(*m_art, top);
    const float under = place(*m_title, top + art + gap);
    place(*m_detail, under + Tokens::spaceP2 * s);
  }
  if (m_lyrics != nullptr) {
    const float x = beside ? left + art + 2.0F * edge : Tokens::spaceP16 * s;
    m_lyrics->arrange(renderer, {.x = x, .y = 0.0F, .width = std::max(1.0F, w - x - Tokens::spaceP16 * s), .height = h});
  }
}
