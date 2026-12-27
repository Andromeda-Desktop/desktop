#pragma once

#include "render/scene/node.h"

#include <filesystem>

class Box;
class Glyph;
class Image;

// A square album cover. fill_1 shows while the cover decodes; without a cover the disc symbol sits on it.
class CoverArt final : public Node {
public:
  // `round`: an artist's picture is a circle.
  explicit CoverArt(float scale, bool round = false);

  // Decodes only when the file or the size changes.
  void show(Renderer& renderer, const std::filesystem::path& path, float size);

protected:
  void doLayout(Renderer& renderer) override;

private:
  Box* m_plate = nullptr;
  Glyph* m_glyph = nullptr;
  Image* m_image = nullptr;
  std::filesystem::path m_path;
  float m_size = 0.0F;
  bool m_round = false;
};
