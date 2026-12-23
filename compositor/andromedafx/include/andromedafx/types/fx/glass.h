#ifndef TYPES_FX_GLASS_H
#define TYPES_FX_GLASS_H

#include <stdbool.h>

// The look of role glass at one moment (protocol/glass_role.h Recipe). Lengths are logical px, tones encoded.
struct fx_glass {
  bool on;
  float white[4]; // darkest and brightest tone, curve, colour boost under white ink
  float black[4]; // the same under black ink
  float ink;      // 0 white ink to 1 black ink
  float appear;   // how much the glass exists, 0 to 1
  float blur;     // Gaussian sigma of the backdrop; the node's strength scales it (a fade)
  float bezel;
  float bend;
  float rim;
  float shadow; // the drop shadow's strength: it marks the edge too, so the dark line weakens with it
};

#endif
