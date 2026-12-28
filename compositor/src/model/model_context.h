#pragma once

namespace andromeda {

  class AnimationLoop;
  class RenderDevice;
  class SceneLayers;
  class SessionState;

  // What windows, screens, workspaces and layer surfaces stand on: one reference per owner. It holds no state and has no
  // function, so nothing can be decided here. Every owner in it outlives the last window and output.
  struct ModelContext {
    RenderDevice& device;
    SceneLayers& layers;
    const SessionState& session; // the model reads it, only Server writes it
    AnimationLoop& animation;
  };

} // namespace andromeda
