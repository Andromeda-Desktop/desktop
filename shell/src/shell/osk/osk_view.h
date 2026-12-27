#pragma once

#include "render/animation/animation_manager.h"
#include "shell/osk/osk_model.h"

#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

class Glyph;
class Image;
class Label;
class Node;
class RectNode;
class Renderer;

// Draws the on-screen keyboard (rulebook 9.18): its case, the light under the keys, and each key with its legend.
class OskView {
public:
  struct Mode {
    // Light desktop scheme; the lock and login screens are always dark.
    bool light = false;
    // A password is being typed: a key that types does not light up, so nobody reads it off the screen.
    bool quiet = false;
    // Where the wallpaper behind the case is not blurred, the case covers more of it.
    bool blurred = true;
  };

  void build(Node& parent, AnimationManager& animations);
  // Grows in from the bottom, or fades with reduced motion; closing runs the same way back.
  void setOpen(bool open);
  // Shown at rest at once, on a surface the compositor moves as one with its glass.
  void showAtRest();
  [[nodiscard]] bool open() const noexcept { return m_open; }
  // Runs when a close has played to its end.
  void setClosedCallback(std::function<void()> callback) { m_closed = std::move(callback); }
  // `x`, `y`: the top left corner on the surface.
  void layout(Renderer& renderer, const OskModel& model, float x, float y, float scale, const Mode& mode);
  [[nodiscard]] float x() const noexcept { return m_x; }
  [[nodiscard]] float y() const noexcept { return m_y; }
  [[nodiscard]] float scale() const noexcept { return m_scale; }
  [[nodiscard]] Node* node() const noexcept { return m_root; }

private:
  struct Cap {
    RectNode* halo = nullptr;
    RectNode* face = nullptr;
    Glyph* glyph = nullptr;
    Label* main = nullptr;
    Label* second = nullptr;
  };
  struct Ink;

  void settle();
  void drawCase(Renderer& renderer, const OskModel& model, const Mode& mode);
  void drawKey(Renderer& renderer, const OskModel& model, std::size_t index, const Mode& mode, const Ink& ink);
  void drawRing(Renderer& renderer, const OskModel& model, const Mode& mode, const Ink& ink);
  void drawLight(Renderer& renderer, float w, float h, float radius, float opacity);

  AnimationManager* m_animations = nullptr;
  AnimationManager::Id m_openAnim = 0;
  Node* m_root = nullptr;
  RectNode* m_shadow = nullptr;
  RectNode* m_case = nullptr;
  Image* m_light = nullptr;
  Node* m_haloLayer = nullptr;
  Node* m_faceLayer = nullptr;
  Node* m_legendLayer = nullptr;
  std::vector<Cap> m_caps;
  Node* m_ringLayer = nullptr;
  RectNode* m_ringShadow = nullptr;
  RectNode* m_ringFace = nullptr;
  RectNode* m_ringHub = nullptr;
  RectNode* m_ringPick = nullptr;
  Label* m_ringLetter = nullptr;
  std::vector<Label*> m_ringSigns;
  bool m_open = false;
  std::function<void()> m_closed;
  float m_shown = 0.0F;
  float m_x = 0.0F;
  float m_y = 0.0F;
  float m_scale = 1.0F;
  float m_travel = 0.0F;
};
