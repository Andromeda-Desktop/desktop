#pragma once

class WaylandSurface;

namespace capture {

  // Keeps a surface of the shell out of every picture and recording. The one place that asks for it: the request comes
  // with a later version of dsk_surface_v1. Until then nothing can, and the caller keeps the surface off the video
  // itself.
  [[nodiscard]] inline bool canExcludeSurfaces() { return false; }
  inline void excludeSurface(WaylandSurface& /*surface*/) {}

} // namespace capture
