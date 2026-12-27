#include "scan_words.h"

#include <cstring>
#include <string_view>

namespace viewer {

  namespace {
    constexpr std::size_t kMostWords = 20000; // the helper takes no more (scans.rs)
    constexpr std::size_t kLongest = 1024;    // bytes of one

    template <typename T> void put(std::vector<std::uint8_t>& body, T value) {
      const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
      body.insert(body.end(), bytes, bytes + sizeof(T));
    }
  } // namespace

  void putWords(std::vector<std::uint8_t>& body, std::span<const picture_text::Line> lines) {
    const std::size_t place = body.size();
    std::uint32_t count = 0;
    put(body, count);
    const auto add = [&](std::string_view text, const picture_text::Quad& quad) {
      if (text.empty() || text.size() > kLongest || count >= kMostWords) {
        return;
      }
      for (const picture_text::Point& p : quad) {
        put(body, p.x);
        put(body, p.y);
      }
      put(body, static_cast<std::uint32_t>(text.size()));
      body.insert(body.end(), text.begin(), text.end());
      ++count;
    };
    for (const picture_text::Line& line : lines) {
      if (line.words.empty()) {
        add(line.text, line.quad);
      }
      for (const picture_text::Word& word : line.words) {
        if (word.start < word.end && word.end <= line.text.size()) {
          add(std::string_view(line.text).substr(word.start, word.end - word.start), word.quad);
        }
      }
    }
    std::memcpy(body.data() + place, &count, sizeof(count));
  }

} // namespace viewer
