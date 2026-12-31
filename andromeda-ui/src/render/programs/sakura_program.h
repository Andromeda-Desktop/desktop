#pragma once

#include "render/core/live_art_draw.h"
#include "render/core/shader_program.h"
#include "render/live/sakura.h"

#include <GLES2/gl2.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Draws live::Sakura: all layers in one pass over the surface, then each petal and mote on its own small spot.
class SakuraProgram {
public:
  // Expects premultiplied-alpha blending.
  void draw(const LiveArtDraw& draw);
  void pruneExpired();
  void destroy();
  void abandon() noexcept;

private:
  // As live::Sakura::Layer.
  static constexpr std::array<const char*, live::Sakura::LayerCount> kSamplers = {"u_sky",   "u_far", "u_middle",
                                                                                  "u_front", "u_sun", "u_glow"};
  enum Attribute : std::uint8_t { Place, Gives, Lights, Point, MoteCorner, AttributeCount };
  static constexpr std::array<const char*, AttributeCount> kAttributes = {
      "a_place", "a_give", "a_light", "a_point", "a_corner"
  };
  enum Buffer : std::uint8_t { PictureNet, PictureIndices, PetalNet, PetalIndices, BufferCount };

  // A program and where its inputs are; -1 for what it does not have.
  struct Stage {
    ShaderProgram program;
    GLint crop = -1, drift = -1, place = -1, night = -1, flicker = -1, opacity = -1;
    GLint turn = -1, middle = -1, size = -1, bend = -1, petal = -1, give = -1;
    GLint toward = -1, key = -1, around = -1, up = -1, down = -1;
    GLint mote = -1, color = -1;
    std::array<GLint, kSamplers.size()> samplers{};
    std::array<GLint, AttributeCount> attributes{};

    void create(const char* vertex, const std::string& fragment);
  };
  struct Loaded {
    std::weak_ptr<const live::Sakura> art;
    std::uint64_t id = 0;
    std::array<GLuint, live::Sakura::LayerCount> textures{};
  };

  bool ensurePrograms();
  const Loaded& loaded(const std::shared_ptr<const live::Sakura>& art);
  void share(const Stage& stage, const live::Sakura& art, const Mat3& place) const;
  void drawPetals(std::size_t from, std::size_t to, float width, float height, float opacity) const;

  Stage m_picture;
  Stage m_petal;
  Stage m_mote;
  bool m_tried = false;
  std::array<GLuint, BufferCount> m_buffers{};
  GLsizei m_pictureCount = 0;
  GLsizei m_petalCount = 0;
  std::vector<Loaded> m_loaded;
  live::Sakura::Frame m_frame; // kept for its room
};
