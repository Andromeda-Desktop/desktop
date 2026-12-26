#include "playing_bar.h"

#include "cover_art.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {
  constexpr float kHeight = 76.0F;
  constexpr float kArt = 48.0F;
  constexpr float kNarrowArt = 40.0F;
  constexpr float kPlay = 34.0F;
  constexpr float kSeekLeast = 160.0F;
  constexpr float kSeekMost = 440.0F;
  constexpr float kSeekShare = 0.34F;  // of the bar
  constexpr float kVolumeWidth = 84.0F;
  constexpr float kTimeWidth = 48.0F;  // "-1:02:03"
  constexpr float kSongText = 140.0F; // room beside the art for a name of usual length
  constexpr float kWithLyrics = 340.0F;
  constexpr float kNarrow = 560.0F;    // below: the song and three buttons under the seek line
  constexpr float kWithVolume = 720.0F; // from here on the volume has its slider

  Button::ButtonPalette circlePalette() {
    const auto label = colorSpecFromRole(ColorRole::SolidRegular);
    const auto state = [&](float alpha) {
      return Button::ButtonStateColors{.bg = colorSpecFromRole(ColorRole::Label1, alpha), .border = clearColorSpec(), .label = label};
    };
    return {.normal = state(1.0F), .hover = state(0.88F), .pressed = state(0.76F), .disabled = state(0.4F)};
  }

  // A page of the bar that is open: tinted, as the row of the sidebar.
  Button::ButtonPalette togglePalette(bool on) {
    const auto label = colorSpecFromRole(on ? ColorRole::AccentText : ColorRole::Label1);
    const auto state = [&](const ColorSpec& fill) { return Button::ButtonStateColors{.bg = fill, .border = clearColorSpec(), .label = label}; };
    const auto tint = selectionTint();
    return {.normal = state(on ? tint : clearColorSpec()), .hover = state(on ? tint : colorSpecFromRole(ColorRole::Fill1)),
            .pressed = state(on ? tint : colorSpecFromRole(ColorRole::Fill2)), .disabled = state(clearColorSpec())};
  }

  const char* repeatName(MpvPlayer::Repeat repeat) {
    return repeat == MpvPlayer::Repeat::One ? "player.bar.repeat-one"
        : repeat == MpvPlayer::Repeat::All  ? "player.bar.repeat-all"
                                            : "player.bar.repeat-off";
  }
} // namespace

float PlayingBar::barHeight(float scale) { return std::round(kHeight * scale); }

Button* PlayingBar::add(const char* glyph, float glyphSize, float side, std::string tooltip, std::function<void()> action) {
  Button* out = nullptr;
  addChild(ui::button({.out = &out, .glyph = std::string(glyph), .glyphSize = glyphSize * m_scale, .controlHeight = side * m_scale,
                       .variant = ButtonVariant::Ghost, .tooltip = std::move(tooltip), .minWidth = side * m_scale, .padding = 0.0F,
                       .radius = side * m_scale / 2.0F, .width = side * m_scale, .height = side * m_scale, .onClick = std::move(action)}));
  return out;
}

Label* PlayingBar::addTime() {
  auto label = ui::label({.fontSize = Tokens::typeFootnote.size * m_scale, .fontFeatures = "tnum",
                          .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1});
  // Its text changes every second: that must not lay out the window.
  label->setParticipatesInLayout(false);
  label->setMinWidth(kTimeWidth * m_scale);
  return static_cast<Label*>(addChild(std::move(label)));
}

