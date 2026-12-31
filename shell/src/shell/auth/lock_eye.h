#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/lock_eye_mind.h"

#include <cstdint>
#include <functional>
#include <optional>

class Image;
class Node;
class Renderer;
class TextureShaderNode;

// The logo's eye on the lock screen, where the whole logo is off (lockscreen.logo, lockscreen.eye). LockEyeMind says
// what it does; this class draws it and moves it there on springs. It asks for frames only while it moves, and holds a
// timer only while something is still to come. Nothing waits for it: without its picture it just does not show.
class LockEye {
public:
  struct Input {
    bool enabled = false;
    // It may peek on its own and come for the pointer.
    bool idle = true;
    // Something is typed or checked; never what or how much.
    bool typing = false;
    // The owner's message stands under the field.
    bool ownerMessage = false;
    // A new count: the lock screen came up, or the computer woke on it.
    std::uint32_t arrivals = 0;
  };

  void build(Node& parent, AnimationManager& animations);
  // Runs when a timer changed the eye and a frame is wanted.
  void setOnMove(std::function<void()> callback) { m_onMove = std::move(callback); }
  void layout(Renderer& renderer, const AuthPlacement& place, float outputW, float scale, const Input& input);
  void hide();
  // The pointer moved.
  void lookAt(float x, float y);
  // Wrong password: a shake of the head.
  void playRejected();
  // The user is let in: it smiles and slips away. Nothing waits for it.
  void playAccepted();
  // For tests: the time in milliseconds, and what the timer runs.
  void setClock(std::function<double()> clock) { m_clock = std::move(clock); }
  void wake();

private:
  // Moves what differs between the pose drawn and the mind's.
  void follow();
  void rise(bool up);
  void moveTo(AnimationManager::Id& id, float& value, float target);
  void aim();
  void blink();
  void shake();
  void apply();
  [[nodiscard]] float middleY() const;

  [[nodiscard]] double nowMs() const;

  std::function<void()> m_onMove;
  std::function<double()> m_clock;
  AnimationManager* m_animations = nullptr;
  Node* m_root = nullptr;
  // Never drawn itself: a texture shader draws only with a texture.
  Image* m_sheet = nullptr;
  TextureShaderNode* m_eye = nullptr;
  Timer m_timer;

  LockEyeMind m_mind;
  EyePose m_shown;
  AuthPlacement m_place;
  bool m_enabled = false;
  bool m_ownerMessage = false;
  std::uint32_t m_arrivals = 0;
  float m_outputW = 0.0F;
  float m_scale = 1.0F;
  float m_unit = 0.2F;
  float m_renderScale = 1.0F;
  float m_pointerX = 0.0F;
  float m_pointerY = 0.0F;

  // Where it is, and where it goes once it is down.
  EyeSpot m_spot;
  EyeSpot m_nextSpot;
  float m_up = 0.0F;
  float m_shut = 0.0F;
  float m_smile = 0.0F;
  float m_lid = 1.0F;
  float m_lookX = 0.0F;
  float m_lookY = 0.0F;
  float m_shake = 0.0F;
  AnimationManager::Id m_upAnim = 0;
  AnimationManager::Id m_shutAnim = 0;
  AnimationManager::Id m_smileAnim = 0;
  AnimationManager::Id m_lidAnim = 0;
  AnimationManager::Id m_lookXAnim = 0;
  AnimationManager::Id m_lookYAnim = 0;
  AnimationManager::Id m_shakeAnim = 0;
};
