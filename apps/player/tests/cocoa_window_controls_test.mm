#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/command_table.h"
#include "app/state_store.h"
#include "cocoa/cocoa_internal.h"
#include "core/deferred_call.h"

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

  bool changeFullscreen(AppLoop& loop, AppWindow& app, NSWindow* window, bool enter) {
    NSNotificationName name = enter ? NSWindowDidEnterFullScreenNotification : NSWindowDidExitFullScreenNotification;
    __block bool done = false;
    NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
    id observer = [center addObserverForName:name object:window queue:nil usingBlock:^(NSNotification*) { done = true; }];
    app.surface()->setFullscreen(enter);
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:8];
    while (!done && deadline.timeIntervalSinceNow > 0) {
      loop.display().wait(nullptr, 0, 50);
    }
    [center removeObserver:observer];
    if (!done || app.fullscreen() != enter) {
      return false;
    }
    app.prepareFirstFrame();
    [window displayIfNeeded];
    return true;
  }
} // namespace

int main(int argc, char** argv) {
  @autoreleasepool {
    AppLoop loop;
    if (argc != 2 || !loop.initialize(false)) {
      return 1;
    }
    StateStore state{argv[1]};
    CommandTable commands;
    AppWindow app(loop, commands, state, {.appId = "dev.andromeda.HeaderTest", .title = "Header test",
                                          .navigation = true, .headerWhenFullscreen = false});
    if (!app.open()) {
      return 2;
    }
    NSWindow* window = dynamic_cast<CocoaToplevel&>(*app.surface()).window();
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
      app.setUiScale(scale);
      app.requestRebuild();
      for (CGFloat width : {960.0, 760.0, 480.0}) {
        [window setContentSize:NSMakeSize(width, 600)];
        app.prepareFirstFrame();
        [window displayIfNeeded];
        if (app.contentRect().y != app.headerHeight() || !checkButtons(window, app.headerHeight(), sizes)) {
          return 4;
        }
      }
    }
    if (!changeFullscreen(loop, app, window, true) || app.contentRect().y != 0) {
      return 5;
    }
    for (auto type : types) {
      NSButton* button = [window standardWindowButton:type];
      if (button && !button.hidden) {
        return 6;
      }
    }
    if (!changeFullscreen(loop, app, window, false) || !checkButtons(window, app.headerHeight(), sizes)) {
      return 7;
    }
    int requests = 0, closed = 0;
    app.setCloseGuard([&] { return ++requests == 2; });
    app.setClosedCallback([&] { ++closed; });
    for (int attempt : {1, 2}) {
      [[window standardWindowButton:NSWindowCloseButton] performClick:nil];
      for (int pass = 0; pass < 2; ++pass) {
        for (auto& fn : DeferredCall::takePending()) {
          fn();
        }
      }
      if (requests != attempt || closed != attempt - 1 || app.isOpen() != (attempt == 1)) {
        return 8;
      }
    }
    std::puts("Native window buttons: resize, scaling, fullscreen, close veto and accepted close passed");
    return 0;
  }
}
