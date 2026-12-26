#pragma once

#include "render/backend/render_backend.h"
#include "render/core/shader_program.h"

// The GPU half of picture::Layout: draws it into a framebuffer and reads that into a pixel buffer, which the GPU fills
// while the render thread goes on.
class GlesPictureReader {
public:
  explicit GlesPictureReader(RenderBackend& backend) : m_backend(backend) {}

  // The caller makes the backend's context current first and forgets the GL state that it caches afterwards. `width`
  // and `height` of the layout fit a texture.
  [[nodiscard]] std::unique_ptr<RenderPictureRead> read(
      const picture::Layout& layout, std::span<const picture::Source> sources, std::span<const TextureId> textures
  );
  // Builds the program unless it is there; false when the driver refuses it. The context is current here too.
  bool prepare();
  void destroy() { m_program.destroy(); }
  void abandon() noexcept { m_program.abandon(); }

private:
  RenderBackend& m_backend;
  ShaderProgram m_program;
};
