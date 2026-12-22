#pragma once

#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/greeting_style.h"

#include <array>
#include <string>
#include <vector>

class Label;
class Node;
class RectNode;
class Renderer;

// The lock screen greeting (greeting_style.h) in its box under the clock: draws the line, and plays it once from the
// start on play(). Layout never restarts a play, so the host may lay out on every tick.
class GreetingLine {
public:
  struct Look {
    std::string text;
    std::string family;
    int weight = 400;
    // Text size, already scaled; the line shrinks to the box width, down to minSize.
    float size = 56.0F;
    float minSize = 40.0F;
    GreetingAnimation animation = GreetingAnimation::Write;
    // lockscreen.greeting_after = "fade": hidden except while it plays and holds.
    bool fade = false;
    bool centred = true;
    Color ink;
    Color accent;
    bool operator==(const Look&) const = default;
  };

  void build(Node& parent, AnimationManager& animations);
  // `box` empty or the text empty hides the line.
  void layout(Renderer& renderer, const AuthRect& box, const Look& look);
  // Plays from the start; without motion it shows at rest at once (and with fade, holds and fades out).
  void play(bool motion);
  // Jumps a running play to its end (a key press, a touch): the line is still at once.
  void finish();
  // A play is on its way (the screen is still dark, or the lock transition still runs): the line stays hidden until
  // it starts, so the whole line never shows first and then vanishes to be written again.
  void setWaiting(bool waiting);
  [[nodiscard]] bool playing() const noexcept { return m_phase == Phase::Playing; }

private:
  enum class Phase { Rest, Playing, Holding, Gone };

  void measure(Renderer& renderer);
  void apply(const GreetingFrame& frame);
  void startHold();
  void fadeOut();
  void cancel();

  struct Root;

  AnimationManager* m_animations = nullptr;
  Root* m_root = nullptr;
  // Write and Type reveal the line from the left inside this clip.
  Node* m_clip = nullptr;
  Label* m_outline = nullptr;
  Label* m_fill = nullptr;
  // Blur in: soft copies left, right, up and down.
  std::array<Label*, 4> m_ghosts{};
  // Shimmer: a bright copy seen through a moving band.
  Node* m_bandClip = nullptr;
  Label* m_band = nullptr;
  RectNode* m_caret = nullptr;
  // Rise: one label per character, and a hidden label that measures prefixes.
  std::vector<Label*> m_clusterLabels;
  Label* m_measure = nullptr;

  Look m_look;
  AuthRect m_box;
  bool m_waiting = false;
  std::vector<std::string> m_clusters;
  // Right edge of each prefix of clusters, from the line's left.
  std::vector<float> m_prefix;
  float m_textX = 0.0F;
  float m_textY = 0.0F;
  float m_textW = 0.0F;
  float m_textH = 0.0F;
  float m_fontSize = 0.0F;
  Phase m_phase = Phase::Rest;
  float m_elapsed = 0.0F;
  float m_holdAlpha = 1.0F;
  AnimationManager::Id m_anim = 0;
};
