#include "remarks.h"

#include <cstdio>
#include <cstring>
#include <limits>

using namespace viewer;

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }

  std::vector<std::uint8_t> bytes;
  template <typename T> void put(T value) {
    const auto at = bytes.size();
    bytes.resize(at + sizeof(T));
    std::memcpy(bytes.data() + at, &value, sizeof(T));
  }
  void text(std::string_view s) {
    put(static_cast<std::uint32_t>(s.size()));
    bytes.insert(bytes.end(), s.begin(), s.end());
  }
  void mark(std::uint32_t id, std::uint32_t page, bool done) {
    for (const std::uint32_t v : {id, page, 7U, 0xd92d20U, done ? 1U : 0U}) {
      put(v);
    }
    for (const float v : {10.0F, 20.0F, 110.0F, 34.0F}) {
      put(v);
    }
  }
} // namespace

int main() {
  mark(4, 0, true);
  put(std::numeric_limits<std::int64_t>::min());
  text("");
  text("");
  text("the words");
  put(0U);
  mark(9, 2, false);
  put(std::int64_t{1766700000});
  text("Asha");
  text("कृपया हेर्नुहोस्");
  text("");
  put(1U);
  put(12U);
  put(std::int64_t{1766700060});
  text("Bikash");
  text("Done");

  const auto read = readRemarks(bytes, 2);
  check("both are read", read.size() == 2);
  if (read.size() == 2) {
    check("one that says nothing", read[0].id == 4 && read[0].done && !read[0].time && read[0].text.empty() && read[0].quote == "the words");
    check("its place", read[0].area.x1 == 110.0F && read[0].kind == 7);
    check("one that says something", read[1].page == 2 && read[1].author == "Asha" && read[1].text == "कृपया हेर्नुहोस्" && read[1].time == 1766700000);
    check("its answer", read[1].answers.size() == 1 && read[1].answers[0].id == 12 && read[1].answers[0].text == "Done");
    const RemarkOrder order = remarkOrder(read);
    check("what is open comes apart from what is done", order.open == std::vector<std::size_t>{1} && order.done == std::vector<std::size_t>{0});
  }
  check("more than there are gives none", readRemarks(bytes, 3).empty());
  bytes.pop_back();
  check("a cut reply gives none", readRemarks(bytes, 2).empty());
  return failures == 0 ? 0 : 1;
}