PlayingBar::PlayingBar(float scale, std::unique_ptr<Slider> seek, Actions actions) : m_scale(scale), m_actions(std::move(actions)) {
  const float s = scale;
  setClipChildren(true);
  m_fill = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::SolidRegular)})));
  m_line = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator)})));

  auto song = ui::button({.out = &m_songArea, .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost,
                          .tooltip = i18n::tr("player.library.now-playing"), .padding = Tokens::spaceP4 * s, .gap = Tokens::spaceP12 * s,
                          .radius = Style::scaledRadius(Tokens::radiusR12, s), .onClick = [this] { m_actions.showSong(); }});
  m_art = static_cast<CoverArt*>(song->addChild(std::make_unique<CoverArt>(s)));
  auto texts = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * s});
  texts->addChild(ui::label({.out = &m_title, .fontSize = Tokens::typeBody.size * s, .fontWeight = FontWeight::SemiBold,
                             .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1, .ellipsize = TextEllipsize::End}));
  texts->addChild(ui::label({.out = &m_artist, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                             .maxLines = 1, .ellipsize = TextEllipsize::End}));
  song->addChild(std::move(texts));
  addChild(std::move(song));

  const float side = Tokens::sizeControlM;
  m_shuffle = add("arrows-shuffle", Tokens::sizeSymbol, side, i18n::tr("player.bar.shuffle-on"), [this] { m_actions.shuffle(); });
  m_previous = add("player-skip-back", Tokens::sizeSymbolL, side, i18n::tr("player.commands.player-previous"),
                   [this] { m_actions.previous(); });
  m_play = add("player-play-filled", Tokens::sizeSymbol, kPlay, i18n::tr("player.commands.player-play-pause"),
               [this] { m_actions.playPause(); });
  m_play->setCustomPalette(circlePalette());
  m_next = add("player-skip-forward", Tokens::sizeSymbolL, side, i18n::tr("player.commands.player-next"),
               [this] { m_actions.next(); });
  m_repeat = add("repeat", Tokens::sizeSymbol, side, i18n::tr("player.bar.repeat-off"), [this] { m_actions.repeat(); });
  // On is a colour and a dot: the colour alone would not tell everyone.
  for (Box** dot : {&m_shuffleDot, &m_repeatDot}) {
    *dot = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::AccentText), .radius = Tokens::spaceP2 * s,
                                               .width = Tokens::spaceP4 * s, .height = Tokens::spaceP4 * s, .visible = false})));
    (*dot)->setHitTestVisible(false);
  }
  m_elapsed = addTime();
  m_elapsed->setTextAlign(TextAlign::End);
  m_seek = static_cast<Slider*>(addChild(std::move(seek)));
  m_remaining = addTime();

  m_lyrics = add("message", Tokens::sizeSymbolL, side, i18n::tr("player.lyrics.title"), [this] { m_actions.lyrics(); });
  m_lyrics->setCustomPalette(togglePalette(false));
  m_upNext = add("playlist", Tokens::sizeSymbolL, side, i18n::tr("player.up-next.title"), [this] { m_actions.upNext(); });
  m_upNext->setCustomPalette(togglePalette(false));
  m_mute = add("volume", Tokens::sizeSymbolL, side, i18n::tr("player.commands.player-mute"), [this] { m_actions.mute(); });
  addChild(ui::slider({.out = &m_volume, .minValue = 0.0, .maxValue = 100.0, .step = 1.0, .value = 100.0,
                       .trackHeight = Tokens::spaceP4 * s, .thumbSize = Tokens::spaceP12 * s, .controlHeight = side * s,
                       .wheelAdjustEnabled = true, .width = kVolumeWidth * s, .height = side * s,
                       .onValueChanged = [this](double value) { m_actions.volume(value); },
                       .configure = [](Slider& slider) { slider.setColors(ColorRole::Label1, ColorRole::Fill3); }}));
  if (InputArea* area = m_volume->inputArea()) {
    area->accessibleState().name = i18n::tr("player.bar.volume");
  }
  m_small = add("picture-in-picture", Tokens::sizeSymbolL, side, i18n::tr("player.mini.open"), [this] { m_actions.smallWindow(); });
  m_small->setCustomPalette(togglePalette(false));
}

