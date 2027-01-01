#pragma once

#include "render/core/mat3.h"
#include "render/live/live_art.h"

#include <memory>

// What a live::Art shows now, over a box of `width` x `height` logical pixels.
struct LiveArtDraw {
  std::shared_ptr<const live::Art> art;
  float width = 0.0F;
  float height = 0.0F;
  float surfaceWidth = 0.0F;
  float surfaceHeight = 0.0F;
  float scale = 1.0F; // buffer px per logical px
  float opacity = 1.0F;
  Mat3 transform = Mat3::identity(); // from the box to the surface
};
