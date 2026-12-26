#include "hide_list.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace viewer;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "failed: %s\n", what);
      std::exit(1);
    }
  }

  HidePlace found(std::uint32_t kind, std::size_t page, float x, float y, std::string text) {
    return {.page = page, .areas = {{x, y, x + 60.0F, y + 12.0F}}, .text = std::move(text), .kind = kind};
  }

  void reply() {
    std::vector<std::uint8_t> bytes;
    const auto put = [&](const auto& v) {
      const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
      bytes.insert(bytes.end(), p, p + sizeof(v));
    };
    for (const std::uint32_t v : {find::Phone, 2U, 5U, find::Mail, 1U, 3U}) {
      put(v);
    }
    for (int i = 0; i < 12; ++i) {
      put(static_cast<float>(i));
    }
    for (const char c : std::string("12345a@b")) {
      bytes.push_back(static_cast<std::uint8_t>(c));
    }
    const auto places = readFinds(3, 2, bytes);
    check(places.size() == 2 && places[0].areas.size() == 2 && places[1].areas[0].x0 == 8.0F, "areas");
    check(places[0].text == "12345" && places[1].text == "a@b" && places[1].page == 3, "texts");
    bytes.pop_back();
    check(readFinds(3, 2, bytes).empty(), "one that is cut short");
    check(readFinds(3, 1U << 30, bytes).empty(), "one that says too much");
  }

  void rows() {
    HideList list;
    check(list.addKinds({found(find::Mail, 0, 0, 0, "a@b.c"), found(find::Phone, 0, 0, 50, "981"), found(find::Name, 0, 0, 90, "Asha Rai")}), "a new name");
    check(!list.addKinds({found(find::Phone, 1, 0, 50, "982"), found(find::Name, 1, 0, 90, "Asha Rai")}), "the same name");
    check(list.rows().size() == 3 && list.rows()[0].words == "Asha Rai" && list.rows()[1].kind == find::Phone && list.rows()[2].kind == find::Mail, "their order");
    check(!list.addKinds({found(find::Capitals, 0, 0, 200, "Lake Road")}) && list.addKinds({found(find::Capitals, 4, 0, 200, "Lake Road")}), "said twice");
    list.drop(1);
    list.addWords("Asha Rai", {found(find::Words, 1, 0, 90, "Asha Rai"), found(find::Words, 0, 0, 90, "Asha Rai")});
    check(list.rows()[0].places.size() == 2 && list.rows()[0].places[0].page == 0, "places by page");
    check(list.boxes().empty(), "nothing goes by itself");
    list.setAll(0, true);
    check(list.boxes().size() == 2 && list.boxes()[0].words, "both go");
    list.addWords("Asha Rai", {found(find::Words, 2, 0, 90, "Asha Rai")});
    check(list.boxes().size() == 3, "and one that is found later");
    list.toggle(0, 1);
    check(list.rows()[0].hidden() == 2 && !list.rows()[0].all, "one shows again");
    list.addWords("Asha Rai", {found(find::Words, 3, 0, 90, "Asha Rai")});
    check(list.boxes().size() == 2, "then later ones stay");
  }

  void spelled() {
    HideList list;
    list.addKinds({found(find::Name, 0, 0, 90, "Asha Rai"), found(find::Name, 0, 0, 300, "आशा राई"), found(find::Phone, 0, 0, 500, "981")});
    check(list.rows().size() == 3, "two names");
    list.addWords("Asha Rai", {found(find::Words, 0, 0, 90, "Asha Rai"), found(find::Words | find::Spelled, 0, 0, 300, "आशा राई"),
                               found(find::Words | find::Maybe, 1, 0, 300, "आशा राय")});
    list.addWords("आशा राई", {found(find::Words, 0, 0, 300, "आशा राई")});
    check(list.rows().size() == 3 && list.rows()[0].places.size() == 2 && list.rows()[0].spelled() == "आशा राई", "one name in both scripts");
    check(list.rows()[1].what == HideRow::What::Maybe && list.rows()[1].places.size() == 1 && list.rows()[2].kind == find::Phone, "what may be it follows");
    list.setAll(0, true);
    check(list.boxes().size() == 2 && list.rows()[1].hidden() == 0, "what may be another name stays");
    check(!list.addKinds({found(find::Name, 2, 0, 90, "आशा राई")}), "its other spelling is no new name");
    list.drop(0);
    check(list.rows().size() == 1, "both rows go");
  }

  void picked() {
    HideList list;
    list.hideWords("Lake Road", 0, {{10, 10, 70, 24}});
    list.addWords("Lake Road", {found(0, 0, 11, 11, "Lake Road"), found(0, 0, 10, 200, "Lake Road")});
    check(list.rows()[0].places.size() == 2 && list.rows()[0].hidden() == 1, "one of two");
    list.hidePart(0, {0, 0, 300, 100});
    check(list.boxes().size() == 2, "words in a part go by themselves too");
    list.hideWords("Lake", 0, {{11, 11, 30, 23}});
    check(list.rows()[0].words == "Lake Road" && list.boxes().size() == 2, "a word in words that go is no box of its own");
    const auto at = list.at(0, 12, 12);
    check(at && list.rows()[at->row].words == "Lake", "the smallest one");
    check(!list.at(1, 12, 12), "another page");
    const auto part = list.at(0, 200, 50);
    check(part && list.rows()[part->row].what == HideRow::What::Parts, "the part");
    list.toggle(part->row, part->place);
    check(list.rows().size() == 2, "a part that shows again is gone");
    list.again();
    check(list.rows()[0].places.empty(), "looked for again");
    list.addWords("Lake Road", {found(0, 0, 11, 12, "Lake Road"), found(0, 0, 10, 200, "Lake Road")});
    check(list.rows()[0].hidden() == 1 && list.rows()[0].places[0].hidden, "what was hidden is again");
  }

  void body() {
    const auto bytes = hideBody({{.page = 2, .area = {1, 2, 3, 4}, .words = false}}, 1);
    std::uint32_t head[3];
    float area[4];
    check(bytes.size() == 28, "its length");
    std::memcpy(head, bytes.data(), sizeof(head));
    std::memcpy(area, bytes.data() + 12, sizeof(area));
    check(head[0] == 1 && head[1] == 2 && head[2] == 0 && area[3] == 4.0F, "what it says");
    check(wordsToHide("  Asha\n Rai, ") == "Asha Rai" && wordsToHide(" .,").empty() && wordsToHide("आशा राई") == "आशा राई", "words");
  }
} // namespace

int main() {
  reply();
  rows();
  spelled();
  picked();
  body();
}
