#pragma once

#include "render/core/color.h"
#include "render/core/texture_handle.h"
#include "ui/files/photo_edit.h"
#include "ui/files/photo_parts.h"

#include <span>

class TextureShaderNode;

// Draws the editor's photo with its grade live, so a step of a control sends no pixels. photo_edit::light works the same
// formula out for the saved file: a change to one belongs in the other.
namespace photo_shader {

  // `node` shows a texture `aspect` wide by high, filled into its rect from the middle; 0 stretches it.
  void setUp(TextureShaderNode& node, float aspect);
  // The same for the photo itself, stretched over its node, with the light of its parts and a marked area on it.
  void setUpPhoto(TextureShaderNode& node);
  // The photo's `photo_edit::Beyond` as a texture, laid like the photo; none = it has none.
  void setBeyond(TextureShaderNode& node, TextureId beyond, float top);
  // The parts' light. Their covers are textures: parts 0 to 3 in the red, green, blue and alpha of `first`, the others
  // in `second`.
  void setParts(TextureShaderNode& node, std::span<const photo_edit::Part> parts, TextureId first, TextureId second);
  // Tints what `area` covers of the turned photo, in its alpha, and draws a line around it. None = nothing marked.
  // `region` is what the node shows of that photo.
  void setMarked(TextureShaderNode& node, TextureId area, const Color& tint, const photo_parts::Bounds& region);
  // The node's rounded corner, in its own units.
  void setShape(TextureShaderNode& node, float radius);
  // `sweep` runs that value through its range across the node, `inset` in from both ends.
  void setGrade(TextureShaderNode& node, const photo_edit::Grade& grade, float photo_edit::Grade::* sweep = nullptr, float inset = 0.0F);

} // namespace photo_shader
