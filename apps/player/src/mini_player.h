#pragma once

#include "now_playing.h"
#include "render/scene/node.h"

#include <functional>
#include <memory>

class Box;
class Button;
class CoverArt;
class Label;
class LyricsView;
class Slider;

// The small window for music: the song and its controls, and in a taller window its words under them. The buttons that
// change the window itself come with the pointer.
class MiniPlayer final : public Node {
public:
  struct Host {
    std::function<void()> previous;
    std::function<void()> playPause;
    std::function<void()> next;
    std::function<void(double part)> seek; // of the song
    std::function<void()> lyrics;
    std::function<void()> restore;
    std::function<void()> close;
    std::function<void()> over; // the pointer came to a control
  };
  struct State {
    bool playing = false;
    bool hasNext = false;
    bool canSeek = false;
    bool operator==(const State&) const = default;
  };
  static constexpr float kWidth = 360.0F;
  static constexpr float kHeight = 104.0F;
  static constexpr float kLyricsHeight = 250.0F;
  static constexpr float kLeastWidth = 300.0F;
  static constexpr float kLeastHeight = 88.0F;
  // From this height on the words show.
  static constexpr float kLyricsFrom = 170.0F;

  // `lyrics`: nullptr in a window without room for them.
  MiniPlayer(float scale, std::unique_ptr<LyricsView> lyrics, Host host);

  // True when something changed on screen.
  bool setSong(const NowPlaying& song);
  bool setState(const State& state);
  bool setPlace(double part);
  // How much the buttons of the window show, 0 to 1.
  void showTools(float mix);
  [[nodiscard]] LyricsView* lyrics() const noexcept { return m_lyrics; }
  [[nodiscard]] bool seeking() const;

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  Button* add(Node& parent, const char* glyph, float glyphSize, float side, const char* tooltip, std::function<void()> action);
  void layoutShort(Renderer& renderer);
  void layoutTall(Renderer& renderer);
  void placeSong(Renderer& renderer, float x, float middle, float end);

  float m_scale;
  Host m_host;
  NowPlaying m_song;
  State m_state;
  float m_tools = 0.0F;
  CoverArt* m_art = nullptr;
  Label* m_title = nullptr;
  Label* m_artist = nullptr;
  Button* m_previous = nullptr;
  Button* m_play = nullptr;
  Button* m_next = nullptr;
  LyricsView* m_lyrics = nullptr;
  Box* m_plate = nullptr; // under the tools, where they stand over the words
  Node* m_toolbar = nullptr;
  Slider* m_seek = nullptr;
  Button* m_words = nullptr;
  Button* m_restore = nullptr;
  Button* m_close = nullptr;
};
