#pragma once

#include "render/animation/animation_manager.h"

#include <functional>

class Node;

// The hover of a button, row, card or tile as a value 0..1 (rulebook P3): in on fade_out, out on fade, so a quick pass
// of the pointer does not flicker. It lives as long as `owner`, whose destructor cancels a running fade.
class HoverFade {
public:
  HoverFade(Node& owner, std::function<void(float)> apply);

  HoverFade(const HoverFade&) = delete;
  HoverFade& operator=(const HoverFade&) = delete;

  [[nodiscard]] static desk::motion::SpringConfig spring(bool in);

  void set(bool hovered);
  // Fades on from what a replaced node showed.
  void takeOver(float value);
  [[nodiscard]] float value() const noexcept { return m_value; }

private:
  void run();

  Node& m_owner;
  std::function<void(float)> m_apply;
  AnimationManager::Id m_animation = 0;
  float m_value = 0.0F;
  bool m_hovered = false;
};
