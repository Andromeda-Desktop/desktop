#pragma once

#include "model/model_ports.h"

namespace andromeda {

  class AnimationLoop;
  struct ClientProtocols;
  class DisplacedWindows;
  class EffectRegistry;
  class EffectSlots;
  class LayerSurfaces;
  class PopupReturns;
  class RenderDevice;
  class SceneLayers;
  class Screens;
  class SessionState;
  class Windows;

  // What windows, screens, workspaces and layer surfaces stand on: one reference per owner. It holds no state and has no
  // function, so nothing can be decided here. Every owner in it outlives the last window and output.
  struct ModelContext {
    RenderDevice& device;
    SceneLayers& layers;
    Screens& screens;
    Windows& windows;
    LayerSurfaces& layerSurfaces;
    DisplacedWindows& displaced;
    const SessionState& session; // the model reads it, only Server writes it
    AnimationLoop& animation;
    EffectRegistry& effects;
    EffectSlots& effectSlots;
    PopupReturns& popupReturns;
    const ClientProtocols& protocols;
    const ModelPorts& ports;
  };

} // namespace andromeda
