#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class AnimationManager;
class Node;
class Renderer;

// The window's short message: a capsule over the content, 44 above the bottom edge, with an optional button. It opens
// and leaves on its own; the rest of the window is not built again.
class WindowToast {
public:
  // changed: the capsule moved a step, repaint. left: it is gone, call sync().
  WindowToast(AnimationManager& animations, std::function<void()> changed, std::function<void()> left);

  // A message while one shows replaces its text; one that is leaving turns around. sync() puts it in the scene.
  void show(std::string text, std::string actionLabel, std::function<void()> action);
  void hide();
  // px that a control at the bottom edge takes: the next message stands above it. 0: 44 above the edge, as usual.
  void setBottom(float px) { m_bottom = px; }
  // px above the edge at which the next message stands in the place of such a control, which hides for it. 0: above it.
  void setInstead(float px) { m_instead = px; }
  // Adds the capsule to a newly built content of width x height.
  void attach(Node& content, Renderer& renderer, float scale, float width, float height);
  void detach();
  // The content has another size without being built again.
  void resize(float width, float height);
  // The window goes, and its animations with it.
  void close();
  // Matches the capsule to the message. Returns the old nodes: drop them after the input forgot them.
  [[nodiscard]] std::unique_ptr<Node> sync(Renderer& renderer);

private:
  void addCapsule(Renderer& renderer);
  void place();
  void animate();
  void apply();

  AnimationManager& m_animations;
  std::function<void()> m_changed;
  std::function<void()> m_left;
  std::string m_text;
  std::string m_actionLabel;
  std::function<void()> m_action;
  bool m_wanted = false;
  float m_opacity = 0.0F;
  float m_grown;
  std::uint32_t m_fadeAnim = 0;
  std::uint32_t m_growAnim = 0;
  Node* m_content = nullptr;
  Node* m_capsule = nullptr;
  float m_scale = 1.0F;
  float m_width = 0.0F;
  float m_height = 0.0F;
  float m_bottom = 0.0F;
  float m_instead = 0.0F;
};
