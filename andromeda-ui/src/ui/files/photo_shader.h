#pragma once

#include "ui/files/photo_edit.h"

class TextureShaderNode;

// Draws the editor's photo with its grade live, so a step of a control sends no pixels. photo_edit::light works the same
// formula out for the saved file: a change to one belongs in the other.
namespace photo_shader {

  // `node` shows a texture `aspect` wide by high, filled into its rect from the middle; 0 stretches it.
  void setUp(TextureShaderNode& node, float aspect);
  // The node's rounded corner, in its own units.
  void setShape(TextureShaderNode& node, float radius);
  // `sweep` runs that value through its range across the node, `inset` in from both ends.
  void setGrade(TextureShaderNode& node, const photo_edit::Grade& grade, float photo_edit::Grade::* sweep = nullptr, float inset = 0.0F);

} // namespace photo_shader
