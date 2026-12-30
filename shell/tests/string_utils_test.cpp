#include "util/string_utils.h"
#include "tests/test_main.h"

#include <cstdio>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {

  bool expectEqual(std::string_view actual, std::string_view expected, const char* message) {
    if (actual != expected) {
      std::println(
          stderr, "string_utils_test: {}: expected '{:.{}}', got '{:.{}}'", message, expected.data(),
          static_cast<int>(expected.size()), actual.data(), static_cast<int>(actual.size())
      );
      return false;
    }
    return true;
  }

  bool expectCompare(int actual, int expectedSign, const char* message) {
    const int sign = (actual > 0) - (actual < 0);
    if (sign != expectedSign) {
      std::println(
          stderr, "string_utils_test: {}: expected sign {}, got {} (raw {})", message, expectedSign, sign, actual
      );
      return false;
    }
    return true;
  }

  bool expectWords(std::string_view input, const std::vector<std::string>& expected, const char* message) {
    const auto actual = StringUtils::splitShellWords(input);
    if (!actual.has_value()) {
      std::println(stderr, "string_utils_test: {}: unexpected error '{}'", message, actual.error());
      return false;
    }
    if (*actual != expected) {
      std::println(
          stderr, "string_utils_test: {}: expected [{}], got [{}]", message, StringUtils::join(expected, ", "),
          StringUtils::join(*actual, ", ")
      );
      return false;
    }
    return true;
  }

} // namespace

TEST_MAIN(string_utils) {
  bool ok = true;
  ok = expectCompare(
           StringUtils::naturalCaseInsensitiveCompare("image(2)", "image(10)"), -1, "natural: image(2) < image(10)"
       )
      && ok;
  ok = expectCompare(
           StringUtils::naturalCaseInsensitiveCompare("image(10)", "image(2)"), 1, "natural: image(10) > image(2)"
       )
      && ok;
  ok = expectCompare(
           StringUtils::naturalCaseInsensitiveCompare("Image(1)", "image(1)"), 0, "natural: case-insensitive equality"
       )
      && ok;
  ok = expectCompare(StringUtils::naturalCaseInsensitiveCompare("a2", "a10"), -1, "natural: a2 < a10") && ok;
  ok = expectCompare(StringUtils::naturalCaseInsensitiveCompare("file", "file1"), -1, "natural: shorter prefix first")
      && ok;

  ok = expectEqual(
           StringUtils::sanitizeMarkup("<b>bold</b><br>next"), "bold\nnext", "strips supported notification markup"
       )
      && ok;
  ok = expectEqual(
           StringUtils::sanitizeMarkup("<.< wawd :>"), "<.< wawd :>",
           "preserves angle-bracket text that is not notification markup"
       )
      && ok;
  ok = expectEqual(
           StringUtils::sanitizeMarkup("<span>literal</span>"), "<span>literal</span>",
           "preserves unsupported markup literally"
       )
      && ok;
  ok = expectEqual(StringUtils::sanitizeMarkup("&lt;literal&gt;"), "<literal>", "unescapes XML entities") && ok;

  ok = expectEqual(StringUtils::foldForSearch("Bar Clock"), "bar clock", "foldForSearch: ASCII") && ok;
  ok = expectEqual(StringUtils::foldForSearch("ШРИФТ Панели"), "шрифт панели", "foldForSearch: Cyrillic") && ok;
  ok = expectEqual(StringUtils::foldForSearch("ÜBER Ära"), "über ära", "foldForSearch: Latin-1 capitals") && ok;
  ok = expectEqual(
           StringUtils::foldForSearch("ΕΙΚΟΝΊΔΙΟ"), StringUtils::foldForSearch("εικονίδιο"), "foldForSearch: Greek"
       )
      && ok;
  ok = expectEqual(
           StringUtils::foldForSearch("Straße"), StringUtils::foldForSearch("STRASSE"),
           "foldForSearch: full folding of ß"
       )
      && ok;
  ok = expectEqual(
           StringUtils::foldForSearch(
               "U\xCC\x88"
               "ber"
           ),
           StringUtils::foldForSearch("Über"), "foldForSearch: decomposed and precomposed spellings match"
       )
      && ok;
  ok = expectEqual(StringUtils::foldForSearch("Animasyon Hızı"), "animasyon hizi", "foldForSearch: Turkish dotless i")
      && ok;
  ok = expectEqual(StringUtils::foldForSearch("ANİMASYON HIZI"), "animasyon hizi", "foldForSearch: Turkish capitals")
      && ok;
  ok = expectEqual(
           StringUtils::foldForSearch(
               "i\xCC\x87"
               "nternet"
           ),
           "internet", "foldForSearch: locale-unaware lowercase of İ drops the combining dot"
       )
      && ok;
  ok = expectEqual(
           StringUtils::foldForSearch(
               "\xFF"
               "ABC"
           ),
           "\xFF"
           "abc",
           "foldForSearch: invalid UTF-8 falls back to ASCII"
       )
      && ok;

  ok = expectWords("a  b\tc", {"a", "b", "c"}, "splits on runs of whitespace") && ok;
  ok = expectWords("'satty -f -'", {"satty -f -"}, "keeps single-quoted text literal") && ok;
  ok = expectWords(R"("x\"y")", {"x\"y"}, "honours escaped quote inside double quotes") && ok;
  ok = expectWords("a\\ b", {"a b"}, "backslash escapes a space outside quotes") && ok;
  ok = expectWords("''", {""}, "empty quotes yield an empty word") && ok;
  if (StringUtils::splitShellWords("'open").has_value()) {
    std::println(stderr, "string_utils_test: unterminated quote was accepted");
    ok = false;
  }
  ok = expectWords(
           StringUtils::shellQuote("it's a \"t\""), {"it's a \"t\""}, "round-trips shellQuote with embedded quotes"
       )
      && ok;

  // fish reads \' inside single quotes as a quote: a backslash and a quote stand outside of them.
  if (StringUtils::quoteForTyping("x\\'; y #") != R"('x'\\''\''; y #')") {
    std::println(stderr, "string_utils_test: quoteForTyping gave {}", *StringUtils::quoteForTyping("x\\'; y #"));
    ok = false;
  }
  ok = expectWords(*StringUtils::quoteForTyping("x\\'; y #"), {"x\\'; y #"}, "round-trips quoteForTyping") && ok;
  for (const std::string_view text : {"a\x15 b", "a\r", "a\x7f", "a\xC2\x95", "a\xFF"}) {
    if (StringUtils::quoteForTyping(text).has_value()) {
      std::println(stderr, "string_utils_test: a name with control characters was quoted for typing");
      ok = false;
    }
  }
  if (!StringUtils::quoteForTyping("\xE0\xA4\x95 \xC2\xA0")) {
    std::println(stderr, "string_utils_test: a plain name was refused");
    ok = false;
  }

  return ok ? 0 : 1;
}
