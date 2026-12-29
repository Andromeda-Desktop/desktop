#pragma once

#include <cstdint>

namespace andromeda {

  class Workspace;
  class WorkspaceGroup;

  // What the parts below Gestures ask of it.
  class GesturesPart {
  public:
    GesturesPart(const GesturesPart&) = delete;
    GesturesPart& operator=(const GesturesPart&) = delete;

    // Ends an in-flight workspace swipe without settling its slide, for the overview to finish on the filmstrip.
    // `target` is where a release would land, the starting workspace when it would snap back; `offset` is the swipe's
    // position relative to it in rows. `group` is null when no swipe was in flight.
    struct SwitchPick {
      WorkspaceGroup* group = nullptr;
      Workspace* target = nullptr;
      double offset = 0;
      double velocity = 0; // rows/s
    };
    [[nodiscard]] virtual SwitchPick pickSwitchForOverview() = 0;
    // Mouse-button bindings use the same overscroll, velocity projection, and
    // column settling as the three-finger strip gesture, but pointer travel is
    // mapped one-to-one to content travel. The point picks the strip: the active
    // workspace, or the overview row under it while the overview is up.
    [[nodiscard]] virtual bool beginPointerScroll(double lx, double ly) = 0;
    virtual void updatePointerScroll(double dx, double dy, uint32_t timeMsec) = 0;
    virtual void endPointerScroll(bool cancelled, uint32_t timeMsec) = 0;

  protected:
    GesturesPart() = default;
    ~GesturesPart() = default;
  };

} // namespace andromeda
