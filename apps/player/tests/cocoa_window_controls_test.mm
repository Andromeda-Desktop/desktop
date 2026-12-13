#include "cocoa_window_controls_test.h"

#include "cocoa/cocoa_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>

namespace {
  constexpr NSWindowButton types[] = {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton};

  bool checkButtons(NSWindow* window, float height, const NSSize* sizes) {
    NSRect group = NSZeroRect;
    for (size_t i = 0; i < std::size(types); ++i) {
      NSButton* button = [window standardWindowButton:types[i]];
      if (!button || button.window != window || [button isHiddenOrHasHiddenAncestor]
          || !NSEqualSizes(button.frame.size, sizes[i])) {
        return false;
      }
      NSRect rect = [window.contentView convertRect:button.bounds fromView:button];
      NSRect bounds = [window.contentView convertRect:button.superview.bounds fromView:button.superview];
      if (NSIsEmptyRect(rect) || !NSContainsRect(bounds, rect) || NSMinY(rect) < 0 || NSMaxY(rect) > height) {
        return false;
      }
      CGFloat center = std::clamp(height * 0.5, NSMinY(bounds) + NSHeight(rect) * 0.5,
                                 NSMaxY(bounds) - NSHeight(rect) * 0.5);
      if (std::abs(NSMidY(rect) - center) > 0.5) {
        return false;
      }
      group = NSUnionRect(group, rect);
    }
    std::printf("width=%.1f header=%.1f buttons=%.1f..%.1f centerY=%.1f\n",
                NSWidth(window.contentView.bounds), height, NSMinX(group), NSMaxX(group), NSMidY(group));
    return NSMinX(group) >= 0 && NSMaxX(group) < NSMidX(window.contentView.bounds);
  }

  bool changeFullscreen(Display& display, Toplevel& surface, NSWindow* window, bool enter) {
    NSNotificationName name = enter ? NSWindowDidEnterFullScreenNotification : NSWindowDidExitFullScreenNotification;
    __block bool done = false;
    NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
    id observer = [center addObserverForName:name object:window queue:nil usingBlock:^(NSNotification*) { done = true; }];
    surface.setFullscreen(enter);
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:8];
    while (!done && deadline.timeIntervalSinceNow > 0) {
      display.wait(nullptr, 0, 50);
    }
    [center removeObserver:observer];
    return done && surface.state().fullscreen == enter;
  }
} // namespace

void clickClose(Toplevel& surface) {
  NSWindow* window = dynamic_cast<CocoaToplevel&>(surface).window();
  [[window standardWindowButton:NSWindowCloseButton] performClick:nil];
}

int exerciseControls(Display& display, Toplevel& surface, AppWindow& app) {
  NSWindow* window = dynamic_cast<CocoaToplevel&>(surface).window();
  [window displayIfNeeded];
  NSSize sizes[std::size(types)];
  for (size_t i = 0; i < std::size(types); ++i) {
    NSButton* button = [window standardWindowButton:types[i]];
    if (!button || !button.hidden || button.window != window) {
      return 3;
    }
    sizes[i] = button.frame.size;
  }
  for (float scale : {1.0F, 1.25F, 1.5F, 1.0F}) {
    for (CGFloat width : {960.0, 760.0, 480.0}) {
      [window setContentSize:NSMakeSize(width, 600)];
      const float height = prepareHeader(app, scale);
      [window displayIfNeeded];
      if (height <= 0 || !checkButtons(window, height, sizes)) {
        return 4;
      }
    }
  }
  if (!changeFullscreen(display, surface, window, true) || prepareHeader(app, 1.0F) != 0) {
    return 5;
  }
  for (auto type : types) {
    NSButton* button = [window standardWindowButton:type];
    if (button && !button.hidden) {
      return 6;
    }
  }
  if (!changeFullscreen(display, surface, window, false) || !checkButtons(window, prepareHeader(app, 1.0F), sizes)) {
    return 7;
  }
  return 0;
}

int main(int argc, char** argv) {
  @autoreleasepool {
    return argc == 2 ? runHeaderTest(argv[1]) : 1;
  }
}
