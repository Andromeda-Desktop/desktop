#include "lyrics.h"

#include <cmath>
#include <print>
#include <string>

namespace {
  int failures = 0;

  void expect(const std::string& what, bool ok) {
    if (!ok) {
      std::println("FAIL {}", what);
      ++failures;
    }
  }

  void line(const std::string& what, const Lyrics& lyrics, std::size_t index, double at, const std::string& text) {
    if (index >= lyrics.lines.size() || std::abs(lyrics.lines[index].at - at) > 0.001 || lyrics.lines[index].text != text) {
      std::println("FAIL {}: line {} is {} \"{}\"", what, index, index < lyrics.lines.size() ? lyrics.lines[index].at : -9.0,
                   index < lyrics.lines.size() ? lyrics.lines[index].text : "none");
      ++failures;
    }
  }
} // namespace

int main() {
  {
    const Lyrics l = Lyrics::parse("\xEF\xBB\xBF[ar:Mina Rai]\r\n[ti:Slow river]\r\n\r\n[00:12.50]The kettle hums\r\n[00:17.2] A paper boat\r\n[00:21.00]\r\n"
                                   "[01:02:50]Old style\r\n[1:01:02.5]After an hour\r\n");
    expect("timed", l.timed && l.lines.size() == 5);
    line("a time", l, 0, 12.5, "The kettle hums");
    line("a space before the words", l, 1, 17.2, "A paper boat");
    line("a pause", l, 2, 21.0, "");
    line("a colon before the fraction", l, 3, 62.5, "Old style");
    line("hours", l, 4, 3662.5, "After an hour");
    expect("before the first line", !l.lineAt(3.0).has_value());
    expect("at a line", l.lineAt(12.5) == 0 && l.lineAt(17.19) == 0 && l.lineAt(17.2) == 1);
    expect("after the last", l.lineAt(9999.0) == 4);
  }
  {
    const Lyrics l = Lyrics::parse("[offset:+500]\n[00:20.00][00:05.00]Chorus\n[00:10.00]Verse <00:10.50>with <00:11.00>words\n");
    line("an offset and two times", l, 0, 4.5, "Chorus");
    line("times of words", l, 1, 9.5, "Verse with words");
    line("the chorus again", l, 2, 19.5, "Chorus");
    line("a negative offset", Lyrics::parse("[offset:-1000]\n[00:01.00]a\n[00:02.00]b"), 0, 2.0, "a");
  }
  {
    const Lyrics l = Lyrics::parse("\n\nसानो नानी\n\n\n[Chorus]\nआऊ न\n\n");
    expect("plain", !l.timed && l.lines.size() == 4 && !l.lineAt(5.0).has_value());
    line("plain text", l, 0, -1.0, "सानो नानी");
    line("one blank line stays", l, 1, -1.0, "");
    line("a heading in brackets is no time", l, 2, -1.0, "[Chorus]");
  }
  expect("a < in the words stays", Lyrics::parse("[00:01.00]I <3 you > me").lines.front().text == "I <3 you > me");
  expect("no times at all", !Lyrics::parse("[00:00.00]a\n[00:00.00]b").timed);
  expect("nothing", Lyrics::parse("").empty() && Lyrics::parse("[ar:Mina Rai]\n\n").empty() && Lyrics::parse("[00:10.00]").empty());
  expect("damaged", Lyrics::parse("[").lines.size() == 1 && Lyrics::parse("[99:").lines.size() == 1 && Lyrics::parse("[-1:20]x").lines.size() == 1);
  if (failures == 0) {
    std::println("PASS lyrics");
  }
  return failures == 0 ? 0 : 1;
}
