#include "canvas_view.h"
#include "earlier.h"
#include "look.h"
#include "shot.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace markup_app;
using markup::AnnotationPoint;
using markup::AnnotationRect;

namespace {
  int failed = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      ++failed;
      std::fprintf(stderr, "FAIL: %s\n", what);
    }
  }
  bool near(double a, double b) { return std::abs(a - b) < 1e-6; }
  bool same(const AnnotationRect& a, const AnnotationRect& b) {
    return near(a.x, b.x) && near(a.y, b.y) && near(a.width, b.width) && near(a.height, b.height);
  }

  void views() {
    const AnnotationRect part{.x = 10, .y = 20, .width = 400, .height = 200};
    const CanvasView view = placeResult({.width = 1000, .height = 600}, part, 2.0, frameFor(kFirstLook, 2.0), 1.0);
    check(view.frame.x >= 0 && view.frame.x + view.frame.width <= 1000.5, "the result fits across");
    check(view.frame.y >= 0 && view.frame.y + view.frame.height <= 600.5, "the result fits down");
    check(view.scale <= 1.0, "a picture is never larger than it is");
    const AnnotationPoint corner = view.toCanvas(AnnotationPoint{.x = 10, .y = 20});
    check(near(corner.x, view.picture.x) && near(corner.y, view.picture.y), "the part begins where the picture does");
    const AnnotationPoint back = view.toMarks(
        view.toCanvas(AnnotationPoint{.x = 123, .y = 77}).x, view.toCanvas(AnnotationPoint{.x = 123, .y = 77}).y
    );
    check(near(back.x, 123) && near(back.y, 77), "a point comes back");

    const CanvasView small = placeResult({.width = 1000, .height = 600}, {.width = 50, .height = 40}, 1.0, {}, 1.0);
    check(near(small.scale, 1.0) && near(small.frame.width, 50), "a small picture stays small");
    check(small.frame.x == std::round(small.frame.x), "on whole pixels");
  }

  void crops() {
    const AnnotationRect bounds{.width = 100, .height = 80};
    const AnnotationRect crop{.x = 20, .y = 20, .width = 40, .height = 30};
    check(
        same(moveCropHandle(crop, 0, {.x = 10, .y = 5}, bounds, 12), {.x = 10, .y = 5, .width = 50, .height = 45}),
        "a corner moves two sides"
    );
    check(
        same(moveCropHandle(crop, 3, {.x = 500, .y = 0}, bounds, 12), {.x = 20, .y = 20, .width = 80, .height = 30}),
        "a side stops at the picture's end"
    );
    check(
        same(moveCropHandle(crop, 7, {.x = 90, .y = 0}, bounds, 12), {.x = 48, .y = 20, .width = 12, .height = 30}),
        "a side does not pass the other"
    );
    check(same(moveCrop(crop, 1000, -1000, bounds), {.x = 60, .y = 0, .width = 40, .height = 30}), "it stays inside");
    check(!cropBetween({.x = 1, .y = 1}, {.x = 5, .y = 60}, bounds, 12).has_value(), "too narrow is no crop");
    check(
        same(
            *cropBetween({.x = 90, .y = 70}, {.x = -20, .y = 10}, bounds, 12),
            {.x = 0, .y = 10, .width = 90, .height = 60}
        ),
        "in any direction, and cut at the picture"
    );
    std::srand(1);
    for (int i = 0; i < 20000; ++i) {
      const auto any = [](int most) { return static_cast<double>(std::rand() % most); };
      const auto start = cropBetween({.x = any(100), .y = any(80)}, {.x = any(100), .y = any(80)}, bounds, 12);
      if (!start.has_value()) {
        continue;
      }
      const AnnotationRect moved = moveCropHandle(
          *start, static_cast<std::size_t>(std::rand() % 8), {.x = any(300) - 100, .y = any(300) - 100}, bounds, 12
      );
      if (moved.x < 0
          || moved.y < 0
          || moved.x + moved.width > 100.000001
          || moved.y + moved.height > 80.000001
          || moved.width < 11.999
          || moved.height < 11.999) {
        check(false, "a crop left the picture or got too small");
        return;
      }
    }
  }

  void looks() {
    check(
        frameFor(Look{}, 3.0) == markup::AnnotationFrame{.background = markup::NoBackground{}},
        "nothing changes nothing"
    );
    check(
        near(frameFor(kFirstLook, 2.0).space, 2.0 * frameFor(kFirstLook, 1.0).space), "the look grows with the picture"
    );
    check(near(unitFor(800, 400), 1.0) && near(unitFor(3840, 2160), 4.0), "marks cover the same part of a 4K picture");
  }

  void earlier() {
    setenv("TZ", "UTC", 1);
    tzset();
    constexpr std::time_t noon = 1'766'664'000; // Thursday, 25 December 2025, 12:00
    check(whenTaken(noon - 5, noon) == When::Now, "seconds ago");
    check(whenTaken(noon + 5, noon) == When::Now, "a clock that is a little ahead");
    check(whenTaken(noon - 12 * 3600, noon) == When::Today, "since midnight");
    check(whenTaken(noon - 12 * 3600 - 1, noon) == When::Yesterday, "before midnight");
    check(whenTaken(noon - 6 * 86400, noon) == When::ThisWeek, "six days ago");
    check(whenTaken(noon - 7 * 86400, noon) == When::Before, "the same weekday says too little");

    char folder[] = "/tmp/markup-earlier-XXXXXX";
    const std::filesystem::path dir = mkdtemp(folder);
    const auto now = std::filesystem::file_time_type::clock::now();
    for (int i = 0; i < 5; ++i) {
      const auto path = dir / (std::to_string(i) + (i % 2 == 0 ? ".png" : ".JPG"));
      std::ofstream(path) << "x";
      std::filesystem::last_write_time(path, now - std::chrono::hours(i));
    }
    std::ofstream(dir / "notes.txt") << "x";
    std::filesystem::create_directory(dir / "folder.png");
    const auto found = earlierPictures(dir, 3);
    check(
        found.size() == 3 && found[0].path.filename() == "0.png" && found[2].path.filename() == "2.png", "newest first"
    );
    check(earlierPictures(dir, 99).size() == 5, "only pictures");
    check(earlierPictures(dir / "none", 3).empty(), "a folder that is not there");
    std::filesystem::remove_all(dir);
  }

  // Done hands back one picture: which others would be lost with the window?
  void leaving() {
    Shots shots;
    Shot* fresh = shots.emplace(std::filesystem::path{}, std::make_unique<Shot>()).first->second.get();
    Shot* earlier = shots.emplace("/earlier.png", std::make_unique<Shot>()).first->second.get();
    check(lostBeside(shots, fresh, false) == Lost::Nothing, "an earlier picture without marks is still on disk");
    check(lostBeside(shots, earlier, false) == Lost::Picture, "the new screenshot is nowhere else");
    check(lostBeside(shots, earlier, true) == Lost::Nothing, "a picture that was opened from disk is there");
    fresh->document.push({.tool = markup::AnnotationTool::Blur, .points = {{.x = 0, .y = 0}, {.x = 9, .y = 9}}});
    check(lostBeside(shots, fresh, false) == Lost::Nothing, "its own marks go with it");
    check(lostBeside(shots, earlier, true) == Lost::Marks, "marks on the picture beside it");
    earlier->look = kFirstLook;
    check(lostBeside(shots, fresh, false) == Lost::Marks, "a background beside it");
  }
} // namespace

int main() {
  leaving();
  views();
  crops();
  looks();
  earlier();
  if (failed == 0) {
    std::puts("markup view: all passed");
  }
  return failed == 0 ? 0 : 1;
}
