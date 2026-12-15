#include "shell/chrome_motion.h"

#include "design_tokens.h"

#include <utility>

namespace shell {

  using Property = DskSurfaceClient::Property;
  using Curve = DskSurfaceClient::Curve;

  ChromeTransition::EndReason chromeEndReason(DskSurfaceClient::EndReason reason) {
    switch (reason) {
    case DskSurfaceClient::EndReason::Finished:
      return ChromeTransition::EndReason::Finished;
    case DskSurfaceClient::EndReason::Retargeted:
      return ChromeTransition::EndReason::Retargeted;
    case DskSurfaceClient::EndReason::Cancelled:
      return ChromeTransition::EndReason::Cancelled;
    }
    return ChromeTransition::EndReason::Cancelled;
  }

  void chromeSetStartPose(DskSurfaceClient& dsk, const ChromeOffset& offset, bool translate) {
    if (translate) {
      dsk.set(Property::Translate, {offset.dx, offset.dy, 0.0, 0.0});
    }
    dsk.set(Property::Opacity, {0.0, 0.0, 0.0, 0.0});
  }

  void chromeAnimateArrival(DskSurfaceClient& dsk, bool translate, std::function<void()> onDone) {
    if (translate) {
      dsk.animate(Property::Translate, Curve::SpringPage, {0.0, 0.0, 0.0, 0.0});
    }
    dsk.animate(
        Property::Opacity, Curve::SpringPage, {1.0, 0.0, 0.0, 0.0},
        [onDone = std::move(onDone)](DskSurfaceClient::EndReason /*reason*/) {
          if (onDone) {
            onDone();
          }
        }
    );
  }

  void chromeAnimateExit(
      DskSurfaceClient& dsk, const ChromeOffset& offset, bool translate, ChromeTransition::Finish finish
  ) {
    if (translate) {
      dsk.animate(Property::Translate, Curve::SpringClose, {offset.dx, offset.dy, 0.0, 0.0});
    }
    dsk.animate(
        Property::Opacity, Curve::SpringClose, {0.0, 0.0, 0.0, 0.0},
        [finish = std::move(finish)](DskSurfaceClient::EndReason reason) {
          if (finish) {
            finish(chromeEndReason(reason));
          }
        }
    );
  }

  void chromeSetDecorationStart(DskSurfaceClient& dsk, bool scale) {
    if (scale) {
      dsk.set(Property::Scale, {Tokens::motionDecorationScale, 0.0, 0.0, 0.0});
    }
    dsk.set(Property::Opacity, {0.0, 0.0, 0.0, 0.0});
  }

  void chromeAnimateDecorationArrival(DskSurfaceClient& dsk, bool scale, std::function<void()> onDone) {
    if (scale) {
      dsk.animate(Property::Scale, Curve::SpringPage, {1.0, 0.0, 0.0, 0.0});
    }
    dsk.animate(
        Property::Opacity, Curve::SpringPage, {1.0, 0.0, 0.0, 0.0},
        [onDone = std::move(onDone)](DskSurfaceClient::EndReason /*reason*/) {
          if (onDone) {
            onDone();
          }
        }
    );
  }

  void chromeAnimateDecorationExit(DskSurfaceClient& dsk, bool scale, ChromeTransition::Finish finish) {
    if (scale) {
      dsk.animate(Property::Scale, Curve::SpringClose, {Tokens::motionDecorationScale, 0.0, 0.0, 0.0});
    }
    dsk.animate(
        Property::Opacity, Curve::SpringClose, {0.0, 0.0, 0.0, 0.0},
        [finish = std::move(finish)](DskSurfaceClient::EndReason reason) {
          if (finish) {
            finish(chromeEndReason(reason));
          }
        }
    );
  }

} // namespace shell
