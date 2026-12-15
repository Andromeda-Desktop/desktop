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
  // Most of the quad lies under the card: leave it before the costly integral.
  if (d < -aa) {
    discard;
  }
  vec2 lower = shadow_offset;
  vec2 upper = shadow_offset + card_size;
  float alpha = color.a * roundedBoxShadow(lower, upper, point, blur_sigma, corner_radius);
  gl_FragColor = vec4(color.rgb, alpha * smoothstep(-aa, aa, d));
}
