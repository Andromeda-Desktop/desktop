#pragma once

#include "render/core/live_scene_draw.h"
#include "render/core/shader_program.h"

#include <GLES2/gl2.h>
#include <cstdint>
#include <vector>

// Draws live scenes: each part is one textured quad or one strip of antialiased lines.
class LiveSceneProgram {
public:
  // Expects premultiplied-alpha blending.
  void draw(const LiveSceneDraw& draw);
  void destroy();
  void abandon() noexcept;

private:
  struct Loaded {
    std::weak_ptr<const live::Scene> scene;
    std::uint64_t id = 0;
    std::vector<GLuint> textures; // one per part, 0 for lines
    GLuint lines = 0;             // the lines of all parts, one after another
  };

  bool ensurePrograms();
  const Loaded& loaded(const std::shared_ptr<const live::Scene>& scene);
  static void release(Loaded& loaded);

  ShaderProgram m_picture;
  ShaderProgram m_line;
  bool m_tried = false;
  struct {
    GLint position = -1, surface = -1, transform = -1, box = -1, texture = -1, opacity = -1;
  } m_pu;
  struct {
    GLint point = -1, normal = -1, side = -1, color = -1, surface = -1, transform = -1, scale = -1, opacity = -1;
  } m_lu;
  std::vector<Loaded> m_loaded;
};
