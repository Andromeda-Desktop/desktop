// What moves in the dock's pill in the panel: the icon under the pointer grows and its neighbours a little less, they move
// apart for it, the lens keeps round its icon and the pill's ends go out a little, all without a step as the pointer
// moves; the lens travels to the next app and turns around without a jump; an app that opens or goes makes
// the places glide and the pill grow or shrink with them; marks change their shape. With reduced motion everything is
// at its end at once.
#include "dock/dock_geometry.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "shell/bar/widgets/dock_pill_motion.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/box.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

  constexpr float kPlace = 32.0F;
  constexpr float kPad = 5.0F;
  constexpr float kZoom = 1.45F;
  constexpr float kLensInset = 1.0F;
  constexpr float kIcon = 22.0F;
  constexpr float kRoom = 4.0F;
  constexpr std::chrono::microseconds kFrame{16667};

  bool near(float a, float b, float by = 0.01F) { return std::abs(a - b) <= by; }

  struct Pill {
    AnimationManager animations;
    Node node;
    DockPillMotion motion;
    std::map<std::string, Node*> tiles;
    std::map<std::string, Node*> icons;
    std::map<std::string, Box*> marks;
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    int resized = 0;

    Pill() {
      node.setAnimationManager(&animations);
      motion.attach(node, &animations, [this] { ++resized; }, [] {});
    }

    // As the widget does after a rebuild: every tile is a new one, and one whose app is gone is handed over.
    void show(const std::vector<std::string>& apps) {
      auto before = std::exchange(tiles, {});
      icons.clear();
      marks.clear();
      std::vector<DockPillMotion::Place> places;
      float x = kPad;
      for (const std::string& app : apps) {
        auto tile = std::make_unique<Node>();
        tile->setSize(kPlace, kPlace);
        tile->setPosition(x, 0.0F);
        auto icon = std::make_unique<Node>();
        icon->setSize(kIcon, kIcon);
        icons[app] = tile->addChild(std::move(icon));
        marks[app] = static_cast<Box*>(tile->addChild(std::make_unique<Box>()));
        tiles[app] = node.addChild(std::move(tile));
        places.push_back({.name = app, .tile = tiles[app], .icon = icons[app], .mark = marks[app], .x = x});
        x += kPlace;
      }
      for (const auto& [app, tile] : before) {
        const float at = tile->x() + tile->translationX();
        auto old = node.removeChild(tile);
        if (!tiles.contains(app)) {
          motion.takeLeaving(std::move(old), at, 0.0F);
        }
      }
      motion.setPlaces(
          std::move(places), x + kPad,
          {.place = kPlace, .icon = kIcon, .lensInset = kLensInset, .lensY = 2.0F, .lensHeight = 28.0F, .lensRadius = 12.0F, .markCentre = 29.0F,
           .zoom = kZoom, .swellRoom = kRoom},
          false
      );
    }

    void frame() {
      now += kFrame;
      animations.tickAt(now);
    }
    void settle() {
      for (int i = 0; i < 600 && animations.hasActive(); ++i) {
        frame();
      }
      TEST_CHECK(!animations.hasActive());
    }
    // The middle of the icon and its two sides, as drawn.
    [[nodiscard]] float centre(const std::string& app) { return drawnX(app) + kPlace * 0.5F; }
    [[nodiscard]] float left(const std::string& app) { return centre(app) - kIcon * icons.at(app)->scale() * 0.5F; }
    [[nodiscard]] float right(const std::string& app) { return centre(app) + kIcon * icons.at(app)->scale() * 0.5F; }
    [[nodiscard]] float drawnX(const std::string& app) { return tiles.at(app)->x() + tiles.at(app)->translationX(); }
  };

  float placeOf(int index) { return kPad + kPlace * static_cast<float>(index); }

  void checkCurve() {
    // The dock's own curve: full under the pointer, less beside it, nothing from one and a half places on.
    using shell::dock::hoverZoomScale;
    TEST_CHECK(near(hoverZoomScale(100.0F, 100.0F, kPlace, 1.45F), 1.45F));
    float previous = 2.0F;
    for (float away = 0.0F; away < kPlace * 1.5F; away += 1.0F) {
      const float scale = hoverZoomScale(100.0F + away, 100.0F, kPlace, 1.45F);
      TEST_CHECK(scale < previous && scale >= 1.0F);
      TEST_CHECK(near(scale, hoverZoomScale(100.0F - away, 100.0F, kPlace, 1.45F)));
      previous = scale;
    }
    TEST_CHECK(hoverZoomScale(100.0F, 100.0F + kPlace * 1.5F, kPlace, 1.45F) == 1.0F);
    TEST_CHECK(hoverZoomScale(100.0F, 100.0F, kPlace, 1.0F) == 1.0F);
  }

  void checkHover() {
    Pill pill;
    pill.show({"a", "b", "c", "d", "e"});
    TEST_CHECK(!pill.animations.hasActive()); // the first ones are simply there
    const float width = pill.motion.width();
    const float overC = placeOf(2) + kPlace * 0.5F;
    pill.motion.pointAt(overC);
    TEST_CHECK(near(pill.icons["c"]->scale(), 1.0F)); // it rises, it does not jump
    float last = 1.0F;
    for (int i = 0; i < 6; ++i) {
      pill.frame();
      TEST_CHECK(pill.icons["c"]->scale() > last || near(last, kZoom, 0.02F));
      last = pill.icons["c"]->scale();
    }
    pill.settle();
    TEST_CHECK(near(pill.icons["c"]->scale(), kZoom));
    TEST_CHECK(pill.icons["b"]->scale() > 1.02F && pill.icons["b"]->scale() < kZoom);
    TEST_CHECK(near(pill.icons["b"]->scale(), pill.icons["d"]->scale()));
    TEST_CHECK(near(pill.icons["a"]->scale(), 1.0F));
    // The wave follows the pointer at once.
    pill.motion.pointAt(placeOf(3) + kPlace * 0.5F);
    TEST_CHECK(near(pill.icons["d"]->scale(), kZoom));
    // The icon under the pointer stays where it is, the others move out of its way, and the gaps stay even.
    TEST_CHECK(near(pill.drawnX("d"), placeOf(3)));
    TEST_CHECK(pill.drawnX("c") < placeOf(2) - 1.0F && pill.drawnX("e") > placeOf(4) + 1.0F);
    for (const auto& [one, next] : {std::pair{"a", "b"}, {"b", "c"}, {"c", "d"}, {"d", "e"}}) {
      TEST_CHECK(near(pill.left(next) - pill.right(one), kPlace - kIcon));
    }
    // The pointer is always on an app between two of them: their places meet.
    const auto end = [&](const char* app) { return pill.drawnX(app) + kPlace + pill.tiles[app]->hitTestOutset().right; };
    const auto start = [&](const char* app) { return pill.drawnX(app) - pill.tiles[app]->hitTestOutset().left; };
    TEST_CHECK(near(end("b"), start("c")) && near(end("c"), start("d")) && near(end("d"), start("e")));
    // What the pill takes up among the others stays; only its look goes out, no further than it has room.
    TEST_CHECK(pill.motion.width() == width);
    const DockPillMotion::Swell swell = pill.motion.swell();
    TEST_CHECK(swell.start > 1.0F && swell.start <= kRoom + 0.01F && swell.end > 1.0F && swell.end <= kRoom + 0.01F);

    // An icon built anew under a resting pointer goes on as large as the old one was.
    pill.show({"a", "b", "c", "d", "e"});
    TEST_CHECK(near(pill.icons["d"]->scale(), kZoom));

    pill.motion.pointerLeft();
    pill.settle();
    for (int i = 0; const char* app : {"a", "b", "c", "d", "e"}) {
      TEST_CHECK(near(pill.icons[app]->scale(), 1.0F) && near(pill.drawnX(app), placeOf(i++)));
    }
    TEST_CHECK(pill.motion.swell() == DockPillMotion::Swell{});

    pill.motion.press("b", true);
    pill.settle();
    TEST_CHECK(pill.tiles["b"]->scale() < 1.0F && near(pill.tiles["a"]->scale(), 1.0F));
    pill.motion.press("b", false);
    pill.settle();
    TEST_CHECK(near(pill.tiles["b"]->scale(), 1.0F));
  }

  // The pointer goes over all icons in steps of a quarter pixel: nothing that is drawn jumps, and nothing goes back and
  // forth from one step to the next.
  void checkCrossing() {
    Pill pill;
    const std::vector<std::string> apps{"a", "b", "c", "d", "e"};
    pill.show(apps);
    pill.motion.setActive("c");
    pill.motion.pointAt(0.0F);
    pill.settle();
    const auto look = [&] {
      std::vector<float> at{pill.motion.lensStart(), pill.motion.lensEnd(), pill.motion.swell().start, pill.motion.swell().end};
      for (const std::string& app : apps) {
        at.push_back(pill.left(app));
        at.push_back(pill.right(app));
      }
      return at;
    };
    constexpr float kStep = 0.25F;
    std::vector<float> before = look();
    std::vector<float> speed(before.size(), 0.0F);
    for (float x = kStep; x < pill.motion.width(); x += kStep) {
      pill.motion.pointAt(x);
      TEST_CHECK(!pill.animations.hasActive()); // it is where the pointer puts it, at once
      const std::vector<float> now = look();
      for (std::size_t i = 0; i < now.size(); ++i) {
        const float moved = now[i] - before[i];
        TEST_CHECK(std::abs(moved) < kStep);
        // At most a kink where an icon comes into the pointer's reach, never a step.
        TEST_CHECK(x == kStep || std::abs(moved - speed[i]) < 0.03F);
        speed[i] = moved;
      }
      // The lens stands round its icon by the same share of it, whatever its size.
      const float inset = ((kPlace - kIcon) * 0.5F - kLensInset) * pill.icons["c"]->scale();
      TEST_CHECK(near(pill.motion.lensStart(), pill.left("c") - inset) && near(pill.motion.lensEnd(), pill.right("c") + inset));
      before = now;
    }
  }

  void checkLens() {
    Pill pill;
    pill.show({"a", "b", "c", "d", "e"});
    pill.motion.setActive("a");
    TEST_CHECK(!pill.animations.hasActive()); // the lens of a new pill does not fade in
    TEST_CHECK(near(pill.motion.lensStart(), placeOf(0) + kLensInset));

    // To the fifth app and, halfway there, back to the second: no frame jumps.
    pill.motion.setActive("e");
    float previous = pill.motion.lensStart();
    TEST_CHECK(near(previous, placeOf(0) + kLensInset));
    int between = 0;
    while (pill.motion.lensStart() < placeOf(2)) {
      pill.frame();
      TEST_CHECK(pill.motion.lensStart() >= previous - 0.01F);
      TEST_CHECK(pill.motion.lensStart() - previous < kPlace * 1.5F);
      previous = pill.motion.lensStart();
      TEST_CHECK(++between < 100);
    }
    TEST_CHECK(between > 2);
    pill.motion.setActive("b");
    TEST_CHECK(near(pill.motion.lensStart(), previous));
    pill.settle();
    TEST_CHECK(near(pill.motion.lensStart(), placeOf(1) + kLensInset, 0.5F));

    // The app closes and the next one takes over: the lens is on its way while the places close up.
    pill.show({"a", "c", "d", "e"});
    pill.motion.setActive("c");
    pill.settle();
    TEST_CHECK(near(pill.motion.lensStart(), placeOf(1) + kLensInset, 0.5F));
    // An app before the one in use goes: the lens stays with its app all the way.
    pill.show({"c", "d", "e"});
    for (int i = 0; i < 40; ++i) {
      TEST_CHECK(near(pill.motion.lensStart(), pill.drawnX("c") + kLensInset, 1.0F));
      pill.frame();
    }
    pill.settle();
    TEST_CHECK(near(pill.motion.lensStart(), placeOf(0) + kLensInset, 0.5F));
  }

  void checkPlaces() {
    Pill pill;
    pill.show({"a", "b", "c"});
    const float narrow = pill.motion.width();
    pill.show({"a", "new", "b", "c"});
    // Nothing has moved yet: the next app still stands where it was, and the new one has yet to grow.
    TEST_CHECK(near(pill.drawnX("b"), placeOf(1)));
    TEST_CHECK(near(pill.tiles["new"]->scale(), 0.0F));
    TEST_CHECK(near(pill.motion.width(), narrow));
    float previous = pill.drawnX("b");
    for (int i = 0; i < 5; ++i) {
      pill.frame();
      TEST_CHECK(pill.drawnX("b") > previous);
      TEST_CHECK(near(pill.drawnX("c") - pill.drawnX("b"), kPlace, 0.1F));
      previous = pill.drawnX("b");
    }
    TEST_CHECK(pill.motion.resizing() && pill.resized > 0);
    pill.settle();
    TEST_CHECK(near(pill.drawnX("b"), placeOf(2)) && near(pill.tiles["new"]->scale(), 1.0F));
    TEST_CHECK(near(pill.motion.width(), narrow + kPlace) && !pill.motion.resizing());

    const std::size_t nodes = pill.node.children().size();
    pill.show({"a", "b", "c"});
    TEST_CHECK(pill.node.children().size() == nodes); // the one that goes is still there to fade
    TEST_CHECK(near(pill.drawnX("b"), placeOf(2)));
    pill.settle();
    TEST_CHECK(pill.node.children().size() == nodes - 1);
    TEST_CHECK(near(pill.motion.width(), narrow) && near(pill.drawnX("b"), placeOf(1)));
  }

  void checkMarks() {
    Pill pill;
    pill.show({"a"});
    const DockPillMotion::Mark bar{8.0F, 2.0F, 1.0F};
    const DockPillMotion::Mark dot{3.0F, 3.0F, 1.0F};
    pill.motion.setMark("a", bar);
    TEST_CHECK(pill.marks["a"]->visible() && near(pill.marks["a"]->width(), 8.0F));
    pill.motion.setMark("a", dot);
    bool between = false;
    for (int i = 0; i < 30; ++i) {
      pill.frame();
      const float width = pill.marks["a"]->width();
      between = between || (width < 7.5F && width > 3.5F);
      TEST_CHECK(near(pill.marks["a"]->x() + width * 0.5F, kPlace * 0.5F));
    }
    TEST_CHECK(between);
    pill.motion.setMark("a", {});
    pill.settle();
    TEST_CHECK(!pill.marks["a"]->visible());
  }

  void checkReduced() {
    MotionService::instance().setReduced(true);
    Pill pill;
    pill.show({"a", "b", "c"});
    pill.motion.setActive("a");
    pill.motion.pointAt(placeOf(1) + kPlace * 0.5F);
    pill.motion.setActive("c");
    TEST_CHECK(near(pill.motion.lensStart(), placeOf(2) + kLensInset));
    pill.show({"a", "new", "b", "c"});
    TEST_CHECK(near(pill.drawnX("c"), placeOf(3)));
    pill.settle();
    TEST_CHECK(near(pill.icons["b"]->scale(), 1.0F));
    TEST_CHECK(near(pill.motion.width(), kPlace * 4.0F + kPad * 2.0F));
    MotionService::instance().setReduced(false);
  }

} // namespace

TEST_MAIN(dock_pill_motion) {
  MotionService::instance().setEnabled(true);
  checkCurve();
  checkHover();
  checkCrossing();
  checkLens();
  checkPlaces();
  checkMarks();
  checkReduced();
  return 0;
}
