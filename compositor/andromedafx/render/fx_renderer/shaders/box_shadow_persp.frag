varying vec2 v_card_uv;

uniform vec4 color;
uniform vec2 card_size;
uniform vec2 shadow_offset;
uniform float blur_sigma;
uniform float corner_radius;

// A baked shadow replaces the integral when mask_scale > 0. The mask holds the shadow of the card shrunk to
// 2 * slice_half card pixels per side, mask_reach texels of margin around it, mask_scale texels per card pixel, valid
// in its first mask_extent texels of a mask_buffer texture.
uniform sampler2D shadow_mask;
uniform float mask_scale;
uniform float slice_half;
uniform float mask_reach;
uniform vec2 mask_extent;
uniform vec2 mask_buffer;

// Signed distance to the card's rounded rectangle, in card pixels.
float card_distance(vec2 point) {
  vec2 half_size = 0.5 * card_size;
  vec2 q = abs(point - half_size) - (half_size - corner_radius);
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - corner_radius;
}

// The shadow's alpha from the baked mask: past slice_half from a side the shadow no longer changes along that axis, so
// the middle of the card folds onto the mask's centre.
float baked_shadow(vec2 point) {
  vec2 from_corner = point - shadow_offset;
  vec2 folded = min(from_corner, vec2(slice_half)) + max(from_corner - (card_size - slice_half), 0.0);
  vec2 texel = clamp(folded * mask_scale + mask_reach, vec2(0.5), mask_extent - 0.5);
  return texture2D(shadow_mask, texel / mask_buffer).a;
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
  float shape = mask_scale > 0.0
      ? baked_shadow(point)
      : roundedBoxShadow(shadow_offset, shadow_offset + card_size, point, blur_sigma, corner_radius);
  gl_FragColor = vec4(color.rgb, color.a * shape * smoothstep(-aa, aa, d));
}
