#pragma once

#include "ui/controls/focus_ring.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class AnimationManager;
class Box;
class Button;
class CountdownRing;
class Glyph;
class InputArea;
class Label;
class Node;
class Renderer;

// What one live place shows: a symbol, or a ring with the symbol in it while something counts up to done; two lines; and
// at most one button.
struct LivePlaceFace {
  // Of the symbol and the second line. Alert: the symbol stands on a filled round, for something that waits for an answer.
  enum class Tone : std::uint8_t { Quiet, Good, Alert };

  std::string key; // what it is about: a new key crosses the two faces, the same key updates in place
  std::string glyph;
  std::string title;
  std::string subtitle;    // in a pill: the value behind the title ("Free till" 16:00), never cut
  std::string detail;      // for a place with two lines: the second, when `subtitle` belongs to the first
  std::string hoverTitle;  // a pill under the pointer: what a press does
  Tone tone = Tone::Quiet;
  std::optional<float> progress; // 0..1
  std::string ringText;          // in the ring in place of the symbol: how many it stands for
  bool paused = false;           // the ring and the title step back
  std::string actionGlyph;       // empty: no button
  bool actionDestructive = false;
  bool actionGood = false; // answer a call
  bool secondDestructive = false;
  std::string secondGlyph;       // a second button before it; only a row of the card has room for one
  std::size_t more = 0; // running things that wait for a place
  bool opens = false;   // a press on the face opens something
  std::string tooltip;

  bool operator==(const LivePlaceFace&) const = default;
};

// What the button with this symbol does, for assistive technology.
[[nodiscard]] std::string liveActionName(std::string_view glyph);

// Draws one place in the size its owner gives it; a new face fades in where the old one fades out (rulebook 7.3).
// Every bar that has live places draws them with this.
class LivePlaceView {
public:
  struct Callbacks {
    std::function<void()> open;
    std::function<void()> action;
    std::function<void()> second;
    std::function<void(bool)> hover; // the pointer entered or left the place
    std::function<void()> redraw;
  };

  // Place: two lines in a tall cell of a full-width bar. Pill: one line in an island of its own. Capsule: a smaller pill
  // with a soft fill, on a menu bar that has no islands.
  enum class Form : std::uint8_t { Place, Pill, Capsule };

  LivePlaceView(float contentScale, Callbacks callbacks, Form form = Form::Place);

  // The node the owner places; the view must outlive it.
  [[nodiscard]] std::unique_ptr<Node> takeRoot();
  void setAnimationManager(AnimationManager* animations) noexcept { m_animations = animations; }
  // Shows `face`; none empties the place. Returns whether anything changed.
  bool show(std::optional<LivePlaceFace> face);
  // As wide as high: only the symbol, with its ring while something counts.
  void layout(Renderer& renderer, float x, float width, float height);
  // A capsule on its way to the width of its last layout: the fill takes this width, the words keep their places.
  void stretch(float x, float width);
  // The button at the end keeps to the end of a pill drawn this wide, whatever width it was laid out for.
  void holdEnd(float width);
  // What a pill or a capsule needs to show its symbol and words whole.
  [[nodiscard]] float pillWidth(Renderer& renderer);
  // In a card the keyboard reaches the row and its buttons.
  void takeKeys();
  [[nodiscard]] InputArea* focusArea() const noexcept { return m_root; }
  [[nodiscard]] bool hasFocus() const noexcept; // the row or one of its buttons
  [[nodiscard]] bool hovered() const noexcept { return m_hovered; }
  [[nodiscard]] const std::optional<LivePlaceFace>& face() const noexcept { return m_face; }

private:
  struct Side;
  void setPillWords(Side& side);

  // One of the two faces that cross.
  struct Side {
    Node* root = nullptr;
    Box* track = nullptr;
    Box* disc = nullptr; // a pill's round lead, the button's mirror image
    CountdownRing* ring = nullptr;
    Glyph* glyph = nullptr;
    Label* ringText = nullptr;
    Label* title = nullptr;
    Label* subtitle = nullptr;
    Label* more = nullptr;
    Button* action = nullptr;
    Button* second = nullptr;
    bool alert = false;
    float opacity = 0.0F;
  };

  void syncRing();
  [[nodiscard]] float radius() const noexcept;
  void build(Side& side);
  void fill(Side& side, const LivePlaceFace& face);
  void fade(Side& side, float to);
  void setHovered(bool hovered);
  void layoutLead(Renderer& renderer, Side& side, float middle, float size);
  void layoutSide(Renderer& renderer, Side& side, float width);
  void layoutPill(Renderer& renderer, Side& side, float width);
  void layoutDot(Renderer& renderer, Side& side, float width);

  float m_scale = 1.0F;
  Form m_form = Form::Place;
  Callbacks m_callbacks;
  AnimationManager* m_animations = nullptr;
  std::unique_ptr<Node> m_owned;
  InputArea* m_root = nullptr;
  Box* m_wash = nullptr;
  Box* m_plate = nullptr;
  Side m_sides[2];
  int m_front = 0;
  std::optional<LivePlaceFace> m_face;
  float m_washShown = 0.0F;
  bool m_waits = false; // the front face comes after the one it takes the place of
  bool m_shownOnce = false;
  bool m_hovered = false;
  bool m_overAction = false;
  bool m_keys = false;
  bool m_dot = false;
  FocusRing m_ring;
  bool m_overFace = false;
};
