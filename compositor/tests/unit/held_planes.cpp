#include "output/held_planes.h"

#include "check.h"

using andromeda::heldPicture;
using andromeda::HeldPlane;

namespace {

  constexpr int kWidth = 2240;
  constexpr int kHeight = 1400;

  HeldPlane plane(uint32_t fb, uint64_t zpos, wlr_box box, bool opaque) {
    return {
        .fb = fb,
        .zpos = zpos,
        .box = box,
        .src = {.x = 0, .y = 0, .width = static_cast<double>(box.width), .height = static_cast<double>(box.height)},
        .opaque = opaque,
    };
  }

  HeldPlane full(uint32_t fb, uint64_t zpos, bool opaque) {
    return plane(fb, zpos, {.x = 0, .y = 0, .width = kWidth, .height = kHeight}, opaque);
  }

  HeldPlane pointer(uint32_t fb) {
    HeldPlane cursor = plane(fb, 9, {.x = 800, .y = 600, .width = 64, .height = 64}, false);
    cursor.cursor = true;
    return cursor;
  }

  std::vector<uint32_t> picture(std::vector<HeldPlane> planes) {
    std::vector<uint32_t> fbs;
    for (const HeldPlane& held : heldPicture(std::move(planes), kWidth, kHeight)) {
      fbs.push_back(held.fb);
    }
    return fbs;
  }

} // namespace

ANDROMEDA_TEST(oneFullPlaneIsThePicture) {
  CHECK(picture({full(1, 0, true), pointer(2)}) == std::vector<uint32_t>{1});
  CHECK(picture({full(1, 0, false)}) == std::vector<uint32_t>{1});
}

ANDROMEDA_TEST(aWindowOverThePictureBelongsToIt) {
  // The login screen with a glass clock at the top: the picture holds the clock's strip and is black below it, where
  // the login window shows on a plane of its own.
  const wlr_box below{.x = 0, .y = 308, .width = kWidth, .height = kHeight - 308};
  CHECK(picture({full(1, 0, true), plane(2, 1, below, true), pointer(3)}) == (std::vector<uint32_t>{1, 2}));
  CHECK(picture({full(1, 0, true), plane(2, 1, below, false), pointer(3)}) == (std::vector<uint32_t>{1, 2}));
}

ANDROMEDA_TEST(aWindowUnderAClearPictureBelongsToIt) {
  CHECK(picture({full(2, 1, false), full(1, 0, true)}) == (std::vector<uint32_t>{1, 2}));
}

ANDROMEDA_TEST(whatAnOpaquePictureHidesIsLeftOut) {
  // libliftoff can show the frame on an overlay above a stale primary plane.
  CHECK(picture({full(1, 0, true), full(2, 1, true)}) == std::vector<uint32_t>{2});
  const wlr_box corner{.x = 10, .y = 10, .width = 300, .height = 200};
  CHECK(
      picture({plane(1, 0, corner, true), full(2, 1, true), plane(3, 2, corner, true)})
      == (std::vector<uint32_t>{2, 3})
  );
}

ANDROMEDA_TEST(planesOfOneZposKeepTheirOrder) {
  CHECK(picture({full(1, 0, false), full(2, 0, false)}) == (std::vector<uint32_t>{1, 2}));
}

ANDROMEDA_TEST(aPlaneOutsideTheScreenIsLeftOut) {
  CHECK(
      picture({full(1, 0, true), plane(2, 1, {.x = kWidth, .y = 0, .width = 64, .height = 64}, true)})
      == std::vector<uint32_t>{1}
  );
  CHECK(picture({full(1, 0, true), plane(2, 1, {}, true)}) == std::vector<uint32_t>{1});
}

ANDROMEDA_TEST(withoutAPlaneOverTheWholeScreenThereIsNoPicture) {
  CHECK(picture({}).empty());
  CHECK(picture({pointer(1)}).empty());
  CHECK(picture({plane(1, 0, {.x = 0, .y = 0, .width = 1920, .height = 1080}, true)}).empty());
}

int main() { return RUN_TESTS(); }
