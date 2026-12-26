#pragma once

#include "now_playing.h"
#include "play_queue.h"
#include "render/scene/node.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>

class Box;
class Button;
class InputArea;
class Label;
class VirtualListView;
struct KeyboardEvent;

// Up next: the songs behind the playing one, first those the user added, then the rest of the album or list. They can
// be played, moved, taken out and cleared. Only the rows on screen have nodes.
class QueuePane final : public Node {
public:
  // Places are those of PlayQueue::items(). A callback may change the queue; update() follows it then.
  struct Host {
    std::function<NowPlaying(const std::string& path)> song;
    std::function<void(std::size_t index)> play;
    std::function<void(std::size_t from, std::size_t to, std::optional<bool> added)> move; // as PlayQueue::move
    std::function<void(std::size_t index)> remove;
    std::function<void()> clear;
    std::function<void(std::size_t index, float sceneX, float sceneY)> menu;
  };

  QueuePane(const PlayQueue& queue, Host host, float scale);
  ~QueuePane() override;

  // After the queue, the playing song or the library changed.
  void update(std::size_t current);
  bool onKey(const KeyboardEvent& event);
  void syncFocus();
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_focus; }

protected:
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doLayout(Renderer& renderer) override;

private:
  class Row;
  class Rows;
  // A line of the list: a song, or the heading over the rest of the album.
  [[nodiscard]] std::size_t songs() const; // behind the playing one
  [[nodiscard]] std::size_t lines() const;
  [[nodiscard]] std::optional<std::size_t> songOf(std::size_t line) const; // its place in the queue
  [[nodiscard]] std::size_t lineOf(std::size_t index) const;
  [[nodiscard]] float lineTop(std::size_t line) const;
  [[nodiscard]] float rowHeight() const;
  [[nodiscard]] float labelHeight() const;
  void setCursor(std::size_t index, bool reveal);
  void grab(std::size_t index, float sceneY);
  void drag(float sceneY);
  void drop(bool cancelled);
  void moveSong(std::size_t from, std::size_t to, std::optional<bool> added = std::nullopt);

  const PlayQueue& m_queue;
  Host m_host;
  float m_scale;
  std::size_t m_current = 0;
  std::size_t m_added = 0;
  std::uint64_t m_revision = 0;
  std::optional<std::size_t> m_cursor; // place in the queue
  bool m_ring = false;
  std::unique_ptr<Rows> m_rows;
  Label* m_title = nullptr;
  Button* m_clear = nullptr;
  Node* m_empty = nullptr;
  VirtualListView* m_list = nullptr;
  InputArea* m_focus = nullptr;
  Box* m_fill = nullptr;
  Box* m_line = nullptr;
  Box* m_dropLine = nullptr;
  struct Drag {
    std::size_t from = 0;
    float startY = 0.0F;
    std::optional<std::size_t> to;
    bool added = false; // it stands over the heading
  };
  std::optional<Drag> m_drag;
};
