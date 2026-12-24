#pragma once

// The edges of a LensTrack's pane and their speed, for a track that takes that one's place.
struct LensMotion {
  float start = 0.0F;
  float end = 0.0F;
  float startVelocity = 0.0F;
  float endVelocity = 0.0F;
  bool shown = false;
  bool moving = false;
};
