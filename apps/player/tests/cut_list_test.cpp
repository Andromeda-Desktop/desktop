#include "cut_list.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }
  bool near(double a, double b, double by = 0.001) { return std::abs(a - b) < by; }

  const video_cut::Facts kMinute{.length = 60.0, .width = 1280, .height = 720};

  void editing() {
    CutList list("/a.mp4", kMinute);
    check(!list.changed() && !list.canUndo() && !list.canRemove(), "a new list is the whole file");
    check(!list.split({.piece = 0, .time = 0.05}) && !list.split({.piece = 0, .time = 60.0}), "no split at the very ends");
    check(list.split({.piece = 0, .time = 20.0}), "split");
    check(list.pieces().size() == 2 && list.picked() == 1 && list.pieces()[0].to == 20.0 && list.pieces()[1].from == 20.0, "two halves");
    check(list.pieces()[0].id != list.pieces()[1].id, "the second half is a new piece");
    check(!list.changed() && list.parts().size() == 1, "a split alone changes nothing in the video");
    check(list.split({.piece = 1, .time = 30.0}) && list.remove(1), "remove the middle");
    check(near(list.length(), 50.0) && list.changed() && list.parts().size() == 2, "the middle is gone");
    // The picture at the join is the second piece's.
    check(list.at(20.0).piece == 1 && near(list.at(20.0).time, 30.0), "time to place at a join");
    check(list.at(19.9).piece == 0 && near(list.at(99.0).time, 60.0), "time to place");
    check(near(list.timeOf({.piece = 1, .time = 40.0}), 30.0), "place to time");
    list.pick(0);
    list.add("/b.mp4", {.length = 5.0, .width = 640, .height = 360});
    check(list.pieces()[1].file == "/b.mp4" && list.picked() == 1 && near(list.length(), 55.0), "a clip goes behind the picked piece");
    check(list.move(1, 1) && list.pieces()[2].file == "/b.mp4" && list.picked() == 2, "move");
    check(!list.move(2, 1), "no move past the end");
    for (int i = 0; i < 5; ++i) {
      check(list.undo(), "undo");
    }
    check(!list.undo() && !list.changed() && list.pieces().size() == 1, "all taken back");
    for (int i = 0; i < 5; ++i) {
      check(list.redo(), "redo");
    }
    check(!list.redo() && list.pieces().size() == 3 && list.pieces()[2].file == "/b.mp4", "all done again");
  }

  void trimming() {
    CutList list("/a.mp4", kMinute);
    list.hold();
    for (const double time : {1.0, 5.0, 12.0}) {
      list.trim(0, CutList::End::From, time);
    }
    check(list.pieces()[0].from == 12.0, "trimmed at the beginning");
    list.hold();
    list.trim(0, CutList::End::To, 1.0);
    check(near(list.length(), CutList::kShortest), "an end stops before the other one");
    list.trim(0, CutList::End::To, 59.99);
    check(list.pieces()[0].to == 60.0, "the end of the file is caught");
    check(list.undo() && list.undo() && !list.changed(), "one undo for one drag");
  }

  void looking() {
    using video_cut::View;
    CutList list("/a.mp4", kMinute);
    check(list.split({.piece = 0, .time = 20.0}), "split");
    list.add("/b.mp4", kMinute);
    const View square{.left = 0.25, .width = 0.5};
    list.hold();
    list.show("/a.mp4", {.turns = 1});
    list.show("/a.mp4", square);
    check(list.settle() == false && list.pieces()[0].view == square && list.pieces()[1].view == square && list.pieces()[2].view == View{},
          "all pieces of one file are seen alike");
    check(list.parts()[0].view == square && list.parts().size() == 2, "the halves are still one part");
    list.add("/a.mp4", kMinute);
    check(list.pieces()[3].view == square, "a file that is added again too");
    check(list.undo() && list.undo() && list.pieces()[0].view == View{}, "one undo for one drag");
    CutList whole("/a.mp4", kMinute);
    whole.show("/a.mp4", {.turns = 2});
    check(whole.whole() && whole.changed(), "a turned file is a new video of the whole one");
  }

  // Where the view lies in the stored picture.
  void views() {
    using video_cut::StoredRect;
    using video_cut::storedRect;
    using video_cut::View;
    check(storedRect({}, 1920, 1080, 1) == StoredRect{0, 0, 1920, 1080}, "all of it");
    check(storedRect({}, 853, 480, 0) == StoredRect{0, 0, 852, 480}, "even");
    // The upper right quarter of what is seen.
    const View corner{.left = 0.5, .top = 0.0, .width = 0.5, .height = 0.5};
    check(storedRect(corner, 200, 100, 0) == StoredRect{100, 0, 100, 50}, "as stored");
    check(storedRect(corner, 200, 100, 1) == StoredRect{0, 0, 100, 50}, "turned right: the upper left one");
    check(storedRect(corner, 200, 100, 2) == StoredRect{0, 50, 100, 50}, "turned over: the lower left one");
    check(storedRect(corner, 200, 100, 3) == StoredRect{100, 50, 100, 50}, "turned left: the lower right one");
    View turned = corner;
    turned.turns = 1;
    check(storedRect(turned, 200, 100, 1) == storedRect(corner, 200, 100, 2), "the file's turn and the view's add up");
    check(storedRect({.left = 0.999, .top = 0.999, .width = 0.001, .height = 0.001}, 200, 100, 0) == StoredRect{198, 98, 2, 2}, "never nothing, never outside");
  }

  void layout() {
    constexpr float kWidth = 1000.0F;
    constexpr float kGap = 4.0F;
    CutList list("/a.mp4", kMinute);
    CutLayout whole = CutLayout::fit(list, kWidth, kGap, 40.0F);
    check(whole.lead == 0.0F && whole.tail == 0.0F && near(whole.spans[0].width, kWidth, 0.1), "a whole file fills the strip");
    list.hold();
    list.trim(0, CutList::End::From, 3.0);
    CutLayout little = CutLayout::fit(list, kWidth, kGap, 40.0F);
    check(near(little.lead, 50.0, 0.1) && near(little.spans[0].right(), kWidth, 0.1), "a small rest is as long as it is");
    list.trim(0, CutList::End::From, 40.0);
    list.trim(0, CutList::End::To, 41.0);
    CutLayout close = CutLayout::fit(list, kWidth, kGap, 40.0F);
    check(near(close.lead, 120.0, 0.1) && near(close.tail, 120.0, 0.1) && near(close.spans[0].width, 760.0, 0.1), "a large rest gives room to what is kept");
    const CutList::Place place = close.placeAt(list, 500.0F);
    check(near(place.time, 40.5, 0.001) && near(close.xOf(list, place), 500.0, 0.1), "x to place and back");
    check(near(close.placeAt(list, 5.0F).time, 40.0) && near(close.placeAt(list, 995.0F).time, 41.0), "a rest is no place");

    // The other end stays while one is dragged, also outwards past the strip.
    const auto before = list.pieces();
    list.hold();
    list.trim(0, CutList::End::From, 39.0);
    CutLayout drag = CutLayout::dragged(close, before, list, 0, CutList::End::From, kGap);
    check(near(drag.spans[0].right(), close.spans[0].right(), 0.1) && near(drag.spans[0].width, 1520.0, 0.5), "dragged at one scale");

    CutList many("/a.mp4", {.length = 3600.0, .width = 1280, .height = 720});
    check(many.split({.piece = 0, .time = 1800.0}) && many.split({.piece = 1, .time = 1801.0}), "split a second off");
    CutLayout three = CutLayout::fit(many, kWidth, kGap, 40.0F);
    check(near(three.spans[1].width, 40.0, 0.1) && near(three.spans[2].right(), kWidth, 0.1), "a short piece can still be taken hold of");
    check(near(three.spans[1].x, three.spans[0].right() + kGap, 0.1), "a gap between pieces");
    const auto pieces = many.pieces();
    many.hold();
    many.trim(0, CutList::End::To, 900.0);
    CutLayout follow = CutLayout::dragged(three, pieces, many, 0, CutList::End::To, kGap);
    check(near(follow.spans[1].x, follow.spans[0].right() + kGap, 0.1) && follow.spans[0].x == three.spans[0].x, "the pieces behind follow");

    CutList crowd("/a.mp4", kMinute);
    for (int i = 1; i < 60; ++i) {
      check(crowd.split({.piece = static_cast<std::size_t>(i - 1), .time = static_cast<double>(i)}), "split");
    }
    CutLayout full = CutLayout::fit(crowd, kWidth, kGap, 40.0F);
    check(near(full.spans.back().right(), kWidth, 0.5) && full.spans.front().width > 0.0F, "many pieces share the strip");
  }
} // namespace

int main() {
  editing();
  trimming();
  looking();
  views();
  layout();
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
