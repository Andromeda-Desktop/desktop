#include "form_fields.h"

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

  Field field(std::uint32_t id, Field::Kind kind, RectF box, std::string value = {}, std::uint32_t flags = 0) {
    return {.box = box, .id = id, .group = id, .kind = kind, .flags = flags, .value = std::move(value)};
  }
} // namespace

int main() {
  using enum Field::Kind;
  // As the helper writes them: two records, then their texts.
  std::vector<std::uint8_t> bytes;
  const auto put = [&](auto v) {
    std::uint8_t raw[4];
    std::memcpy(raw, &v, 4);
    bytes.insert(bytes.end(), raw, raw + 4);
  };
  const auto record = [&](std::uint32_t id, std::uint32_t kind, std::uint32_t value, std::uint32_t label, std::uint32_t options) {
    for (const float v : {10.0F, 20.0F, 110.0F, 36.0F, 11.0F}) {
      put(v);
    }
    for (const std::uint32_t v : {id, id, 1U, kind, 2U, 0x112233U, 2U, 0x101U, 8U, value, label, options, 5U}) {
      put(v);
    }
  };
  record(5, 1, 6, 4, 0);
  record(6, 4, 0, 4, 7);
  for (const char* text : {"\xe0\xa4\x86\xe0\xa4\xb6", "Name", "Carol", "City", "Pok\nKtm", "Inter"}) {
    bytes.insert(bytes.end(), text, text + std::strlen(text));
  }
  const auto read = readFields(bytes, 2);
  check("two fields", read.size() == 2);
  if (read.size() == 2) {
    check("the first", read[0].value == "\xe0\xa4\x86\xe0\xa4\xb6" && read[0].label == "Name" && read[0].page == 1
                           && read[0].has(Field::kRequired) && read[0].family == "Carol" && read[0].bold);
    check("the list", read[1].kind == Choice && read[1].options == std::vector<std::string>{"Pok", "Ktm"} && read[1].value.empty());
  }
  bytes.pop_back();
  check("a short reply gives none", readFields(bytes, 2).empty() && readFields({}, 1).empty());

  std::vector<Field> form{
      field(1, Text, {0, 0, 100, 20}, "Asha"), field(2, Text, {0, 30, 100, 50}),
      field(3, Text, {0, 60, 100, 80}, "", Field::kComputed), field(4, Check, {0, 90, 8, 98}),
      field(5, Radio, {0, 120, 8, 128}), field(6, Radio, {20, 120, 28, 128}, "yes"), field(7, Signature, {0, 150, 100, 190})};
  form[5].group = 5;
  const Signed never = [](const Field&) { return false; };
  check("four questions, two answered", countFilled(form, never) == Filled{2, 4});
  check("a signature counts", countFilled(form, [](const Field&) { return true; }) == Filled{3, 4});
  check("the first empty one", nextEmpty(form, 0, never)->id == 2);
  check("the one after it", nextEmpty(form, 2, never)->id == 7);
  check("round to the start", nextEmpty(form, 7, never)->id == 2);
  check("a computed box takes nothing", fieldAt(form, 0, 50, 70) == nullptr);
  check("beside a small box", fieldAt(form, 0, 10, 100)->id == 4 && fieldAt(form, 0, 14, 104) == nullptr);
  check("on another page", fieldAt(form, 1, 50, 10) == nullptr);
  check("Tab passes a computed box", nextField(form, 2, true)->id == 4);
  check("Tab leaves a question", nextField(form, 5, true)->id == 7 && nextField(form, 6, false)->id == 4);
  check("the ends", nextField(form, 7, true) == nullptr && nextField(form, 1, false) == nullptr);
  // A field to make, as the helper reads it.
  const Making making{.box = {1, 2, 3, 4}, .id = 9, .page = 2, .kind = Choice, .flags = Field::kRequired, .group = 7, .edge = Making::Edge::Open,
                      .label = "Color", .options = {"Red", "Blue"}, .value = std::string("Red")};
  const std::vector<std::uint8_t> made = makingBytes({&making, 1});
  const auto word = [&](std::size_t i) {
    std::uint32_t v = 0;
    std::memcpy(&v, made.data() + i * 4, 4);
    return v;
  };
  check("one field, its texts behind it", made.size() == 4 + 14 * 4 + 5 + 8 + 3 && word(0) == 1 && word(5) == 9 && word(6) == 2 && word(7) == 4
                                              && word(10) == 7 && word(11) == 2 && word(12) == 5 && word(13) == 8 && word(14) == 4);
  check("a value that is empty is one", [&] {
    Making empty = making;
    empty.value = "";
    Making none = making;
    none.value.reset();
    return makingBytes({&empty, 1})[14 * 4] == 1 && makingBytes({&none, 1})[14 * 4] == 0;
  }());
  Field place = field(Field::kPlace + 3, Text, {0, 0, 10, 10});
  check("a place becomes a new field", place.place() && makingOf(place, place.box).id == 0 && makingOf(form[0], form[0].box).id == 1);

  // Rows from the top, each from the left, though their boxes are not quite level.
  std::vector<Field> mixed{field(1, Text, {200, 41, 300, 60}), field(2, Text, {0, 100, 100, 120}), field(3, Text, {0, 40, 100, 61}), field(4, Check, {110, 48, 118, 56})};
  Field later = field(5, Text, {0, 0, 10, 10});
  later.page = 1;
  mixed.insert(mixed.begin(), later);
  sortAsRead(mixed);
  std::string order;
  for (const Field& f : mixed) {
    order += std::to_string(f.id);
  }
  check("as a page is read", order == "43125" || order == "34125");
  return failures == 0 ? 0 : 1;
}
