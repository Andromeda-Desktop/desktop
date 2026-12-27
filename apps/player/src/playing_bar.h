#pragma once

#include "mpv_player.h"
#include "now_playing.h"
#include "render/scene/node.h"

#include <functional>
#include <memory>
#include <string>

class Box;
class Button;
class CoverArt;
class Label;
class Slider;

// The bar under every page while music is loaded: the song, the controls over the seek line, Up next and the volume.
// What does not fit a narrow window leaves from the outside in; the song, Play and the seek line always stay.
class PlayingBar final : public Node {
public:
  struct Actions {
    std::function<void()> shuffle;
    std::function<void()> previous;
    std::function<void()> playPause;
    std::function<void()> next;
    std::function<void()> repeat;
    std::function<void()> lyrics;
    std::function<void()> upNext;
    std::function<void()> mute;
    std::function<void()> smallWindow;
    std::function<void(double)> volume; // percent
    std::function<void()> showSong;     // the song at the left was pressed
  };
  struct State {
    bool playing = false;
    bool hasNext = false;
    bool shuffled = false;
    MpvPlayer::Repeat repeat = MpvPlayer::Repeat::Off;
    bool lyricsOpen = false;
    bool upNextOpen = false;
    bool muted = false;
    double volume = 100.0;
    bool smallOpen = false;
    bool operator==(const State&) const = default;
  };

  [[nodiscard]] static float barHeight(float scale);

  // `seek` is the owner's slider: it moves it, and writes the two times.
  PlayingBar(float scale, std::unique_ptr<Slider> seek, Actions actions);

  // True when something changed on screen.
  bool setState(const State& state);
  bool setSong(const NowPlaying& song);
  [[nodiscard]] Label* elapsed() const noexcept { return m_elapsed; }
  [[nodiscard]] Label* remaining() const noexcept { return m_remaining; }

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  Button* add(const char* glyph, float glyphSize, float side, std::string tooltip, std::function<void()> action);
  Label* addTime();

  float m_scale;
  Actions m_actions;
  State m_state;
  NowPlaying m_song;
  Box* m_fill = nullptr;
  Box* m_line = nullptr;
  Button* m_songArea = nullptr;
  CoverArt* m_art = nullptr;
  Label* m_title = nullptr;
  Label* m_artist = nullptr;
  Button* m_shuffle = nullptr;
  Button* m_previous = nullptr;
  Button* m_play = nullptr;
  Button* m_next = nullptr;
  Button* m_repeat = nullptr;
  Box* m_shuffleDot = nullptr;
  Box* m_repeatDot = nullptr;
  Label* m_elapsed = nullptr;
  Label* m_remaining = nullptr;
  Slider* m_seek = nullptr;
  Button* m_lyrics = nullptr;
  Button* m_upNext = nullptr;
  Button* m_mute = nullptr;
  Slider* m_volume = nullptr;
  Button* m_small = nullptr;
};
