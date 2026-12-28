#pragma once

namespace andromeda {

  class AnimationLoop;
  class RenderDevice;
  class SceneLayers;
  class Screens;
  class SessionState;
  struct ModelPorts;

  // What windows, screens, workspaces and layer surfaces stand on: one reference per owner. It holds no state and has no
  // function, so nothing can be decided here. Every owner in it outlives the last window and output.
  struct ModelContext {
    RenderDevice& device;
    SceneLayers& layers;
    Screens& screens;
    const SessionState& session; // the model reads it, only Server writes it
    AnimationLoop& animation;
    const ModelPorts& ports;
  };

} // namespace andromeda
