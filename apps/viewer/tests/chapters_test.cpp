#include "chapters.h"

#include <cstdio>
#include <cstring>

using namespace viewer;

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }

  // "a0 b1 c1 d0": names with their depths.
  std::string say(const Chapters& all) {
    std::string out;
    for (const Chapter& c : all) {
      out += (out.empty() ? "" : " ") + c.title + std::to_string(c.depth);
    }
    return out;
  }
  Chapters list(std::string_view text) {
    Chapters out;
    for (std::size_t i = 0; i < text.size(); i += 3) {
      out.push_back({.id = static_cast<std::uint32_t>(out.size() + 1), .depth = static_cast<std::uint32_t>(text[i + 1] - '0'), .page = out.size(),
                     .title = std::string(1, text[i])});
    }
    return out;
  }
  void turns(const char* what, std::string_view from, std::string_view to, auto change) {
    Chapters all = list(from);
    change(all);
    if (say(all) != to) {
      std::fprintf(stderr, "FAIL %s: %s, not %.*s\n", what, say(all).c_str(), static_cast<int>(to.size()), to.data());
      ++failures;
    }
  }
} // namespace

int main() {
  // There and back.
  Chapters all{{.id = 7, .depth = 0, .page = 2, .down = 31.5F, .title = "One"}, {.id = 0, .depth = 1, .title = "दुई"}};
  const auto sent = chapters::bytes(all);
  const std::span<const std::uint8_t> rows = std::span(sent).subspan(4);
  check("read back", chapters::read(rows, 2, 10) == all);
  check("a page past the end is none", chapters::read(rows, 2, 2)->front().page == std::nullopt);
  check("cut off", !chapters::read(rows.first(rows.size() - 1), 2, 10));
  check("more rows than bytes", !chapters::read(rows, 1U << 30, 10));
  std::vector<std::uint8_t> steep(rows.begin(), rows.end());
  const std::uint32_t nine = 9;
  std::memcpy(steep.data() + 24, &nine, 4);
  check("no step is skipped", chapters::read(steep, 2, 10)->back().depth == 1);

  const auto tree = "a0 b1 c2 d1 e0 f1";
  turns("in", tree, "a0 b1 c2 d2 e0 f1", [](Chapters& a) { check("can", chapters::moveIn(a, 3)); });
  turns("in with what is under it", tree, "a0 b1 c2 d1 e1 f2", [](Chapters& a) { chapters::moveIn(a, 4); });
  turns("the first under one goes no deeper", tree, tree, [](Chapters& a) { check("cannot", !chapters::moveIn(a, 1)); });
  turns("out", tree, "a0 b0 c1 d1 e0 f1", [](Chapters& a) { chapters::moveOut(a, 1); });
  turns("not out of the top", tree, tree, [](Chapters& a) { check("cannot", !chapters::moveOut(a, 0)); });
  turns("what was under one that goes stays", tree, "b0 c1 d0 e0 f1", [](Chapters& a) { chapters::remove(a, 0); });

  turns("to the front", tree, "e0 f1 a0 b1 c2 d1", [](Chapters& a) { check("place", chapters::move(a, 4, 0, 3) == 0); });
  turns("to the end", tree, "e0 f1 a1 b2 c3 d2", [](Chapters& a) { check("place", chapters::move(a, 0, 6, 1) == 2); });
  turns("into another", tree, "a0 d1 e0 b1 c2 f1", [](Chapters& a) { check("place", chapters::move(a, 1, 5, 1) == 3); });
  turns("before a deeper one it cannot stand higher", tree, "a0 e1 f2 b1 c2 d1", [](Chapters& a) { chapters::move(a, 4, 1, 0); });
  turns("into itself is where it is", tree, tree, [](Chapters& a) { check("nothing", !chapters::move(a, 0, 2, 0)); });
  turns("deeper where it is", tree, "a0 b1 c2 d1 e1 f2", [](Chapters& a) { check("place", chapters::move(a, 4, 4, 1) == 4); });
  turns("a step down", tree, "a0 d1 b1 c2 e0 f1", [](Chapters& a) { check("place", chapters::step(a, 1, false) == 2); });
  turns("a step up", tree, "a0 d1 b1 c2 e0 f1", [](Chapters& a) { check("place", chapters::step(a, 3, true) == 1); });
  turns("a step stays under the same one", tree, tree, [](Chapters& a) { check("no", !chapters::step(a, 3, false) && !chapters::step(a, 1, true)); });

  // Pages 0 to 5, one each.
  all = list(tree);
  check("at the page", chapters::at(all, 3, 0.0F) == 3);
  check("after the last", chapters::at(all, 9, 0.0F) == 5);
  all[1].page = 0;
  all[1].down = 200.0F;
  check("further down the page", chapters::at(all, 0, 100.0F) == 0 && chapters::at(all, 0, 200.0F) == 1);
  turns("new after the one it stands behind", tree, "a0 b1 c2 n2 d1 e0 f1",
        [](Chapters& a) { check("place", chapters::add(a, {.page = 2, .down = 50.0F, .title = "n"}) == 3); });
  turns("new between one and what is under it", tree, "a0 n1 b1 c2 d1 e0 f1", [](Chapters& a) { chapters::add(a, {.page = 0, .down = 50.0F, .title = "n"}); });
  Chapters none;
  check("the first one", chapters::add(none, {.page = 4, .title = "n"}) == 0 && none.front().depth == 0);
  return failures == 0 ? 0 : 1;
}
