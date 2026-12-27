#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"
#include "lyrics.h"
#include "render/scene/node.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class Box;
class Button;
class Flex;
class InputArea;
class Label;
class ScrollView;
struct KeyboardEvent;

// The words of the playing song. With times the sung line is large and stays in the middle; a press on a line goes
// there. After scrolling by hand the view comes back to the sung line by itself.
class LyricsView final : public Node {
public:
  enum class Phase : std::uint8_t {
    Loading,      // the song's file is being read
    Ask,          // nothing on this computer: may LRCLIB be asked?
    Unnamed,      // nothing here, and no title and artist to ask with
    Looking,
    Words,
    Missing,      // LRCLIB has none
    Instrumental,
    Failed,       // no answer
    Busy,         // it asked to wait
  };
  struct Content {
    Phase phase = Phase::Loading;
    Lyrics lyrics;
    std::string source;  // a line under the words
    double shift = 0.0;  // seconds the words come later than they say
    bool operator==(const Content&) const = default;
  };
  struct Host {
    std::function<void(double seconds)> seek;
    std::function<void(bool always)> lookUp;
    std::function<void(double shift)> shift;
    std::function<void(float sceneX, float sceneY)> menu;
    std::function<void()> over = {}; // the pointer came to a line
  };

  // Small: a few plain lines, without the row under them (the small window).
  enum class Size : std::uint8_t { Page, Small };
  LyricsView(Host host, float scale, Size size = Size::Page);

  void show(Content content);
  // Where the song is; true when another line is sung now.
  bool setTime(double seconds, bool playing);
  bool onKey(const KeyboardEvent& event);
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_focus; }

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  void onPaletteToneChanged() override { paint(); }
  class Line;
  void buildWords();
  void buildMessage();
  void syncTiming();
  void paint();
  void press(std::size_t line);
  void setCursor(std::size_t line);
  // The sung line in its place; `glide`: by moving there.
  void follow(bool glide);
  void letGo(); // the person scrolls
  [[nodiscard]] float place(std::size_t line) const; // the scroll offset that puts a line there

  Host m_host;
  float m_scale;
  bool m_small;
  Content m_content;
  double m_seconds = 0.0;
  bool m_playing = false;
  std::optional<std::size_t> m_sung;
  std::optional<std::size_t> m_cursor;
  bool m_free = false;   // scrolled by hand
  bool m_moving = false; // the view scrolls itself
  bool m_timing = false; // the row that moves the words earlier or later is open
  float m_aim = 0.0F;
  float m_laidOutWidth = 0.0F;
  float m_laidOutHeight = 0.0F;
  Timer m_back;
  Signal<>::ScopedConnection m_palette;
  std::vector<Line*> m_lines;
  ScrollView* m_scroll = nullptr;
  Flex* m_message = nullptr;
  Label* m_source = nullptr;
  Button* m_offTime = nullptr;
  Button* m_more = nullptr;
  Flex* m_timingRow = nullptr;
  Label* m_shift = nullptr;
  InputArea* m_focus = nullptr;
};
