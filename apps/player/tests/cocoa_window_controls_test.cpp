#include "cocoa_window_controls_test.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/command_table.h"
#include "app/state_store.h"
#include "core/deferred_call.h"

#include <cstdio>

float prepareHeader(AppWindow& app, float scale) {
  if (scale != app.uiScale()) {
    app.setUiScale(scale);
    app.requestRebuild();
  }
  app.prepareFirstFrame();
  const float expected = app.fullscreen() ? 0.0F : app.headerHeight();
  const float y = app.contentRect().y;
  std::fprintf(stderr, "scene scale=%.2f fullscreen=%d contentY=%.2f expected=%.2f\n",
               app.uiScale(), app.fullscreen(), y, expected);
  if (y != expected) {
    std::fputs("FAIL: content does not start under the shared header\n", stderr);
    return -1.0F;
  }
  return expected;
}

int runHeaderTest(const char* statePath) {
  AppLoop loop;
  if (!loop.initialize(false)) {
    return 1;
  }
  StateStore state{statePath};
  CommandTable commands;
  AppWindow app(loop, commands, state, {.appId = "dev.andromeda.HeaderTest", .title = "Header test",
                                        .navigation = true, .headerWhenFullscreen = false});
  if (!app.open()) {
    return 2;
  }
  if (const int failure = exerciseControls(loop.display(), *app.surface(), app)) {
    return failure;
  }
  int requests = 0, closed = 0;
  app.setCloseGuard([&] { return ++requests == 2; });
  app.setClosedCallback([&] { ++closed; });
  for (int attempt : {1, 2}) {
    clickClose(*app.surface());
    for (int pass = 0; pass < 2; ++pass) {
      for (auto& fn : DeferredCall::takePending()) {
        fn();
      }
    }
    if (requests != attempt || closed != attempt - 1 || app.isOpen() != (attempt == 1)) {
      std::fprintf(stderr, "FAIL: close attempt=%d requests=%d closed=%d open=%d\n",
                   attempt, requests, closed, app.isOpen());
      return 8;
    }
  }
  std::puts("Native window buttons: resize, scaling, fullscreen, close veto and accepted close passed");
  return 0;
}
