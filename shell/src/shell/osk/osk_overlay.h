#pragma once

#include "shell/osk/osk_keymap.h"
#include "shell/osk/osk_model.h"
#include "shell/osk/osk_view.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class AnimationManager;
class Node;
class Renderer;
struct KeyboardEvent;

// The keyboard's design and look as the settings name them; an unknown name is the default.
[[nodiscard]] OskDesign oskDesignFromName(std::string_view name) noexcept;
[[nodiscard]] OskLook oskLookFromName(std::string_view name) noexcept;

// The xkb layouts to offer besides the computer's own: those of the interface language ("ne": the Nepali layout).
[[nodiscard]] std::vector<std::string> oskLayoutsFor(std::string_view language);

// The on-screen keyboard over a password screen (lock and login): built the first time it opens, so a computer that
// never uses it pays nothing. What it types goes to `key` as the event a real keyboard sends; it has no way to unlock,
// and a real keyboard works whether it is open or not.
class OskOverlay {
public:
  using Clock = OskModel::Clock;

  struct Host {
    std::function<void(const KeyboardEvent&)> key;
    // A layout is needed: it opened, closed, moved, or a key changed its look.
    std::function<void()> changed;
    // The seat's keymap text and more xkb layouts to offer, read each time it opens.
    std::function<std::string()> seatKeymap;
    std::function<std::vector<std::string>()> layouts;
  };

  void attach(Node& root, AnimationManager& animations, Host host);
  void configure(OskDesign design, OskLook look, OskPlace place);
  void setOpen(bool open);
  void toggle() { setOpen(!m_open); }
  [[nodiscard]] bool open() const noexcept { return m_open; }

  // Top edge of its resting place, for what must stay above it; 0 while closed.
  [[nodiscard]] float top(float sw, float sh, float uiScale) const;
  [[nodiscard]] float width(float sw, float sh, float uiScale) const;
  void layout(Renderer& renderer, float sw, float sh, float uiScale);

  // Surface coordinates. True: the press was on the keyboard, and the rest of that touch belongs to it.
  bool press(OskModel::Contact contact, float x, float y, Clock::time_point now = Clock::now());
  void move(OskModel::Contact contact, float x, float y);
  void release(OskModel::Contact contact);

  [[nodiscard]] std::optional<Clock::time_point> repeatAt() const;
  void tick(Clock::time_point now = Clock::now());

private:
  struct Parts {
    OskKeymap keymap;
    OskModel model{keymap};
    OskView view;
  };
  void ensureParts();
  [[nodiscard]] float scaleFor(const OskBoard& board, float sw, float sh, float uiScale) const;

  Host m_host;
  Node* m_root = nullptr;
  AnimationManager* m_animations = nullptr;
  std::unique_ptr<Parts> m_parts;
  std::string m_seatKeymap;
  std::vector<std::string> m_layouts;
  OskDesign m_design = OskDesign::Deck;
  OskLook m_look = OskLook::Backlit;
  OskPlace m_place = OskPlace::Lock;
  bool m_open = false;
  // Pocket: how far the user dragged it from its resting place.
  float m_dragX = 0.0F;
  float m_dragY = 0.0F;
  struct Drag {
    OskModel::Contact contact = 0;
    float x = 0.0F;
    float y = 0.0F;
  };
  std::optional<Drag> m_drag;
};
