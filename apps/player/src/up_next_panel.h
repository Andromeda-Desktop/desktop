#pragma once

#include "app/app_popover.h"
#include "mpv_player.h"
#include "render/scene/node.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class Box;
class Button;
class Flex;
class Image;
class Label;
class ScrollView;

// The videos of the queue as a strip of pictures over the controls: the one playing is ringed, a click plays another.
class UpNextPanel final : public Node, public AppPopover::KeyHandler {
public:
  // A frame of one video, twice the tile's size, and its length.
  struct Clip {
    static constexpr int kWidth = 320;
    static constexpr int kHeight = 180;
    std::vector<std::uint8_t> pixels; // RGBA; empty when no frame could be read
    double seconds = 0.0;             // 0 when unknown
  };
  struct Actions {
    std::function<void(std::size_t)> play;
    std::function<void()> shuffle;
    std::function<void()> repeat;
    std::function<void()> close;
    std::function<void(const UpNextPanel*)> gone; // from the destructor
  };
  static float panelHeight(); // logical px

  UpNextPanel(float scale, float width, const std::vector<std::string>& queue, Actions actions);
  ~UpNextPanel() override;

  // The owner repaints the popover after any of these.
  void show(std::size_t index, const Clip& clip);
  // These two say whether anything changed: the player asks on each step of the position.
  bool setPlaying(std::int64_t index);
  bool setModes(bool shuffled, MpvPlayer::Repeat repeat);
  bool handlePopoverKey(const KeyboardEvent& event) override;

private:
  struct Tile {
    Flex* root = nullptr;
    Image* picture = nullptr;
    Box* ring = nullptr;
    Flex* badge = nullptr;
    Label* badgeText = nullptr;
    Label* title = nullptr;
    std::string length;
    std::vector<std::uint8_t> pending; // waits for the renderer of the next layout
  };
  void doLayout(Renderer& renderer) override;
  [[nodiscard]] std::unique_ptr<Node> tile(std::size_t index, const std::string& path);
  void mark(std::size_t index);
  void reveal(std::size_t index);

  float m_scale;
  Actions m_actions;
  Node* m_page = nullptr;
  ScrollView* m_scroll = nullptr;
  Button* m_shuffle = nullptr;
  Button* m_repeat = nullptr;
  std::vector<Tile> m_tiles;
  std::int64_t m_playing = -1;
  std::optional<std::pair<bool, MpvPlayer::Repeat>> m_modes; // shuffled, repeat
  std::int64_t m_focus = -1; // the tile the keys are on
};
