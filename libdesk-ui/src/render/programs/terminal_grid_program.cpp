#include "render/programs/terminal_grid_program.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace {

  constexpr char kFillVertex[] = R"(
precision highp float;

attribute vec2 a_position;
uniform vec2 u_surface_size;
uniform mat3 u_transform;

void main() {
    vec3 pixel = u_transform * vec3(a_position, 1.0);
    vec2 n = pixel.xy / u_surface_size;
    gl_Position = vec4(n.x * 2.0 - 1.0, 1.0 - n.y * 2.0, 0.0, 1.0);
}
)";

  constexpr char kFillFragment[] = R"(
precision mediump float;
uniform vec4 u_color;
void main() { gl_FragColor = u_color; }
)";

  constexpr char kCellsVertex[] = R"(
precision highp float;

attribute vec2 a_position;
attribute vec2 a_texcoord;
attribute vec4 a_color;
uniform vec2 u_surface_size;
uniform mat3 u_transform;
uniform float u_opacity;
uniform vec2 u_atlas_size;
varying vec2 v_texcoord;
varying vec4 v_color;

void main() {
    vec3 pixel = u_transform * vec3(a_position, 1.0);
    vec2 n = pixel.xy / u_surface_size;
    v_texcoord = a_texcoord / u_atlas_size;
    v_color = vec4(a_color.rgb * a_color.a, a_color.a) * u_opacity;
    gl_Position = vec4(n.x * 2.0 - 1.0, 1.0 - n.y * 2.0, 0.0, 1.0);
}
)";

  // The atlas is premultiplied RGBA: coverage glyphs and the block behind plain rects are white and take v_color,
  // colour glyphs get a white v_color.
  constexpr char kCellsFragment[] = R"(
precision mediump float;
uniform sampler2D u_atlas;
varying vec2 v_texcoord;
varying vec4 v_color;
void main() { gl_FragColor = v_color * texture2D(u_atlas, v_texcoord); }
)";

  // A maximized window at 2880x1800 full of text takes three draws of this size.
  constexpr std::size_t kMaxQuads = 4096;

  static_assert(sizeof(TerminalGridVertex) == 12);

} // namespace

void TerminalGridProgram::ensureInitialized() {
  if (m_fill.isValid() && m_cells.isValid() && m_quadIndices != 0) {
    return;
  }
  m_fill.create(kFillVertex, kFillFragment);
  m_fillPosition = glGetAttribLocation(m_fill.id(), "a_position");
  m_fillColor = glGetUniformLocation(m_fill.id(), "u_color");
  m_fillSurface = glGetUniformLocation(m_fill.id(), "u_surface_size");
  m_fillTransform = glGetUniformLocation(m_fill.id(), "u_transform");

  m_cells.create(kCellsVertex, kCellsFragment);
  m_cellsPosition = glGetAttribLocation(m_cells.id(), "a_position");
  m_cellsTexcoord = glGetAttribLocation(m_cells.id(), "a_texcoord");
  m_cellsColor = glGetAttribLocation(m_cells.id(), "a_color");
  m_cellsSurface = glGetUniformLocation(m_cells.id(), "u_surface_size");
  m_cellsTransform = glGetUniformLocation(m_cells.id(), "u_transform");
  m_cellsOpacity = glGetUniformLocation(m_cells.id(), "u_opacity");
  m_cellsAtlasSize = glGetUniformLocation(m_cells.id(), "u_atlas_size");
  m_cellsSampler = glGetUniformLocation(m_cells.id(), "u_atlas");

  std::vector<GLushort> indices;
  indices.reserve(kMaxQuads * 6);
  for (std::size_t quad = 0; quad < kMaxQuads; ++quad) {
    for (const std::size_t corner : {0, 1, 2, 1, 3, 2}) {
      indices.push_back(static_cast<GLushort>(quad * 4 + corner));
    }
  }
  if (m_quadIndices == 0) {
    glGenBuffers(1, &m_quadIndices);
  }
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_quadIndices);
  glBufferData(
      GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * sizeof(GLushort)), indices.data(),
      GL_STATIC_DRAW
  );
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
}

void TerminalGridProgram::destroy() {
  m_fill.destroy();
  m_cells.destroy();
  if (m_quadIndices != 0) {
    glDeleteBuffers(1, &m_quadIndices);
    m_quadIndices = 0;
  }
}

void TerminalGridProgram::abandon() noexcept {
  m_fill.abandon();
  m_cells.abandon();
  m_quadIndices = 0;
}

