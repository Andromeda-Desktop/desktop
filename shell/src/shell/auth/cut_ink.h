#pragma once

#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/glass_shape.h"
#include "render/core/texture_handle.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

class ImageNode;
class Node;
class Renderer;

// Solid and tinted digits that something of the wallpaper stands in front of: a picture of their ink and its halo with
// the front cut out (the compositor cuts it out of glass). It lies where the digits lie, which hide while it shows.
class CutInk {
public:
  struct Ink {
    // Straight; where `gradientTo` is set, the one it runs from, corner to corner.
    Color colour;
    std::optional<Color> gradientTo;
    // The dark halo round the letters, this opaque.
    float halo = 0.0F;
    bool operator==(const Ink&) const = default;
  };

  CutInk() = default;
  ~CutInk();
  CutInk(const CutInk&) = delete;
  CutInk& operator=(const CutInk&) = delete;

  // `coverage` of letters with room for their halo, and that halo. Need no renderer, so a worker can run them.
  // `scale`: the text scale.
  [[nodiscard]] static GlassCoverage padded(const GlassCoverage& coverage, float scale);
  [[nodiscard]] static std::vector<std::uint8_t> haloOf(const GlassCoverage& padded, float scale);

  // `animations`: for one that setWhole() moves.
  void build(Node& parent, AnimationManager* animations = nullptr);
  // `front`, `halo`: of `padded`'s size. Nothing in front: the picture goes.
  // An empty `halo`: the letters have none.
  void draw(
      Renderer& renderer, const GlassCoverage& padded, const std::vector<std::uint8_t>& halo,
      const std::vector<std::uint8_t>& front, const Ink& ink
  );
  void drop();
  // The picture behind the letters is drawn blurred: they come out whole in front of it, and go back.
  void setWhole(bool whole);
  [[nodiscard]] bool shown() const;

private:
  struct Picture {
    ImageNode* node = nullptr;
    TextureHandle texture;
  };
  void put(Renderer& renderer, Picture& picture, const std::vector<std::uint8_t>& pixels, const GlassCoverage& box);
  void unload(Picture& picture);
  void show(float share);

  // The ink that shows, and what the front hides of it: together the whole letters.
  Picture m_seen;
  Picture m_hidden;
  AnimationManager* m_animations = nullptr;
  AnimationManager::Id m_anim = 0;
  bool m_whole = false;
  // How much of what is hidden shows.
  float m_share = 0.0F;
  Renderer* m_renderer = nullptr;
};
