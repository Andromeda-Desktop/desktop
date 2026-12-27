#include "mini_player.h"

#include "cover_art.h"
#include "i18n/i18n.h"
#include "lyrics_view.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
  constexpr float kEdge = 12.0F;
  constexpr float kEnd = 18.0F;      // the seek line and the controls stand this far from the right
  constexpr float kButton = 28.0F;
  constexpr float kTool = 24.0F;
  constexpr float kTallArt = 48.0F;
  constexpr float kTallTop = 72.0F;  // the words begin here
  constexpr float kSeekLeast = 40.0F;
  constexpr float kPlate = 36.0F;

  // Label has a measure() of its own that hides this one.
  LayoutSize sizeOf(Node& node, Renderer& renderer) { return node.measure(renderer, LayoutConstraints{}); }
} // namespace

Button* MiniPlayer::add(Node& parent, const char* glyph, float glyphSize, float side, const char* tooltip, std::function<void()> action) {
  Button* out = nullptr;
  parent.addChild(ui::button({.out = &out, .glyph = std::string(glyph), .glyphSize = glyphSize * m_scale, .controlHeight = side * m_scale,
                              .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(tooltip), .minWidth = side * m_scale, .padding = 0.0F,
                              .radius = side * m_scale / 2.0F, .width = side * m_scale, .height = side * m_scale,
                              .onClick = std::move(action), .onEnter = [this] { m_host.over(); }}));
  return out;
}

MiniPlayer::MiniPlayer(float scale, std::unique_ptr<LyricsView> lyrics, Host host) : m_scale(scale), m_host(std::move(host)) {
  const float s = scale;
  setClipChildren(true);
  m_art = static_cast<CoverArt*>(addChild(std::make_unique<CoverArt>(s)));
  addChild(ui::label({.out = &m_title, .fontSize = Tokens::typeTitle3.size * s, .fontWeight = FontWeight::SemiBold,
                      .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End}));
  addChild(ui::label({.out = &m_artist, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                      .maxLines = 1, .ellipsize = TextEllipsize::End}));
  const bool words = lyrics != nullptr;
  if (words) {
    m_lyrics = static_cast<LyricsView*>(addChild(std::move(lyrics)));
  }
  m_previous = add(*this, "player-skip-back-filled", Tokens::sizeSymbol, kButton, "player.commands.player-previous", [this] { m_host.previous(); });
  m_play = add(*this, "player-play-filled", Tokens::sizeSymbolL, kButton, "player.commands.player-play-pause", [this] { m_host.playPause(); });
  m_next = add(*this, "player-skip-forward-filled", Tokens::sizeSymbol, kButton, "player.commands.player-next", [this] { m_host.next(); });

  auto toolbar = ui::node({});
  toolbar->setParticipatesInLayout(false);
  m_toolbar = toolbar.get();
  if (words) {
    m_plate = static_cast<Box*>(toolbar->addChild(ui::box({.fill = Style::windowGlassFill(1.0F), .border = colorSpecFromRole(ColorRole::Stroke),
                                                           .borderWidth = 0.5F * s, .radius = kPlate * s / 2.0F})));
  }
  auto seek = ui::slider({.out = &m_seek, .minValue = 0.0, .maxValue = 1.0, .step = 0.0, .trackHeight = Tokens::spaceP4 * s,
                          .thumbSize = Tokens::spaceP12 * s, .controlHeight = Tokens::spaceP16 * s,
                          .onDragEnd = [this] { m_host.seek(m_seek->value()); },
                          .configure = [](Slider& slider) { slider.setColors(ColorRole::Label1, ColorRole::Fill3); }});
  if (InputArea* area = seek->inputArea()) {
    area->accessibleState().name = i18n::tr("player.mini.place");
  }
  // In a tall window the seek line comes with the tools.
  (words ? m_toolbar : this)->addChild(std::move(seek));
  m_words = add(*m_toolbar, "message", Tokens::sizeSymbol, kTool, words ? "player.mini.hide-lyrics" : "player.mini.show-lyrics",
                [this] { m_host.lyrics(); });
  m_restore = add(*m_toolbar, "picture-in-picture-off", Tokens::sizeSymbol, kTool, "player.pip.restore", [this] { m_host.restore(); });
  m_close = add(*m_toolbar, "x", Tokens::sizeSymbol, kTool, "player.mini.close", [this] { m_host.close(); });
  addChild(std::move(toolbar));
  showTools(0.0F);
}

bool MiniPlayer::seeking() const { return m_seek->dragging(); }

bool MiniPlayer::setSong(const NowPlaying& song) {
  if (song == m_song) {
    return false;
  }
  m_song = song;
  m_title->setText(song.title);
  m_artist->setText(song.artist);
  m_artist->setVisible(!song.artist.empty());
  markLayoutDirty();
  return true;
}

bool MiniPlayer::setState(const State& state) {
  m_play->setGlyph(state.playing ? "player-pause-filled" : "player-play-filled");
  m_next->setEnabled(state.hasNext);
  m_seek->setEnabled(state.canSeek);
  return std::exchange(m_state, state) != state;
}

bool MiniPlayer::setPlace(double part) {
  if (m_seek->dragging() || std::abs(m_seek->value() - part) * m_seek->width() < 0.5) {
    return false;
  }
  m_seek->setValue(part);
  return true;
}

