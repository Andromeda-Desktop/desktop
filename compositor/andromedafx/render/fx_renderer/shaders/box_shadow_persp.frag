varying vec2 v_card_uv;

uniform vec4 color;
uniform vec2 card_size;
uniform vec2 shadow_offset;
uniform float blur_sigma;
uniform float corner_radius;

// Signed distance to the card's rounded rectangle, in card pixels.
float card_distance(vec2 point) {
  vec2 half_size = 0.5 * card_size;
  vec2 q = abs(point - half_size) - (half_size - corner_radius);
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - corner_radius;
}

void main() {
  vec2 point = v_card_uv * card_size;
  // Like a CSS box-shadow, nothing under the card: a translucent card shows what is behind it, not its own shadow.
  float d = card_distance(point);
  float aa = max(length(vec2(dFdx(d), dFdy(d))), 1e-3) * 0.5;
  // Most of the quad lies under the card: leave it before the shadow.
  if (d < -aa) {
    discard;
  }
  // Without a mask the shader integrates.
  float shape = mask_scale > 0.0
      ? baked_shadow(point - shadow_offset, card_size)
      : roundedBoxShadow(shadow_offset, shadow_offset + card_size, point, blur_sigma, corner_radius);
  gl_FragColor = vec4(color.rgb, color.a * shape * smoothstep(-aa, aa, d));
}
