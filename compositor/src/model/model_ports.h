#pragma once

namespace andromeda {

  class ColorPort;
  class LockPort;
  class MagnifierPort;
  class OverviewPort;
  class PointerPort;
  class StillPort;
  class XwaylandPort;

  // The parts of the policies that the model talks to. Each puts itself in while it lives, and a stand-in that does
  // nothing takes its place, so no pointer is ever null. They change while windows live: ask here for every call.
  struct ModelPorts {
    ModelPorts();
    ModelPorts(const ModelPorts&) = delete;
    ModelPorts& operator=(const ModelPorts&) = delete;

    OverviewPort* overview;
    PointerPort* pointer;
    XwaylandPort* xwayland;
    LockPort* lock;
    StillPort* still;
    ColorPort* color;
    MagnifierPort* magnifier;
  };

} // namespace andromeda
