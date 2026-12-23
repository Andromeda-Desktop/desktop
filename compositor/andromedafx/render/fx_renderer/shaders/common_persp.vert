// Two programs share the edge between a card's rim and its body: the same vertex must land on the same place in both.
invariant gl_Position;

uniform mat4 mvp;
uniform mat3 tex_proj;
attribute vec2 pos;
varying vec2 v_texcoord;
varying vec2 v_card_uv;

void main() {
  gl_Position = vec4(pos, 0.0, 1.0) * mvp;
  v_texcoord = (vec3(pos, 1.0) * tex_proj).xy;
  v_card_uv = pos;
}
