#pragma once

namespace andromeda {

  class ActivityPort;
  class AgentPort;
  class ColorPort;
  class EffectScreens;
  class FocusPort;
  class LockPort;
  class MagnifierPort;
  class ModelEvents;
  class OutputPolicyPort;
  class OverlayPort;
  class OverviewPort;
  class PointerPort;
  class ScreenListPort;
  class StillPort;
  class WindowEffectsPort;
  class XwaylandPort;

  // The parts of the policies that the model talks to. Most put themselves in while they live, and a stand-in that does
  // nothing takes their place, so no pointer is ever null. They change while windows live: ask here for every call.
  struct ModelPorts {
    ModelPorts();
    ModelPorts(const ModelPorts&) = delete;
    ModelPorts& operator=(const ModelPorts&) = delete;

    // Server sets these before anything of the model exists, and they outlive all of it.
    ActivityPort* activity = nullptr;
    FocusPort* focus = nullptr;
    ModelEvents* events = nullptr;
    OutputPolicyPort* outputPolicy = nullptr;
    OverlayPort* overlay = nullptr;
    ScreenListPort* screens = nullptr;
    EffectScreens* effectScreens = nullptr;
    WindowEffectsPort* windowEffects = nullptr;

    AgentPort* agent;
    OverviewPort* overview;
    PointerPort* pointer;
    XwaylandPort* xwayland;
    LockPort* lock;
    StillPort* still;
    ColorPort* color;
    MagnifierPort* magnifier;
  };

} // namespace andromeda
