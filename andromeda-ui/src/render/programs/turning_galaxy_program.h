#pragma once

#include "render/core/live_art_draw.h"
#include "render/core/shader_program.h"
#include "render/live/turning_galaxy.h"

#include <GLES2/gl2.h>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// Draws live::TurningGalaxy: the disc in one pass over the surface, then each star on its own small spot.
class TurningGalaxyProgram {
public:
  // Expects premultiplied-alpha blending.
  void draw(const LiveArtDraw& draw);
  void pruneExpired();
  void destroy();
  void abandon() noexcept;

private:
  enum Attribute : std::uint8_t { At, Kind, Color, AttributeCount };
  // A program and where its inputs are; -1 for what it does not have.
  struct Stage {
    ShaderProgram program;
    GLint time = -1, size = -1, place = -1, opacity = -1, path = -1, light = -1;
    std::array<GLint, live::TurningGalaxy::LayerCount> samplers{};
    std::array<GLint, AttributeCount> attributes{};

    void create(const char* vertex, const char* fragment);
  };
  struct Loaded {
    std::weak_ptr<const live::TurningGalaxy> art;
    std::uint64_t id = 0;
    std::array<GLuint, live::TurningGalaxy::LayerCount> textures{};
    GLuint stars = 0;
    GLsizei count = 0;
  };

  bool ensurePrograms();
  const Loaded& loaded(const std::shared_ptr<const live::TurningGalaxy>& art);

  Stage m_disc;
  Stage m_star;
  Stage m_meteor;
  bool m_tried = false;
  std::vector<Loaded> m_loaded;
};
