#include "render/backend/video_frame_schedule.h"

int main() {
  VisibleFrameRequest frame;
  if (frame.take(true)) {
    return 1;
  }
  frame.request();
  frame.request();
  for (int i = 0; i < 24; ++i) {
    frame.observeVisibility(false);
    if (frame.ready(false) || frame.take(false)) {
      return 2;
    }
  }
  if (!frame.ready(true) || !frame.take(true) || frame.take(true)) {
    return 3;
  }

  // A paused seek can clear mpv's new-frame bit before the window is uncovered.
  VideoRedraw draw;
  if (!frame.takeOcclusionRedraw() || frame.takeOcclusionRedraw()) {
    return 10;
  }
  draw.invalidate();
  if (!draw.needed(false) || !draw.failed()) {
    return 11;
  }
  draw.presented();

  frame.request();
  frame.observeVisibility(true);
  if (!frame.take(true) || frame.takeOcclusionRedraw()) {
    return 9;
  }

  if (draw.needed(false) || !draw.needed(true)) {
    return 4;
  }
  draw.invalidate();
  for (int i = 0; i < 3; ++i) {
    if (!draw.needed(false) || !draw.failed()) {
      return 5;
    }
  }
  if (draw.failed() || !draw.needed(false)) {
    return 6;
  }
  draw.presented();
  if (draw.needed(false) || !draw.failed() || !draw.needed(false)) {
    return 7;
  }
  draw.invalidate();
  return draw.failed() ? 0 : 8;
}