bool PlayingBar::setState(const State& state) {
  if (state == m_state) {
    return false;
  }
  m_play->setGlyph(state.playing ? "player-pause-filled" : "player-play-filled");
  m_next->setEnabled(state.hasNext);
  const auto mode = [](Button& button, Box& dot, bool on) {
    button.setGlyphColor(colorSpecFromRole(on ? ColorRole::AccentText : ColorRole::Label2));
    button.accessibleState().checked = on;
    dot.setVisible(on && button.visible());
  };
  mode(*m_shuffle, *m_shuffleDot, state.shuffled);
  m_shuffle->setTooltip(i18n::tr(state.shuffled ? "player.bar.shuffle-off" : "player.bar.shuffle-on"));
  mode(*m_repeat, *m_repeatDot, state.repeat != MpvPlayer::Repeat::Off);
  m_repeat->setGlyph(state.repeat == MpvPlayer::Repeat::One ? "repeat-once" : "repeat");
  m_repeat->setTooltip(i18n::tr(repeatName(state.repeat)));
  m_lyrics->setCustomPalette(togglePalette(state.lyricsOpen));
  m_lyrics->accessibleState().checked = state.lyricsOpen;
  m_upNext->setCustomPalette(togglePalette(state.upNextOpen));
  m_upNext->accessibleState().checked = state.upNextOpen;
  m_small->setCustomPalette(togglePalette(state.smallOpen));
  m_small->accessibleState().checked = state.smallOpen;
  m_mute->setGlyph(state.muted || state.volume <= 0.0 ? "volume-off" : state.volume < 50.0 ? "volume-2" : "volume");
  if (!m_volume->dragging()) {
    m_volume->setValue(std::min(state.volume, 100.0));
  }
  m_state = state;
  return true;
}

bool PlayingBar::setSong(const NowPlaying& song) {
  if (song == m_song) {
    return false;
  }
  m_song = song;
  m_title->setText(song.title);
  m_artist->setText(song.artist);
  m_artist->setVisible(!song.artist.empty());
  m_artist->setParticipatesInLayout(!song.artist.empty());
  m_songArea->accessibleState().name = song.title;
  m_songArea->accessibleState().description = song.artist;
  markLayoutDirty();
  return true;
}

LayoutSize PlayingBar::doMeasure(Renderer& /*renderer*/, const LayoutConstraints& constraints) {
  return constraints.constrain(LayoutSize{.width = constraints.hasMaxWidth ? constraints.maxWidth : width(), .height = barHeight(m_scale)});
}

