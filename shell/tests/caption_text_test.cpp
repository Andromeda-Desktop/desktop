#include "speech/caption_text.h"

#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <string_view>
#include <vector>

namespace {

  // One unit of width per character.
  float characters(std::string_view text) {
    float n = 0.0F;
    for (const char c : text) {
      n += (static_cast<unsigned char>(c) & 0xC0U) == 0x80U ? 0.0F : 1.0F;
    }
    return n;
  }

  std::vector<std::string> rows(CaptionText& text) {
    std::vector<std::string> out;
    for (const auto& line : text.view()) {
      out.push_back(line.final + "|" + line.running);
    }
    return out;
  }

  using Rows = std::vector<std::string>;

  void finalWordsKeepTheirPlace() {
    CaptionText text;
    text.setWrap(10.0F, characters, 2);
    text.append("one two");
    text.setRunning(" three");
    TEST_CHECK((rows(text) == Rows{"one two|", "|three"}));
    // The running end changes; the final words stay where they are.
    text.setRunning(" x");
    TEST_CHECK((rows(text) == Rows{"one two| x"}));
    text.append(" four");
    text.append(" five six");
    TEST_CHECK((rows(text) == Rows{"four five|", "six|"}));
  }

  void aShorterRunningEndDoesNotScrollBack() {
    CaptionText text;
    text.setWrap(10.0F, characters, 2);
    text.append("aaaa bbbb");
    text.setRunning(" cccc dddd eeee");
    TEST_CHECK((rows(text) == Rows{"|cccc dddd", "|eeee"}));
    text.setRunning(" c");
    TEST_CHECK((rows(text) == Rows{"|c"}));
  }

  void longWordsAndOtherScriptsBreakBetweenCharacters() {
    CaptionText text;
    text.setWrap(4.0F, characters, 4);
    text.append("abcdefghij");
    TEST_CHECK((rows(text) == Rows{"abcd|", "efgh|", "ij|"}));
    CaptionText cjk;
    cjk.setWrap(2.0F, characters, 2);
    cjk.append("日本語です");
    TEST_CHECK((rows(cjk) == Rows{"語で|", "す|"}));
  }

  void anotherSizeLaysTheTextOutAgain() {
    CaptionText text;
    text.setWrap(20.0F, characters, 2);
    text.append("one two three four");
    text.setWrap(9.0F, characters, 3);
    TEST_CHECK((rows(text) == Rows{"one two|", "three|", "four|"}));
    text.clear();
    TEST_CHECK(text.view().empty());
  }

  void aLongTalkStaysAtTheEnd() {
    CaptionText text;
    text.setWrap(10.0F, characters, 2);
    for (int i = 0; i < 2000; ++i) {
      text.append(" word" + std::to_string(i));
    }
    TEST_CHECK((rows(text) == Rows{"word1998|", "word1999|"}));
  }

} // namespace

TEST_MAIN(caption_text) {
  finalWordsKeepTheirPlace();
  aShorterRunningEndDoesNotScrollBack();
  longWordsAndOtherScriptsBreakBetweenCharacters();
  anotherSizeLaysTheTextOutAgain();
  aLongTalkStaysAtTheEnd();
  return 0;
}
