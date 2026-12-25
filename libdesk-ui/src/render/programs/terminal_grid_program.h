#pragma once

#include "render/core/shader_program.h"
#include "render/core/terminal_grid_draw.h"

#include <GLES2/gl2.h>

class TerminalGridProgram {
public:
  void ensureInitialized();
  void destroy();
  void abandon() noexcept;
  void draw(const TerminalGridDraw& grid) const;

private:
  void drawFill(const TerminalGridDraw& grid) const;
  void drawCells(const TerminalGridDraw& grid) const;

  ShaderProgram m_fill;
  GLint m_fillPosition = -1;
  GLint m_fillColor = -1;
  GLint m_fillSurface = -1;
  GLint m_fillTransform = -1;

  ShaderProgram m_cells;
  GLint m_cellsPosition = -1;
  GLint m_cellsTexcoord = -1;
  GLint m_cellsColor = -1;
  GLint m_cellsSurface = -1;
  GLint m_cellsTransform = -1;
  GLint m_cellsOpacity = -1;
  GLint m_cellsAtlasSize = -1;
  GLint m_cellsSampler = -1;
  GLuint m_quadIndices = 0;          // two triangles for each of kMaxQuads quads
  mutable TerminalGridQuads m_quads; // one draw's rows, in paint order
};