void PlayingBar::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float w = width();
  const float edge = Tokens::spaceP12 * s;
  const float gap = Tokens::spaceP4 * s;
  const bool narrow = w < kNarrow * s;
  const bool withVolume = w >= kWithVolume * s;
  const auto place = [](Node& node, float x, float y) { node.setPosition(std::round(x), std::round(y)); };
  const auto show = [](Node& node, bool shown) { node.setVisible(shown); };

  m_fill->setSize(w, height());
  m_line->setPosition(0.0F, 0.0F);
  m_line->setSize(w, std::max(1.0F, std::round(s)));
  const float trackLine = Tokens::spaceP16 * s;
  const float side = Tokens::sizeControlM * s;
  const float play = kPlay * s;
  for (Button* button : {m_shuffle, m_repeat, m_mute, m_small}) {
    show(*button, !narrow);
  }
  show(*m_volume, withVolume);
  show(*m_lyrics, w >= kWithLyrics * s);
  show(*m_elapsed, !narrow);
  show(*m_remaining, !narrow);

  // Center: the controls over the seek line. Narrow: the line at the top, the controls behind the song.
  const float seekWidth = narrow ? w - 2.0F * edge : std::clamp(w * kSeekShare, kSeekLeast * s, kSeekMost * s);
  const float art = (narrow ? kNarrowArt : kArt) * s;
  const float times = kTimeWidth * s + Tokens::spaceP8 * s;
  // The controls sit in the middle, and move right in a small window where the song's name needs the room.
  const float half = seekWidth / 2.0F + times + gap;
  const float buttons = edge + 4.0F * side + 3.0F * gap + (withVolume ? (kVolumeWidth + Tokens::spaceP4) * s + gap : 0.0F);
  const float middle = std::round(std::clamp(edge + art + kSongText * s + half, w / 2.0F, std::max(w / 2.0F, w - buttons - half)));
  float songEnd = 0.0F;
  m_seek->setSize(seekWidth, trackLine);
  if (narrow) {
    place(*m_seek, edge, 0.0F);
    const float y = (height() + trackLine) / 2.0F;
    float x = w - edge - side;
    place(*m_upNext, x, y - side / 2.0F);
    if (m_lyrics->visible()) {
      x -= side + gap;
      place(*m_lyrics, x, y - side / 2.0F);
    }
    x -= side + gap;
    place(*m_next, x, y - side / 2.0F);
    x -= play + gap;
    place(*m_play, x, y - play / 2.0F);
    x -= side + gap;
    place(*m_previous, x, y - side / 2.0F);
    songEnd = x - gap;
  } else {
    const float y = std::round(26.0F * s);
    const float seekY = std::round(58.0F * s);
    const float step = side + Tokens::spaceP8 * s;
    place(*m_play, middle - play / 2.0F, y - play / 2.0F);
    float left = middle - play / 2.0F - Tokens::spaceP12 * s - side;
    float right = middle + play / 2.0F + Tokens::spaceP12 * s;
    place(*m_previous, left, y - side / 2.0F);
    place(*m_next, right, y - side / 2.0F);
    place(*m_shuffle, left - step, y - side / 2.0F);
    place(*m_repeat, right + step, y - side / 2.0F);
    place(*m_seek, middle - seekWidth / 2.0F, seekY - trackLine / 2.0F);
    const float line = std::round(Tokens::typeFootnote.line * s * renderer.textScale());
    for (Label* time : {m_elapsed, m_remaining}) {
      time->setLineHeight(Tokens::typeFootnote.line * s);
    }
    place(*m_elapsed, middle - seekWidth / 2.0F - times, seekY - line / 2.0F);
    place(*m_remaining, middle + seekWidth / 2.0F + Tokens::spaceP8 * s, seekY - line / 2.0F);
    songEnd = middle - seekWidth / 2.0F - times - gap;

    const float center = height() / 2.0F;
    float x = w - edge - side;
    place(*m_small, x, center - side / 2.0F);
    x -= gap;
    if (withVolume) {
      x -= kVolumeWidth * s + Tokens::spaceP4 * s;
      m_volume->setSize(kVolumeWidth * s, side);
      place(*m_volume, x, center - side / 2.0F);
      x -= gap;
    }
    x -= side;
    place(*m_mute, x, center - side / 2.0F);
    x -= side + gap;
    place(*m_upNext, x, center - side / 2.0F);
    x -= side + gap;
    place(*m_lyrics, x, center - side / 2.0F);
  }

  const float inset = Tokens::spaceP4 * s;
  const float songWidth = std::max(art + 2.0F * inset, songEnd - edge);
  m_art->show(renderer, m_song.art, art);
  const float text = std::max(0.0F, songWidth - art - 2.0F * inset - Tokens::spaceP12 * s);
  m_title->setMaxWidth(text);
  m_artist->setMaxWidth(text);
  Node::doLayout(renderer);
  LayoutConstraints natural;
  const float wide = std::min(songWidth, m_songArea->measure(renderer, natural).width);
  const float songTop = narrow ? (height() + trackLine) / 2.0F : height() / 2.0F;
  m_songArea->arrange(renderer, {.x = std::round(edge), .y = std::round(songTop - art / 2.0F - inset), .width = std::ceil(wide),
                                 .height = art + 2.0F * inset});
  const auto dot = [&](Box& mark, const Button& button, bool on) {
    mark.setVisible(on && button.visible());
    place(mark, button.x() + (side - mark.width()) / 2.0F, button.y() + side - mark.height());
  };
  dot(*m_shuffleDot, *m_shuffle, m_state.shuffled);
  dot(*m_repeatDot, *m_repeat, m_state.repeat != MpvPlayer::Repeat::Off);
}
