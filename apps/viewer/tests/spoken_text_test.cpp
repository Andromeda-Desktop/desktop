#include "spoken_text.h"

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace viewer;
using namespace viewer::spoken;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "failed: %s\n", what);
      std::exit(1);
    }
  }

  struct Bytes {
    std::vector<std::uint8_t> all;
    void put(std::uint32_t v) {
      const auto raw = std::bit_cast<std::array<std::uint8_t, 4>>(v);
      all.insert(all.end(), raw.begin(), raw.end());
    }
    // Words of one row, 10 points high, each as wide as its bytes.
    void text(std::uint32_t after, const std::string& said, float y) {
      std::vector<std::pair<std::uint32_t, std::uint32_t>> words;
      for (std::uint32_t at = 0; at < said.size();) {
        const auto end = static_cast<std::uint32_t>(std::min(said.find(' ', at), said.size()));
        words.emplace_back(at, end);
        at = end + 1;
      }
      put(after);
      put(static_cast<std::uint32_t>(said.size()));
      put(static_cast<std::uint32_t>(words.size()));
      all.insert(all.end(), said.begin(), said.end());
      for (const auto& [start, end] : words) {
        put(start);
        put(end);
        for (const float v : {static_cast<float>(start), y, static_cast<float>(end), y + 10.0F}) {
          put(std::bit_cast<std::uint32_t>(v));
        }
      }
    }
  };

  void testReading() {
    Bytes b;
    b.text(0, "The reading room is open.", 20.0F);
    b.text(1, "Late", 40.0F);
    const auto texts = read(b.all, 2, 3);
    check(texts && texts->size() == 2 && (*texts)[1].after == After::Cell, "two texts");
    check((*texts)[0].words.size() == 5 && (*texts)[0].words[1].page == 3 && (*texts)[0].words[1].start == 4, "their words");
    for (std::size_t cut = 0; cut < b.all.size(); ++cut) {
      check(!read(std::span(b.all).first(cut), 2, 3), "a part of the answer is none");
    }
    Bytes odd;
    odd.text(7, "A", 0.0F);
    check(!read(odd.all, 1, 0), "an unknown kind");
    Bytes far;
    far.text(0, "Asha", 0.0F);
    far.all[16 + 4] = 99; // the word ends behind the text
    check(!read(far.all, 1, 0), "a word outside its text");
  }

  void testLong() {
    std::string all;
    while (all.size() < 2 * kLongest + 100) {
      all += "पुस्तक ";
    }
    all.pop_back();
    Bytes b;
    b.text(0, all, 0.0F);
    const auto texts = read(b.all, 1, 0);
    check(texts && texts->size() == 3, "a long text is cut");
    std::string joined;
    std::size_t words = 0;
    for (const Text& text : *texts) {
      check(text.text.size() <= kLongest, "each is short enough");
      joined += text.text;
      words += text.words.size();
      for (const Word& word : text.words) {
        check(text.text.substr(word.start, word.end - word.start) == "पुस्तक", "the words are whole and in their place");
      }
    }
    check(joined == all && (words * 19 == all.size() + 1), "nothing is lost");
  }

  void testLanguage() {
    check(language("The reading room") == "en" && language("Straße") == "en", "Latin letters");
    check(language("12.5 % (3)").empty() && language("").empty(), "no letters");
    check(language("यो पुस्तकालय बिहान दस बजे खुल्छ र साँझ बन्द हुन्छ।") == "ne", "Nepali");
    check(language("यह पुस्तकालय सुबह दस बजे खुलता है और शाम को बंद होता है।") == "hi", "Hindi");
    check(language("पुस्तकालय") == "ne", "a word that both have");
    check(language("المكتبة مفتوحة") == "ar" && language("図書館は開いています") == "ja" && language("图书馆") == "zh", "others");
    check(language("ગુજરાતી") == "gu" && language("తెలుగు") == "te" && language("한국어") == "ko", "more letters");
    check(language("Asha राईले पुस्तक ल्याइन्") == "ne", "most of it");
  }

  void testGoesOn() {
    check(goesOn("The room is open from", "ten in the morning."), "a sentence goes on");
    check(!goesOn("It is open.", "ten"), "one that ended");
    check(!goesOn("The room", "Another heading"), "a capital begins a new one");
    check(!goesOn("in the year", "2024"), "a number may be a list");
    check(goesOn("पुस्तकालय बिहान", "दस बजे खुल्छ।"), "Nepali goes on");
    check(!goesOn("पुस्तकालय खुल्छ।", "यो ठूलो छ।"), "and ends with its own mark");
    check(!goesOn("", "a"), "nothing before it");
  }

  void testSentences() {
    const std::string text = "Asha came. Did she? \"Yes.\" At 3.30 they left.";
    check(sentenceStart(text, 5) == 0, "the first");
    check(sentenceStart(text, 11) == 11 && sentenceStart(text, 15) == 11, "the second");
    check(sentenceStart(text, text.find("30")) == text.find("At"), "a point in a number ends nothing");
    check(sentenceStart(text, text.size()) == text.find("At"), "from the end");
    const std::string nepali = "यो ठूलो छ। त्यो सानो छ।";
    check(sentenceStart(nepali, nepali.size()) == nepali.find("त्यो"), "a danda");
  }

  void testPiece() {
    Bytes b;
    b.text(0, "One two", 0.0F);
    b.text(1, "three", 0.0F);
    b.text(0, "Four", 20.0F);
    const auto texts = read(b.all, 3, 0);
    Piece piece;
    piece.add((*texts)[0], false);
    piece.add((*texts)[1], false);
    piece.add((*texts)[2], false);
    piece.add((*texts)[1], true);
    check(piece.text == "One two, three\n\nFour three", "how they are joined");
    for (const Word& word : piece.words) {
      check(piece.text[word.start] != ' ' && (word.end == piece.text.size() || !std::isalpha(static_cast<unsigned char>(piece.text[word.end]))), "words keep their place");
    }
    check(piece.between(4, 14).size() == 2 && piece.between(4, 14).front().start == 4, "the words between");
    check(piece.between(3, 3).empty() && piece.between(500, 600).empty(), "none");
    check(lines(piece.between(0, 8)).size() == 1, "one line");
    check(lines(piece.words).size() == 3, "one for each line");
  }

  void testPlaces() {
    Bytes b;
    b.text(0, "One two", 0.0F);
    b.text(0, "Three four", 20.0F);
    const auto texts = read(b.all, 2, 0);
    const auto at = nearest(*texts, 7.0F, 24.0F);
    check(at && at->text == 1 && at->at == 6, "the word there");
    check(nearest(*texts, 900.0F, 5.0F)->text == 0, "beside its line");
    check(!nearest({}, 0.0F, 0.0F), "no words");
    check(below(*texts, 12.0F)->text == 1 && !below(*texts, 40.0F), "the first one below");
  }
} // namespace

int main() {
  testReading();
  testLong();
  testLanguage();
  testGoesOn();
  testSentences();
  testPiece();
  testPlaces();
  return 0;
}