void MiniPlayer::showTools(float mix) {
  const bool room = (mix > 0.0F) != (m_tools > 0.0F);
  m_tools = mix;
  m_toolbar->setVisible(mix > 0.0F);
  m_toolbar->setOpacity(mix);
  if (room && m_lyrics == nullptr) {
    markLayoutDirty(); // the names make room for the tools
  }
}

LayoutSize MiniPlayer::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(),
                                          .height = constraints.hasMaxHeight ? constraints.maxHeight : height()});
}

void MiniPlayer::doLayout(Renderer& renderer) {
  if (m_lyrics != nullptr) {
    layoutTall(renderer);
  } else {
    layoutShort(renderer);
  }
}

// The title over the artist, around `middle`.
void MiniPlayer::placeSong(Renderer& renderer, float x, float middle, float end) {
  const float gap = Tokens::spaceP2 * m_scale;
  const float room = std::max(1.0F, end - x);
  m_title->setMaxWidth(room);
  m_artist->setMaxWidth(room);
  const LayoutSize title = sizeOf(*m_title, renderer);
  const LayoutSize artist = m_artist->visible() ? sizeOf(*m_artist, renderer) : LayoutSize{};
  const float all = title.height + (artist.height > 0.0F ? gap + artist.height : 0.0F);
  const float top = std::round(middle - all / 2.0F);
  m_title->arrange(renderer, {.x = std::round(x), .y = top, .width = std::min(room, title.width), .height = title.height});
  m_artist->arrange(renderer, {.x = std::round(x), .y = std::round(top + title.height + gap), .width = std::min(room, artist.width),
                               .height = artist.height});
}

void MiniPlayer::layoutShort(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float edge = kEdge * s;
  const float side = kButton * s;
  const float tool = kTool * s;
  const float art = std::max(1.0F, std::round(height() - 2.0F * edge));
  m_art->show(renderer, m_song.art, art);
  Node::doLayout(renderer);
  m_art->setPosition(edge, edge);

  const float text = edge + art + 14.0F * s;
  // No larger than its buttons: what it covers takes no clicks.
  const float tools = w - Tokens::spaceP8 * s - 3.0F * tool;
  m_toolbar->setPosition(std::round(tools), std::round(Tokens::spaceP8 * s));
  m_toolbar->setSize(3.0F * tool, tool);
  float at = 0.0F;
  for (Button* button : {m_words, m_restore, m_close}) {
    button->setPosition(std::round(at), 0.0F);
    at += tool;
  }
  const float row = std::round(height() * 0.70F);
  placeSong(renderer, text, height() * 0.37F, m_tools > 0.0F ? tools - Tokens::spaceP8 * s : w - kEnd * s);
  float x = text - (side - Tokens::sizeSymbol * s) / 2.0F; // the symbols, not their circles, stand under the names
  for (Button* button : {m_previous, m_play, m_next}) {
    button->setPosition(std::round(x), std::round(row - side / 2.0F));
    x += side + edge;
  }
  const float line = w - kEnd * s - x;
  m_seek->setVisible(line >= kSeekLeast * s);
  m_seek->setSize(std::max(1.0F, line), Tokens::spaceP16 * s);
  m_seek->setPosition(std::round(x), std::round(row - Tokens::spaceP8 * s));
}

void MiniPlayer::layoutTall(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float edge = kEdge * s;
  const float side = kButton * s;
  const float tool = kTool * s;
  const float art = std::round(kTallArt * s);
  m_art->show(renderer, m_song.art, art);
  Node::doLayout(renderer);
  m_art->setPosition(edge, edge);
  const float middle = edge + art / 2.0F;
  float x = w - kEnd * s - side + (side - Tokens::sizeSymbol * s) / 2.0F;
  for (Button* button : {m_next, m_play, m_previous}) {
    button->setPosition(std::round(x), std::round(middle - side / 2.0F));
    x -= side + Tokens::spaceP8 * s;
  }
  placeSong(renderer, edge + art + edge, middle, x + side);
  const float top = kTallTop * s;
  const float inset = (kEnd - Tokens::spaceP8) * s; // the lines stand in by the other 8
  m_lyrics->arrange(renderer, {.x = std::round(inset), .y = std::round(top), .width = std::max(1.0F, std::round(w - 2.0F * inset)),
                               .height = std::max(1.0F, std::round(height() - top - Tokens::spaceP4 * s))});

  const float plate = kPlate * s;
  const float across = std::round(w - Tokens::spaceP16 * s);
  m_toolbar->setPosition(std::round(Tokens::spaceP8 * s), std::round(height() - Tokens::spaceP8 * s - plate));
  m_toolbar->setSize(across, plate);
  m_plate->setPosition(0.0F, 0.0F);
  m_plate->setSize(across, plate);
  float right = across - Tokens::spaceP8 * s;
  for (Button* button : {m_close, m_restore, m_words}) {
    right -= tool;
    button->setPosition(std::round(right), std::round((plate - tool) / 2.0F));
    right -= Tokens::spaceP4 * s;
  }
  const float from = Tokens::spaceP12 * s;
  m_seek->setSize(std::max(1.0F, right - Tokens::spaceP8 * s - from), Tokens::spaceP16 * s);
  m_seek->setPosition(std::round(from), std::round(plate / 2.0F - Tokens::spaceP8 * s));
}
