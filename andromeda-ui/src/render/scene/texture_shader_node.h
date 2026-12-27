#pragma once

#include "render/core/texture_shader_draw.h"
#include "render/scene/node.h"

#include <algorithm>
#include <vector>

// A trusted caller's fragment shader over one texture (contract: TextureShaderDraw). Draws nothing without a texture.
class TextureShaderNode final : public Node {
public:
  TextureShaderNode() : Node(NodeType::TextureShader) { setHitTestVisible(false); }

  // The source must outlive the node (a string literal); the backend compiles each source once.
  void setFragment(std::string_view fragment) {
    if (fragment != m_fragment) {
      m_fragment = fragment;
      markPaintDirty();
    }
  }
  void setTexture(TextureId texture) {
    if (texture != m_texture) {
      m_texture = texture;
      markPaintDirty();
    }
  }
  void setUniform(std::string_view name, float value) {
    const auto it = std::ranges::find(m_uniforms, name, &ShaderUniform::name);
    if (it == m_uniforms.end()) {
      m_uniforms.push_back({.name = name, .value = value});
    } else if (it->value == value) {
      return;
    } else {
      it->value = value;
    }
    markPaintDirty();
  }
  // One more texture of the shader; none for a sampler that it does not read now.
  void setTexture(std::string_view name, TextureId texture) {
    const auto it = std::ranges::find(m_textures, name, &ShaderTexture::name);
    if (it == m_textures.end()) {
      m_textures.push_back({.name = name, .texture = texture});
    } else if (it->texture == texture) {
      return;
    } else {
      it->texture = texture;
    }
    markPaintDirty();
  }

  [[nodiscard]] std::string_view fragment() const noexcept { return m_fragment; }
  [[nodiscard]] TextureId texture() const noexcept { return m_texture; }
  [[nodiscard]] std::span<const ShaderUniform> uniforms() const noexcept { return m_uniforms; }
  [[nodiscard]] std::span<const ShaderTexture> textures() const noexcept { return m_textures; }

private:
  std::string_view m_fragment;
  TextureId m_texture;
  std::vector<ShaderUniform> m_uniforms;
  std::vector<ShaderTexture> m_textures;
};
