#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CountdownRingNode;
class CountdownService;
class Flex;
class Glyph;
class Label;
class Node;

namespace countdown {
  struct Clock;
  struct Item;
} // namespace countdown

// The timers as a card: with none, the usual lengths to start one; else the next to end with its buttons, and a row for
// each further one. The clock's calendar shows it.
class TimerCard {
public:
  struct Hooks {
    std::function<void()> refresh; // the card's rows changed: the panel lays out again
    std::function<void()> redraw;  // only the time moved
    std::function<void()> other;   // a length of the user's own: search opens with "timer "
  };

  TimerCard(CountdownService& timers, Hooks hooks);
  ~TimerCard();

  // The card with its inner padding (logical px; none: a tile's); the caller gives it its glass.
  [[nodiscard]] std::unique_ptr<Flex> create(float scale, std::optional<float> padding = std::nullopt);
  // On while the panel shows: the time counts, and a change of the timers rebuilds the rows.
  void setActive(bool active);

private:
  // One timer's ring and time, which move each second.
  struct Row {
    std::uint32_t id = 0;
    CountdownRingNode* ring = nullptr;
    Label* time = nullptr;   // the large time; null on a further row
    Label* detail = nullptr; // "Tea, ends at 14:26", on a further row with the time in front
  };

  void rebuild();
  void count();
  void setTimes(const countdown::Clock& now);
  [[nodiscard]] std::unique_ptr<Node> makeRing(float size, float thickness, float symbol, Row& row) const;
  [[nodiscard]] std::unique_ptr<Flex> makeLengths();
  [[nodiscard]] std::unique_ptr<Flex> makeFirst(const countdown::Item& timer);
  [[nodiscard]] std::unique_ptr<Flex> makeButtons(const countdown::Item& timer);
  [[nodiscard]] std::unique_ptr<Flex> makeFurther(const countdown::Item& timer);
  void toggle(std::uint32_t id);

  CountdownService& m_timers;
  Hooks m_hooks;
  float m_scale = 1.0F;
  Flex* m_rowsBox = nullptr;
  std::vector<Row> m_rows;
  bool m_active = false;
  bool m_choosing = false; // the plus button shows the lengths under the running ones
  Timer m_second;
  Signal<>::ScopedConnection m_paletteConn;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
