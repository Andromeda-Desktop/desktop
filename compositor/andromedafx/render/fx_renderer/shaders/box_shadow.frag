varying vec4 v_color;
varying vec2 v_texcoord;

uniform vec2 position;
uniform vec2 size;
uniform float blur_sigma;
uniform float inset;
uniform float corner_radius;
uniform vec2 clip_position;
uniform vec2 clip_size;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;

float corner_alpha(
    vec2 size, vec2 position, bool is_cutout, float radius_tl, float radius_tr, float radius_bl, float radius_br
);

void main() {
  float clip_corner_alpha = corner_alpha(
      clip_size - 1.5, clip_position + 0.75, true, clip_radius_top_left, clip_radius_top_right, clip_radius_bottom_left,
      clip_radius_bottom_right
  );
  // The cut under the shape is 0 whatever the shadow is: skip the integral there (a third of a tile shadow on gen9).
  if (clip_corner_alpha <= 0.0) {
    gl_FragColor = vec4(0.0);
    return;
  }

  float shadow_alpha;
#ifdef SHADOW_BAKED
  shadow_alpha = v_color.a * baked_shadow(gl_FragCoord.xy - position - inset, size - 2.0 * inset);
#else
  if (blur_sigma <= 0.0) {
    shadow_alpha = v_color.a;
  } else {
    shadow_alpha =
        v_color.a
        * roundedBoxShadow(
            position + inset, position + size - inset, gl_FragCoord.xy, blur_sigma * 0.5, corner_radius
        );
  }
#endif

  gl_FragColor = vec4(v_color.rgb, shadow_alpha) * clip_corner_alpha;
}