void TerminalGridProgram::draw(const TerminalGridDraw& grid) const {
  if ((grid.phases & kTerminalGridFill) != 0) {
    drawFill(grid);
  }
  if ((grid.phases & (kTerminalGridBackgrounds | kTerminalGridText)) != 0) {
    drawCells(grid);
  }
}

void TerminalGridProgram::drawFill(const TerminalGridDraw& grid) const {
  const std::array<float, 8> corners{0.0F, 0.0F, grid.width, 0.0F, 0.0F, grid.height, grid.width, grid.height};
  glUseProgram(m_fill.id());
  glUniform2f(m_fillSurface, grid.surfaceWidth, grid.surfaceHeight);
  glUniformMatrix3fv(m_fillTransform, 1, GL_FALSE, grid.transform.m.data());
  glUniform4f(
      m_fillColor, grid.background[0] * grid.opacity, grid.background[1] * grid.opacity,
      grid.background[2] * grid.opacity, grid.background[3] * grid.opacity
  );
  const auto position = static_cast<GLuint>(m_fillPosition);
  glEnableVertexAttribArray(position);
  glVertexAttribPointer(position, 2, GL_FLOAT, GL_FALSE, 0, corners.data());
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glDisableVertexAttribArray(position);
}

void TerminalGridProgram::drawCells(const TerminalGridDraw& grid) const {
  if (!grid.atlas.valid()) {
    return;
  }
  const auto add = [&](const TerminalGridRow& row, const TerminalGridQuads& quads, int index) {
    const int y = index * grid.rowHeight;
    if (static_cast<float>(y + row.bottom) <= grid.areaTop || static_cast<float>(y + row.top) >= grid.areaBottom) {
      return;
    }
    const std::size_t first = m_quads.size();
    m_quads.insert(m_quads.end(), quads.begin(), quads.end());
    for (TerminalGridVertex& vertex : std::span(m_quads).subspan(first)) {
      vertex.y = static_cast<std::int16_t>(vertex.y + y);
    }
  };
  const int rows = static_cast<int>(grid.rows.size());
  m_quads.clear();
  if ((grid.phases & kTerminalGridBackgrounds) != 0) {
    for (int row = 0; row < rows; ++row) {
      const TerminalGridRow& quads = grid.rows[static_cast<std::size_t>(row)];
      add(quads, quads.backgrounds, row);
    }
  }
  if ((grid.phases & kTerminalGridText) != 0) {
    for (int row = 0; row < rows; ++row) {
      const TerminalGridRow& quads = grid.rows[static_cast<std::size_t>(row)];
      add(quads, quads.text, row);
    }
    if (grid.cursor != nullptr) {
      add(*grid.cursor, grid.cursor->backgrounds, grid.cursorRow);
      add(*grid.cursor, grid.cursor->text, grid.cursorRow);
    }
  }
  if (m_quads.empty()) {
    return;
  }

  glUseProgram(m_cells.id());
  glUniform2f(m_cellsSurface, grid.surfaceWidth, grid.surfaceHeight);
  glUniformMatrix3fv(m_cellsTransform, 1, GL_FALSE, grid.cellTransform.m.data());
  glUniform1f(m_cellsOpacity, grid.opacity);
  glUniform2f(m_cellsAtlasSize, static_cast<float>(grid.atlasWidth), static_cast<float>(grid.atlasHeight));
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(grid.atlas.value()));
  glUniform1i(m_cellsSampler, 0);
  const auto position = static_cast<GLuint>(m_cellsPosition);
  const auto texcoord = static_cast<GLuint>(m_cellsTexcoord);
  const auto color = static_cast<GLuint>(m_cellsColor);
  glEnableVertexAttribArray(position);
  glEnableVertexAttribArray(texcoord);
  glEnableVertexAttribArray(color);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_quadIndices);
  constexpr GLsizei kStride = sizeof(TerminalGridVertex);
  for (std::size_t first = 0; first < m_quads.size(); first += kMaxQuads * 4) {
    const TerminalGridVertex* v = m_quads.data() + first;
    const std::size_t quads = std::min(kMaxQuads, (m_quads.size() - first) / 4);
    glVertexAttribPointer(position, 2, GL_SHORT, GL_FALSE, kStride, &v->x);
    glVertexAttribPointer(texcoord, 2, GL_UNSIGNED_SHORT, GL_FALSE, kStride, &v->u);
    glVertexAttribPointer(color, 4, GL_UNSIGNED_BYTE, GL_TRUE, kStride, v->color.data());
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(quads * 6), GL_UNSIGNED_SHORT, nullptr);
  }
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDisableVertexAttribArray(position);
  glDisableVertexAttribArray(texcoord);
  glDisableVertexAttribArray(color);
}
