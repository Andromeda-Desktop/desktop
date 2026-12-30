#include "play_queue.h"

#include <algorithm>
#include <print>
#include <string>
#include <vector>

namespace {
  int failures = 0;

  std::string text(const PlayQueue& queue) { // added songs in capitals
    std::string out;
    for (const auto& item : queue.items()) {
      out += item.added ? static_cast<char>(item.path[0] - 32) : item.path[0];
    }
    return out;
  }

  void expect(const std::string& what, const std::string& got, const std::string& wanted) {
    if (got != wanted) {
      std::println("FAIL {}: {} instead of {}", what, got, wanted);
      ++failures;
    }
  }

  void expect(const std::string& what, bool ok) { expect(what, ok ? "yes" : "no", "yes"); }

  PlayQueue abc(const std::string& letters) {
    std::vector<std::string> paths;
    for (const char letter : letters) {
      paths.emplace_back(1, letter);
    }
    PlayQueue queue;
    queue.start(paths, "List");
    return queue;
  }
} // namespace

int main() {
  std::mt19937 random{7};
  {
    PlayQueue queue = abc("abcdef");
    queue.playNext({"x"}, 1);
    queue.playNext({"y"}, 1);
    queue.playLast({"z"}, 1);
    expect("play next and play last", text(queue), "abYXZcdef");
    expect("added songs that follow", queue.addedAfter(1) == 3);
    expect("the playing song does not move", !queue.move(1, 4, 1) && !queue.move(4, 1, 1));
    expect("a place next to itself is no move", !queue.move(4, 4, 1) && !queue.move(4, 5, 1));
    expect("a move within the list", queue.move(5, 9, 1));
    expect("to the end", text(queue), "abYXZdefc");
    expect("a move up to the added ones", queue.move(6, 2, 1));
    expect("a song of the list becomes an added one", text(queue), "abEYXZdfc");
    expect("a move out of the added ones", queue.move(3, 8, 1));
    expect("an added song becomes one of the list", text(queue), "abEXZdfyc");
    expect("a move to the border keeps what it is", queue.move(2, 5, 1));
    expect("the border", text(queue), "abXZEdfyc");
    expect("under the heading", queue.move(4, 5, 1, false));
    expect("the last added one becomes one of the list", text(queue), "abXZedfyc");
    expect("over the heading", queue.move(4, 4, 1, true) && text(queue) == "abXZEdfyc");
    expect("remove", queue.remove(3, 1) && !queue.remove(1, 1) && !queue.remove(40, 1));
    expect("removed", text(queue), "abXEdfyc");
    queue.clearAfter(1);
    expect("clear keeps what played", text(queue), "ab");
  }
  {
    PlayQueue queue = abc("abcdefghij");
    queue.playNext({"x", "y"}, 3);
    std::size_t here = queue.shuffle(true, 3, random);
    expect("shuffled: the playing song is first", here == 0 && queue.shuffled() && text(queue).starts_with("dXY"));
    std::string all = text(queue).substr(3);
    expect("shuffled: another order", all != "abcefghij");
    std::ranges::sort(all);
    expect("shuffled: every other song once", all, "abcefghij");
    const std::size_t third = 4; // two added songs and one of the list have played
    const char playing = text(queue)[third];
    here = queue.shuffle(false, third, random);
    expect("off: the list's order", text(queue), "abcdefghij");
    expect("off: the same song plays", text(queue)[here] == playing && !queue.shuffled());
  }
  {
    // An added song plays while the order changes back.
    PlayQueue queue = abc("abcd");
    queue.shuffle(true, 2, random);
    queue.playNext({"x", "y"}, 0);
    const std::size_t here = queue.shuffle(false, 1, random);
    expect("off while an added song plays", text(queue), "abcXYd");
    expect("its place", here == 3);
  }
  {
    PlayQueue queue = abc("abcdef");
    queue.playNext({"x"}, 0);
    queue.shuffle(true, 0, random);
    std::size_t current = 9;
    PlayQueue again = PlayQueue::load(queue.save(2), current);
    expect("saved: the order", again.items() == queue.items() && again.shuffled() && again.source() == "List");
    expect("saved: the place", current == 2);
    again.shuffle(false, 0, random);
    expect("saved: the list's order", text(again), "aXbcdef");
    PlayQueue odd;
    odd.start({"a", "\xff", "c", "d"}, "");
    again = PlayQueue::load(nlohmann::json::parse(odd.save(2).dump()), current);
    expect("a name that is not UTF-8 is left out", text(again) == "acd" && current == 1);
    expect("damaged", PlayQueue::load({{"version", 1}, {"items", {1}}}, current).empty() && PlayQueue::load("x", current).empty());
    expect("nothing", PlayQueue::load(nlohmann::json::parse(R"({"version":1,"items":[],"added":[],"current":4})"), current).empty() && current == 0);
    again = PlayQueue::load(nlohmann::json::parse(R"({"version":1,"items":["a","b"],"added":[],"rate":2})"), current);
    again.playNext({"c"}, 0);
    expect("a newer version's key stays", again.save(0).value("rate", 0) == 2);
    again.start({"d"}, "");
    expect("another queue does not take it", !again.save(0).contains("rate"));
    expect("a newer queue is told apart", PlayQueue::isNewer({{"version", 2}}) && !PlayQueue::isNewer({{"version", 1}})
               && !PlayQueue::isNewer("x"));
  }
  if (failures == 0) {
    std::println("PASS play queue");
  }
  return failures == 0 ? 0 : 1;
}
