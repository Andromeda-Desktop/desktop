#pragma once

#include "render/core/mat3.h"
#include "render/live/live_scene.h"

#include <memory>

// One frame of a live scene. The pictures and lines of the scene go to the GPU once; a frame only sets transforms.
struct LiveSceneDraw {
  std::shared_ptr<const live::Scene> scene;
  double seconds = 0.0;
  float surfaceWidth = 0.0F;
  float surfaceHeight = 0.0F;
  float scale = 1.0F; // buffer px per logical px
  float opacity = 1.0F;
  Mat3 transform = Mat3::identity(); // from the drawing's units to the surface
};
