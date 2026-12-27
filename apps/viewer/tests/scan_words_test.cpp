#include "scan_words.h"

#include <cassert>
#include <cstring>
#include <string>

namespace {
  template <typename T> T at(const std::vector<std::uint8_t>& body, std::size_t& place) {
    T value{};
    std::memcpy(&value, body.data() + place, sizeof(T));
    place += sizeof(T);
    return value;
  }
} // namespace

int main() {
  using picture_text::Line;
  const picture_text::Quad first{{{1.0F, 2.0F}, {5.0F, 2.0F}, {5.0F, 4.0F}, {1.0F, 4.0F}}};
  const picture_text::Quad second{{{6.0F, 2.0F}, {9.0F, 2.0F}, {9.0F, 4.0F}, {6.0F, 4.0F}}};
  const std::string text = "घर rent";
  const auto space = static_cast<std::uint32_t>(text.find(' '));
  const std::vector<Line> lines{
      {.quad = first, .text = text, .words = {{.start = 0, .end = space, .quad = first}, {.start = space + 1, .end = static_cast<std::uint32_t>(text.size()), .quad = second}}},
      {.quad = second, .text = "whole line", .words = {}},
      {.quad = second, .text = "", .words = {}},
      {.quad = second, .text = "x", .words = {{.start = 0, .end = 9, .quad = second}}}, // past its line
  };
  std::vector<std::uint8_t> body{7};
  viewer::putWords(body, lines);
  std::size_t place = 1;
  assert(body.front() == 7);
  assert(at<std::uint32_t>(body, place) == 3);
  for (const std::string& want : {std::string("घर"), std::string("rent"), std::string("whole line")}) {
    const float x = at<float>(body, place);
    assert(x == (want == "घर" ? 1.0F : 6.0F));
    place += 7 * sizeof(float);
    const auto size = at<std::uint32_t>(body, place);
    assert(std::string(body.begin() + static_cast<std::ptrdiff_t>(place), body.begin() + static_cast<std::ptrdiff_t>(place + size)) == want);
    place += size;
  }
  assert(place == body.size());
  return 0;
}
