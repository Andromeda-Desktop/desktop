#pragma once

#include "render/animation/animation_manager.h"
#include "render/core/texture_handle.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/logo_motion.h"

#include <array>
#include <functional>
#include <optional>

class Image;
class Node;
class RectNode;
class Renderer;
class TextureShaderNode;

// The eye's part of `frame`, for a node with one of the logo's shaders (logo_shader.h).
void setLogoEye(TextureShaderNode& node, const LogoFrame& frame);

// The Andromeda logo above the clock (logo_motion.h): draws the finished logo in its box, and plays the motion once on
// play(). The eye flies in from outside the box, and peeks over the edges of the whole output. Layout never restarts
// a play, so the host may lay out on every tick.
class LogoMark {
public:
  void build(Node& parent, AnimationManager& animations);
  // `box` empty hides the logo. outputH: the output's height, for the peek over its bottom edge.
  void layout(Renderer& renderer, const AuthRect& box, float outputH);
  // Plays from the start, with the peeks first or without. No motion: the finished logo fades in. `greet` runs
  // once: when the greeting's turn comes (logoGreetingMs), or as soon as the play is cut short or cannot run.
  void play(bool peeks, bool motion, std::function<void()> greet);
  // A key press, a touch: a running play eases into the finished logo at once.
  void finish();
  // A play is on its way: the logo stays hidden until it starts.
  void setWaiting(bool waiting);

private:
  // Loading: play() came before the picture was decoded.
  enum class Phase { Rest, Loading, Playing, Hurrying, FadingIn };

  void start();
  void rest();
  void apply();
  void drawFrame(const LogoFrame& frame);
  void drawPeek(const std::optional<LogoPeek>& peek);
  void cueGreeting();
  void cancel();

  AnimationManager* m_animations = nullptr;
  Node* m_root = nullptr;
  // Never drawn itself: it loads the picture sheet that the shader samples.
  Image* m_sheet = nullptr;
  TextureShaderNode* m_logo = nullptr;
  TextureShaderNode* m_peek = nullptr;
  std::array<RectNode*, LogoFrame::kMaxSpecks> m_specks{};

  AuthRect m_box;
  float m_outputH = 0.0F;
  // Device pixels per logical pixel.
  float m_renderScale = 1.0F;
  bool m_waiting = false;
  Phase m_phase = Phase::Rest;
  bool m_peeks = false;
  bool m_motion = true;
  float m_elapsed = 0.0F;
  LogoFrame m_hurryFrame;
  std::optional<LogoPeek> m_hurryPeek;
  std::function<void()> m_greet;
  AnimationManager::Id m_anim = 0;
};
