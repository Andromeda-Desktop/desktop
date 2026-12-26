#include "compare_list.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      std::exit(1);
    }
  }
  std::vector<std::uint8_t> bytes;
  template <typename T> void put(T v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    bytes.insert(bytes.end(), p, p + sizeof(T));
  }
  void put(const char* text) { bytes.insert(bytes.end(), text, text + std::strlen(text)); }
  void change(std::uint32_t page, float y, const char* was, const char* is) {
    put(std::uint32_t{0});
    for (const char* said : {was, is}) {
      put(std::uint32_t{1});
      put(static_cast<std::uint32_t>(std::strlen(said)));
      put(page);
      put(viewer::RectF{.x0 = 10, .y0 = y, .x1 = 40, .y1 = y + 10});
      put(said);
    }
  }
  void line(std::uint32_t a, float ya, std::uint32_t b, float yb) {
    put(a);
    put(ya);
    put(b);
    put(yb);
  }
  bool near(std::pair<std::size_t, float> at, std::size_t page, float y) { return at.first == page && at.second > y - 0.1F && at.second < y + 0.1F; }
} // namespace

int main() {
  using viewer::CompareList;
  change(1, 200, "12,000", "13,000");
  change(0, 30, "draft 1", "draft 2");
  line(0, 100, 0, 150); // 50 further down
  line(0, 200, 0, 250);
  line(0, 700, 1, 50); // went to the next page
  put(std::uint32_t{0});
  put(std::uint32_t{0});
  put(std::uint32_t{1});
  put(std::uint32_t{1});
  put(UINT32_MAX);
  put(std::uint32_t{2});
  auto list = CompareList::read(2, 3, 3, bytes);
  check(list && list->all().size() == 2 && list->pairs() == 3, "it reads");
  check(list->all()[0].said[1] == "draft 2", "in the order of the pages");

  check(near(list->across(0, 0, 150), 0, 200), "between two lines");
  check(near(list->across(1, 0, 200), 0, 150), "and back");
  check(near(list->across(0, 0, 60), 0, 110), "before the first line");
  check(near(list->across(0, 0, 720), 1, 70), "after the last one");
  check(near(list->across(0, 1, 300), 1, 300), "a page without lines is beside its own");
  check(list->across(1, 2, 10).first == 1, "a page only one has is after the one before it");

  std::vector<std::uint8_t> looks = std::move(bytes);
  bytes.clear();
  put(viewer::RectF{.x0 = 5, .y0 = 80, .x1 = 25, .y1 = 90});
  put(viewer::RectF{.x0 = 5, .y0 = 80, .x1 = 25, .y1 = 90});
  check(list->addLooks(1, 1, bytes, 1) == 2, "the one in hand stays in hand");
  check(list->all()[1].kind == viewer::Difference::Kind::Look, "a look stands where it is");
  check(list->addLooks(1, 2, bytes, 1) == 1 && list->all().size() == 3, "bytes that do not add up are nothing");
  looks.pop_back();
  check(!CompareList::read(2, 3, 3, looks), "nor is a short list");
  check(!CompareList::read(UINT32_MAX, 3, 3, looks), "nor one that says it is long");

  std::puts("ok");
}
