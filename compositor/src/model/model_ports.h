#pragma once

namespace andromeda {

  class ColorPort;
  class FocusPort;
  class LockPort;
  class MagnifierPort;
  class ModelEvents;
  class OverviewPort;
  class PointerPort;
  class StillPort;
  class XwaylandPort;

  // The parts of the policies that the model talks to. Most put themselves in while they live, and a stand-in that does
  // nothing takes their place, so no pointer is ever null. They change while windows live: ask here for every call.
  struct ModelPorts {
    ModelPorts();
    ModelPorts(const ModelPorts&) = delete;
    ModelPorts& operator=(const ModelPorts&) = delete;

    // Server sets these two before anything of the model exists, and they outlive all of it.
    FocusPort* focus = nullptr;
    ModelEvents* events = nullptr;

    OverviewPort* overview;
    PointerPort* pointer;
    XwaylandPort* xwayland;
    LockPort* lock;
    StillPort* still;
    ColorPort* color;
    MagnifierPort* magnifier;
  };

} // namespace andromeda
