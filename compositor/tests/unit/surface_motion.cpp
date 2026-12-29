#include "surface/surface_motion.h"

#include "check.h"

using andromeda::SurfaceMotion;
using Kind = SurfaceMotion::Event::Kind;

ANDROMEDA_TEST(retargetKeepsVelocityAndReportsEachSerial) {
  SurfaceMotion motion;
  motion.animate(1, SurfaceMotion::Property::Translate, SurfaceMotion::Curve::SpringStandard, {100.0, 0.0, 0.0, 0.0});
  uint32_t now = 1000;
  motion.tick(now);
  for (int i = 0; i < 3; ++i) {
    motion.tick(now += 16);
  }
  const double before = motion.value(SurfaceMotion::Property::Translate)[0];
  CHECK(before > 0.0 && before < 100.0);

  // Retarget behind the current position: a spring that kept its velocity still moves forward on the next frame.
  motion.animate(2, SurfaceMotion::Property::Translate, SurfaceMotion::Curve::SpringStandard, {0.0, 0.0, 0.0, 0.0});
  motion.tick(now += 16);
  motion.tick(now += 16);
  CHECK(motion.value(SurfaceMotion::Property::Translate)[0] > before);

  for (int i = 0; i < 300 && motion.animating(); ++i) {
    motion.tick(now += 16);
  }
  CHECK(!motion.animating());
  CHECK(motion.value(SurfaceMotion::Property::Translate)[0] == 0.0);

  const auto events = motion.takeEvents();
  CHECK(events.size() == 4);
  CHECK(events[0].kind == Kind::Started && events[0].serial == 1);
  CHECK(events[1].kind == Kind::Done && events[1].serial == 1);
  CHECK(events[1].reason == SurfaceMotion::Reason::Retargeted);
  CHECK(events[2].kind == Kind::Started && events[2].serial == 2);
  CHECK(events[3].kind == Kind::Done && events[3].serial == 2);
  CHECK(events[3].reason == SurfaceMotion::Reason::Finished);
}

ANDROMEDA_TEST(aFadedSurfaceStopsNeedingFrames) {
  SurfaceMotion motion;
  motion.animate(1, SurfaceMotion::Property::Opacity, SurfaceMotion::Curve::SpringEffectsFast, {0.0, 0.0, 0.0, 0.0});
  uint32_t now = 1000;
  int unseen = 0;
  for (int i = 0; i < 300 && motion.settling(); ++i) {
    motion.tick(now += 16);
    unseen += motion.settling() && motion.value(SurfaceMotion::Property::Opacity)[0] < 0.5 / 255.0 ? 1 : 0;
  }
  CHECK(!motion.settling());
  CHECK(motion.value(SurfaceMotion::Property::Opacity)[0] == 0.0);
  CHECK(unseen <= 1);
}

ANDROMEDA_TEST(contentCoversTheClipFromTheFacingEdge) {
  using Edge = andromeda::ContentCover::Edge;
  const andromeda::ContentCover top{.edge = Edge::Top, .rect = {100.0, 50.0, 400.0, 600.0}};
  const auto shown = [&](const andromeda::ContentCover& cover, const SurfaceMotion::Value& clip) {
    const auto t = andromeda::contentCoverTransform(clip, cover);
    return SurfaceMotion::Value{
        t.scale * cover.rect[0] + t.x, t.scale * cover.rect[1] + t.y, t.scale * cover.rect[2], t.scale * cover.rect[3]
    };
  };

  // Start: a wide low pill takes the width factor, not the height factor, centred under the pill.
  CHECK((shown(top, {500.0, 20.0, 200.0, 30.0}) == SurfaceMotion::Value{500.0, 20.0, 200.0, 300.0}));
  // Middle: the larger of 300 / 400 and 300 / 600.
  CHECK((shown(top, {200.0, 40.0, 300.0, 300.0}) == SurfaceMotion::Value{200.0, 40.0, 300.0, 450.0}));
  // Rest: the identity, also for a clip within half a pixel of the sheet.
  const auto rest = andromeda::contentCoverTransform(top.rect, top);
  CHECK(rest.scale == 1.0 && rest.x == 0.0 && rest.y == 0.0);
  CHECK(andromeda::contentCoverTransform({100.0, 50.0, 399.8, 599.8}, top).scale == 1.0);
  // Overshoot: never above its own size.
  CHECK(andromeda::contentCoverTransform({90.0, 50.0, 420.0, 630.0}, top).scale == 1.0);
  // The floor.
  CHECK(andromeda::contentCoverTransform({300.0, 20.0, 10.0, 10.0}, top).scale == 0.2);
  // A side bar pins the middle of the left edge.
  const andromeda::ContentCover left{.edge = Edge::Left, .rect = {100.0, 50.0, 400.0, 600.0}};
  CHECK((shown(left, {40.0, 300.0, 50.0, 300.0}) == SurfaceMotion::Value{40.0, 300.0, 200.0, 300.0}));
  // Off, and no clip: nothing moves.
  CHECK(andromeda::contentCoverTransform({0.0, 0.0, 10.0, 10.0}, {}).scale == 1.0);
  CHECK(andromeda::contentCoverTransform({}, top).scale == 1.0);
}

int main() { return RUN_TESTS(); }
