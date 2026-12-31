#include "shell/auth/greeting_style.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cmath>
#include <string>
#include <vector>

namespace {

  bool near(float a, float b) { return std::abs(a - b) <= 0.01F; }

  using Clusters = std::vector<std::string>;

} // namespace

TEST_MAIN(greeting_style) {
  // Clusters: marks, Indic signs and conjuncts stay with their base.
  TEST_CHECK((greetingClusters("Hello") == Clusters{"H", "e", "l", "l", "o"}));
  TEST_CHECK((greetingClusters("e\u0301a") == Clusters{"e\u0301", "a"}));
  // नमस्ते: न म स्ते (sa + virama + ta + e sign).
  TEST_CHECK(
      (greetingClusters("\u0928\u092E\u0938\u094D\u0924\u0947")
       == Clusters{"\u0928", "\u092E", "\u0938\u094D\u0924\u0947"})
  );
  // श्रीमान् जी: a final virama does not take the space along; गर्‍यो: the joiner keeps the eyelash ra with its
  // ya.
  TEST_CHECK((greetingClusters("श्रीमान् जी") == Clusters{"श्री", "मा", "न्", " ", "जी"}));
  TEST_CHECK((greetingClusters("गर्\u200Dयो।") == Clusters{"ग", "र्\u200Dयो", "।"}));
  TEST_CHECK((greetingClusters("हाँसौँ") == Clusters{"हाँ", "सौँ"}));
  TEST_CHECK((greetingClusters("ज्ञानेन्द्र") == Clusters{"ज्ञा", "ने", "न्द्र"}));
  TEST_CHECK(greetingClusters("").empty());

  // Runs: Devanagari gets its own face; spaces, digits, punctuation and emoji go with the letters before them.
  using Runs = std::vector<GreetingRun>;
  const auto runs = [](std::string_view text) { return greetingRuns(greetingClusters(text)); };
  TEST_CHECK((runs("Hello") == Runs{{"Hello", false, 5}}));
  TEST_CHECK((runs("शुभ प्रभात") == Runs{{"शुभ प्रभात", true, 6}}));
  TEST_CHECK((runs("नमस्ते Amay!") == Runs{{"नमस्ते ", true, 4}, {"Amay!", false, 5}}));
  TEST_CHECK((runs("Hi नमस्ते, 2083") == Runs{{"Hi ", false, 3}, {"नमस्ते, 2083", true, 9}}));
  TEST_CHECK((runs("\"नमस्ते\" 🙏") == Runs{{"\"नमस्ते\" 🙏", true, 7}}));
  TEST_CHECK((runs("123") == Runs{{"123", false, 3}}));
  TEST_CHECK(runs("").empty());
  TEST_CHECK(greetingHasDevanagari("Hi नमस्ते") && !greetingHasDevanagari("Hello 123") && !greetingHasDevanagari(""));

  // Rise: English letter by letter, a Devanagari word whole.
  const auto pieces = [](std::string_view text) { return greetingPieces(greetingClusters(text)); };
  TEST_CHECK((pieces("Hey") == std::vector<int>{1, 1, 1}));
  TEST_CHECK((pieces("शुभ प्रभात!") == std::vector<int>{2, 0, 1, 4, 0, 0, 0}));
  TEST_CHECK((pieces("Hi आमा") == std::vector<int>{1, 1, 1, 2, 0}));
  TEST_CHECK((pieces("आमा Hi") == std::vector<int>{2, 0, 1, 1, 1}));

  // Markup: the language is always named, the text is escaped, and the eyelash ra takes the form every font draws.
  TEST_CHECK(greetingDevanagariMarkup("आमा & <बा>", "ne") == "<span lang=\"ne\">आमा &amp; &lt;बा&gt;</span>");
  TEST_CHECK(greetingDevanagariMarkup("गर्\u200Dयो", "hi") == "<span lang=\"hi\">ग\u0931\u094Dयो</span>");

  // Every greeting font has a Devanagari face of its own.
  for (const GreetingFont& font : greetingFonts()) {
    TEST_CHECK(!font.devanagari.family.empty() && !font.devanagari.file.empty() && !font.devanagari.language.empty());
    TEST_CHECK(font.devanagari.size >= 48.0F && font.devanagari.size <= 84.0F);
    for (const GreetingFont& other : greetingFonts()) {
      TEST_CHECK(&other == &font || other.devanagari.file != font.devanagari.file);
    }
  }

  // Clean: no line breaks or controls, trimmed, at most 24 characters.
  TEST_CHECK(greetingTextClean("  Hello\n there\t ") == "Hello there");
  TEST_CHECK(greetingTextClean("   ").empty());
  TEST_CHECK(greetingTextClean(std::string(30, 'a')) == std::string(24, 'a'));
  TEST_CHECK(greetingTextClean("Welcome back, Amay") == "Welcome back, Amay");
  TEST_CHECK(greetingClusters(greetingTextClean(std::string(40, 'x') + "\u0928\u092E")).size() == 24);
  TEST_CHECK(
      greetingTextClean(
          "ab\xff"
          "cd"
      )
      == "abcd"
  );

  // Names.
  TEST_CHECK(greetingFontById("flowing").family == "Sacramento");
  TEST_CHECK(greetingFontById("nope").id == greetingFonts().front().id);
  TEST_CHECK(greetingFonts().size() == 7);
  TEST_CHECK(greetingAnimationFromName("type") == GreetingAnimation::Type);
  TEST_CHECK(greetingAnimationFromName("nope") == GreetingAnimation::Write);
  TEST_CHECK(greetingAnimationNames().size() == 5);
  for (const std::string_view name : greetingAnimationNames()) {
    TEST_CHECK(name == "write" || greetingAnimationFromName(name) != GreetingAnimation::Write);
  }

  // Every play starts hidden and ends at rest.
  for (const std::string_view name : greetingAnimationNames()) {
    const GreetingAnimation a = greetingAnimationFromName(name);
    const float total = greetingDurationMs(a, 5);
    TEST_CHECK(total >= 1700.0F && total <= 3300.0F);
    const GreetingFrame start = greetingFrameAt(a, 0.0F, 5);
    TEST_CHECK(start.fill < 0.05F || start.reveal < 0.05F || start.perCluster);
    const GreetingFrame end = greetingFrameAt(a, total, 5);
    TEST_CHECK(near(end.fill, 1.0F) && near(end.reveal, 1.0F) && near(end.scale, 1.0F) && end.shown == -1);
    TEST_CHECK(near(end.outline, 0.0F) && near(end.ghost, 0.0F) && near(end.bandAlpha, 0.0F) && !end.perCluster);
  }

  // Write: the pen reveals left to right, outline first, ink last.
  {
    const GreetingFrame mid = greetingFrameAt(GreetingAnimation::Write, 1400.0F, 5);
    TEST_CHECK(mid.reveal > 0.3F && mid.reveal < 0.7F && near(mid.fill, 0.0F) && near(mid.outline, 1.0F));
    const GreetingFrame late = greetingFrameAt(GreetingAnimation::Write, 2900.0F, 5);
    TEST_CHECK(near(late.reveal, 1.0F) && late.fill > 0.5F && late.outline < 0.5F);
  }
  // Type: whole clusters, in order.
  {
    TEST_CHECK(greetingFrameAt(GreetingAnimation::Type, 100.0F, 5).shown == 0);
    TEST_CHECK(greetingFrameAt(GreetingAnimation::Type, 260.0F, 5).shown == 1);
    TEST_CHECK(greetingFrameAt(GreetingAnimation::Type, 900.0F, 5).shown == 5);
    TEST_CHECK(near(greetingFrameAt(GreetingAnimation::Type, 1000.0F, 5).caret, 1.0F));
  }
  // Rise: later clusters start later and all land.
  {
    const GreetingCluster first = greetingClusterAt(300.0F, 0);
    const GreetingCluster third = greetingClusterAt(300.0F, 2);
    TEST_CHECK(first.alpha > third.alpha && first.drop < third.drop);
    TEST_CHECK(near(greetingClusterAt(5000.0F, 4).alpha, 1.0F) && near(greetingClusterAt(5000.0F, 4).drop, 0.0F));
  }
  // Blur in settles from large and soft.
  {
    const GreetingFrame early = greetingFrameAt(GreetingAnimation::Blur, 100.0F, 5);
    TEST_CHECK(early.scale > 1.05F && early.spread > 0.03F && early.fill < 0.5F);
  }
  // Shimmer: the band crosses the line once.
  {
    const GreetingFrame a = greetingFrameAt(GreetingAnimation::Shimmer, 1200.0F, 5);
    const GreetingFrame b = greetingFrameAt(GreetingAnimation::Shimmer, 2400.0F, 5);
    TEST_CHECK(a.band < b.band && a.bandAlpha > 0.0F);
  }
  return 0;
}
