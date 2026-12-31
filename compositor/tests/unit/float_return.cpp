#include "view/float_return.h"

#include "check.h"

using andromeda::ClientSizedRestore;
using andromeda::FloatReturn;

namespace {
  constexpr wlr_box kFloat{100, 50, 400, 300};
  constexpr wlr_box kMaximized{0, 0, 1000, 800};

  bool same(const wlr_box* a, const wlr_box& b) {
    return a != nullptr && a->x == b.x && a->y == b.y && a->width == b.width && a->height == b.height;
  }
} // namespace

ANDROMEDA_TEST(maximizeUnderFullscreenKeepsTheFloatBehindTheMaximizedBox) {
  FloatReturn back;
  back.setFullscreen(kFloat);
  back.maximizeUnderFullscreen(kMaximized);
  CHECK(same(&*back.fullscreen(), kMaximized));
  CHECK(same(back.maximizeBox(), kFloat));
  CHECK(back.maximizedAt(kMaximized));
  back.unmaximizeUnderFullscreen();
  CHECK(same(&*back.fullscreen(), kFloat));
  CHECK(!back.maximize());
}

ANDROMEDA_TEST(aClientSizedReturnHasNoBoxForFullscreen) {
  FloatReturn back;
  back.setMaximize(ClientSizedRestore{});
  back.unmaximizeUnderFullscreen();
  CHECK(!back.fullscreen());
}

ANDROMEDA_TEST(remapKeepsTheFractionAndStaysInsideTheArea) {
  FloatReturn back;
  back.setMaximize(kFloat);
  back.setFullscreen(wlr_box{900, 700, 400, 300});
  back.remap({0, 0, 1000, 1000}, {1000, 0, 500, 500});
  CHECK(same(back.maximizeBox(), {1050, 25, 400, 300}));
  CHECK(same(&*back.fullscreen(), {1100, 200, 400, 300}));
  back.remap({}, {0, 0, 1000, 1000});
  CHECK(same(back.maximizeBox(), {1050, 25, 400, 300}));
}

int main() { return RUN_TESTS(); }
