#pragma once

#include "shell/chrome_transition.h"
#include "wayland/dsk_surface_client.h"

#include <functional>

namespace shell {

  // Compositor-driven motion of one chrome surface (bar or dock), on the dsk client's Translate and Opacity.

  // Puts a new surface in its start pose: offset toward its edge and opacity 0 (opacity 0 only when `translate` is false).
  void chromeSetStartPose(DskSurfaceClient& dsk, const ChromeOffset& offset, bool translate);

  // Springs to rest on spring.page. onDone runs when the opacity animation ends for any reason.
  void chromeAnimateArrival(DskSurfaceClient& dsk, bool translate, std::function<void()> onDone);

  // Springs toward the edge (when `translate`) and to opacity 0 on spring.close. finish gets the opacity animation's
  // end reason.
  void chromeAnimateExit(DskSurfaceClient& dsk, const ChromeOffset& offset, bool translate, ChromeTransition::Finish finish);

  // The island is a decoration: it fades and scales about its own centre, with no travel. `scale` is false under
  // reduced motion (opacity only).
  void chromeSetDecorationStart(DskSurfaceClient& dsk, bool scale);
  void chromeAnimateDecorationArrival(DskSurfaceClient& dsk, bool scale, std::function<void()> onDone);
  void chromeAnimateDecorationExit(DskSurfaceClient& dsk, bool scale, ChromeTransition::Finish finish);

  [[nodiscard]] ChromeTransition::EndReason chromeEndReason(DskSurfaceClient::EndReason reason);

} // namespace shell
