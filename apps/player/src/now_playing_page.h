#pragma once

#include "core/signal.h"
#include "lyrics_view.h"
#include "now_playing.h"
#include "render/scene/node.h"

#include <memory>

class Box;
class CoverArt;
class Label;

// The playing song on a page of its own: the cover with the names under it, and its words beside them. In a small
// window the words have the page to themselves: the bar shows the song.
class NowPlayingPage final : public Node {
public:
  explicit NowPlayingPage(float scale);

  void show(const NowPlaying& song);
  // nullptr: the page without words.
  void setLyrics(std::unique_ptr<LyricsView> lyrics);
  [[nodiscard]] LyricsView* lyrics() const noexcept { return m_lyrics; }
  [[nodiscard]] const NowPlaying& song() const noexcept { return m_song; }

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  void onPaletteToneChanged() override { paint(); }
  void paint();

  float m_scale;
  Signal<>::ScopedConnection m_palette;
  NowPlaying m_song;
  Box* m_fill = nullptr;
  CoverArt* m_art = nullptr;
  Label* m_title = nullptr;
  Label* m_detail = nullptr;
  LyricsView* m_lyrics = nullptr;
};
