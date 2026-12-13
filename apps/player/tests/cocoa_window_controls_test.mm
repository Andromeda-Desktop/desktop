#include "cocoa_window_controls_test.h"

#include "cocoa/cocoa_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>

namespace {
  constexpr NSWindowButton types[] = {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton};

  bool checkButtons(NSWindow* window, float height, const NSSize* sizes, const char* phase) {
    NSRect group = NSZeroRect;
    bool valid = true;
    for (size_t i = 0; i < std::size(types); ++i) {
      NSButton* button = [window standardWindowButton:types[i]];
      if (!button || !button.superview || button.window != window) {
        std::fprintf(stderr, "%s button[%zu] missing or detached\n", phase, i);
        valid = false;
        continue;
      }
      const NSRect rect = [window.contentView convertRect:button.bounds fromView:button];
      const NSRect bounds = [window.contentView convertRect:button.superview.bounds fromView:button.superview];
      const bool hidden = [button isHiddenOrHasHiddenAncestor];
      const bool resized = !NSEqualSizes(button.frame.size, sizes[i]);
      const bool contained = !NSIsEmptyRect(rect) && NSContainsRect(bounds, rect);
      const bool inHeader = NSMinY(rect) >= 0 && NSMaxY(rect) <= height;
      const CGFloat center = contained ? std::clamp(height * 0.5, NSMinY(bounds) + NSHeight(rect) * 0.5,
                                                   NSMaxY(bounds) - NSHeight(rect) * 0.5) : -1.0;
      std::fprintf(stderr, "%s button[%zu] rect=(%.2f %.2f %.2f %.2f) parent=(%.2f %.2f %.2f %.2f) "
                   "nativeSize=%.2fx%.2f hidden=%d hiddenTree=%d resized=%d contained=%d inHeader=%d "
                   "centerY=%.2f expected=%.2f\n", phase, i, NSMinX(rect), NSMinY(rect), NSWidth(rect),
                   NSHeight(rect), NSMinX(bounds), NSMinY(bounds), NSWidth(bounds), NSHeight(bounds),
                   sizes[i].width, sizes[i].height, button.hidden, hidden, resized, contained, inHeader,
                   NSMidY(rect), center);
      if (hidden || resized || !contained || !inHeader || std::abs(NSMidY(rect) - center) > 0.5) {
        valid = false;
      }
      group = NSUnionRect(group, rect);
    }
    const bool leading = NSMinX(group) >= 0 && NSMaxX(group) < NSMidX(window.contentView.bounds);
    std::fprintf(stderr, "%s width=%.1f header=%.1f buttons=%.1f..%.1f leading=%d valid=%d\n", phase,
                 NSWidth(window.contentView.bounds), height, NSMinX(group), NSMaxX(group), leading, valid);
    return valid && leading;
  }

  // Optional evidence, never a desktop capture. A denied or stalled capture must not block the assertions.
  void captureHeader(Display& display, Toplevel& surface, NSWindow* window) {
    NSString* path = NSProcessInfo.processInfo.environment[@"HEADER_WINDOW_PNG"];
    if (!path.length || window.windowNumber <= 0) {
      return;
    }
    surface.skipFirstFrameHold();
    surface.renderNow();
    [window displayIfNeeded];
    display.wait(nullptr, 0, 100);
    NSTask* task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/sbin/screencapture"];
    task.arguments = @[@"-x", @"-o", [NSString stringWithFormat:@"-l%ld", static_cast<long>(window.windowNumber)], path];
    if (![task launchAndReturnError:nullptr]) {
      std::fputs("Optional header capture unavailable\n", stderr);
      return;
    }
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:3];
    while (task.running && deadline.timeIntervalSinceNow > 0) {
      display.wait(nullptr, 0, 50);
    }
    if (task.running) {
      [task terminate];
      std::fputs("Optional header capture timed out\n", stderr);
    } else {
      std::fprintf(stderr, "Optional header capture status=%d\n", task.terminationStatus);
    }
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
    std::fprintf(stderr, "fullscreen requested=%d notified=%d state=%d\n", enter, done, surface.state().fullscreen);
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
      std::fprintf(stderr, "FAIL: initial button[%zu] attached=%d hidden=%d\n", i, button.window == window, button.hidden);
      return 3;
    }
    sizes[i] = button.frame.size;
  }
  bool geometryOK = true;
  for (float scale : {1.0F, 1.25F, 1.5F, 1.0F}) {
    for (CGFloat width : {960.0, 760.0, 480.0}) {
      [window setContentSize:NSMakeSize(width, 600)];
      const float height = prepareHeader(app, scale);
      (void)checkButtons(window, height, sizes, "before-display");
      [window displayIfNeeded];
      const bool buttonsOK = checkButtons(window, height, sizes, "after-display");
      if (height <= 0 || !buttonsOK) {
        std::fprintf(stderr, "FAIL: width=%.1f scale=%.2f height=%.1f buttonsOK=%d\n", width, scale, height, buttonsOK);
        geometryOK = false;
      }
    }
  }
  if (geometryOK) {
    captureHeader(display, surface, window);
  }
  if (!changeFullscreen(display, surface, window, true) || prepareHeader(app, 1.0F) != 0) {
    return 5;
  }
  for (auto type : types) {
    NSButton* button = [window standardWindowButton:type];
    if (button && !button.hidden) {
      std::fprintf(stderr, "FAIL: visible fullscreen button=%lu\n", static_cast<unsigned long>(type));
      return 6;
    }
  }
  if (!changeFullscreen(display, surface, window, false)) {
    return 7;
  }
  const float restoredHeight = prepareHeader(app, 1.0F);
  [window displayIfNeeded];
  if (!checkButtons(window, restoredHeight, sizes, "restored") || restoredHeight <= 0) {
    return 7;
  }
  return geometryOK ? 0 : 4;
}

int main(int argc, char** argv) {
  @autoreleasepool {
    return argc == 2 ? runHeaderTest(argv[1]) : 1;
  }
}
