#include "tool_finder.h"

#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <vector>

namespace viewer::tools {

  namespace {
    struct Words {
      std::string_view id;
      std::string_view words;
    };
    // `word.` and the name of a WordTool, what the Word bar has beside those, and the ids of the app's own commands.
    constexpr std::array kWords{
        Words{"word.bold", "strong thick heavy fat dark मोटो गाढा बोल्ड"},
        Words{"word.italic", "slanted leaning oblique emphasis छड्के ढल्केको इटालिक"},
        Words{"word.underline", "line under words तल धर्का रेखा अन्डरलाइन"},
        Words{"word.struck", "strike crossed out line through काट्ने काटिएको धर्का"},
        Words{"word.above", "raised small above power squared exponent माथि सानो घात सुपरस्क्रिप्ट"},
        Words{"word.below", "lowered small below formula तल सानो सबस्क्रिप्ट"},
        Words{"word.larger", "grow bigger increase font size ठूलो बढाउने अक्षर"},
        Words{"word.smaller", "shrink decrease reduce font size सानो घटाउने अक्षर"},
        Words{"word.plain", "remove reset normal look formatting style सादा हटाउने ढाँचा"},
        Words{"word.left", "align बायाँ बाँया पङ्क्ति मिलाउने"},
        Words{"word.center", "middle align बीच बीचमा मिलाउने"},
        Words{"word.right", "align दायाँ दाँया मिलाउने"},
        Words{"word.justified", "justify both sides even edges block align दुवै छेउ बराबर मिलाउने"},
        Words{"word.in", "tab move right further paragraph भित्र सार्ने अनुच्छेद"},
        Words{"word.out", "outdent move left back paragraph बाहिर सार्ने अनुच्छेद"},
        Words{"word.font", "typeface letters change फन्ट अक्षर लिपि"},
        Words{"word.size", "font points pt big small height साइज आकार अक्षर"},
        Words{"word.color", "colour text letters ink red blue रङ रंग अक्षर"},
        Words{"word.marker", "highlighter marker background yellow mark हाइलाइट रङ चिन्ह"},
        Words{"word.lines", "line space gap between double single distance हरफ दूरी खाली ठाउँ"},
        Words{"word.style", "heading title body normal quote look शीर्षक शैली हेडिङ"},
        Words{"word.case", "capital upper lower large small letters caps ठूला साना अक्षर"},
        Words{"word.painter", "copy format look brush paint same ढाँचा सार्ने उस्तै"},
        Words{"edit.replace", "find change swap instead words everywhere साट्ने बदल्ने खोज"},
        Words{"word.symbol", "sign character special greek arrow currency math rupee चिन्ह प्रतीक रुपैयाँ"},
        Words{"word.date", "today time day calendar nepali bikram मिति आज समय"},
        Words{"word.page-break", "new page next start sheet insert नयाँ पाना पृष्ठ"},
        Words{"word.paste", "insert clipboard put टाँस्ने टाँस पेस्ट"},
        Words{"word.cut", "move clipboard remove काट्ने कट"},
        Words{"edit.copy", "duplicate clipboard प्रतिलिपि कपी"},
        Words{"edit.find", "search look text words खोज खोज्ने"},
        Words{"edit.select-all", "everything whole mark सबै छान्ने"},
        Words{"edit.undo", "back mistake revert reverse फिर्ता अन्डु"},
        Words{"edit.redo", "again repeat forward फेरि रिडु"},
        Words{"file.save", "keep store write सेभ सुरक्षित राख्ने"},
        Words{"file.save-copy", "as another export pdf duplicate convert अर्को प्रतिलिपि पिडिएफ"},
        Words{"file.print", "printer paper छाप्ने प्रिन्ट"},
        Words{"file.share", "send mail email link phone पठाउने साझा सेयर"},
        Words{"view.page-view", "paper color two side look कागज पाना"},
        Words{"view.two-pages", "side by spread book दुई पाना सँगै"},
        Words{"view.dark-paper", "night black eyes अँध्यारो कालो कागज"},
        Words{"view.read-aloud", "speak voice listen hear सुन्ने पढेर सुनाउने"},
        Words{"view.zoom-in", "bigger larger closer ठूलो देखाउने"},
        Words{"view.zoom-out", "smaller farther सानो देखाउने"},
        Words{"view.zoom-fit", "width whole fill window चौडाइ पूरा"},
        Words{"view.office", "ribbon toolbar every all tools menu अफिस सबै औजार"},
    };

    std::vector<std::string> split(std::string_view text) {
      const std::string folded = StringUtils::foldForSearch(text);
      std::vector<std::string> out;
      for (std::size_t at = 0; at < folded.size();) {
        const std::size_t end = std::min(folded.find_first_of(" -/,", at), folded.size());
        if (end > at) {
          out.push_back(folded.substr(at, end - at));
        }
        at = end + 1;
      }
      return out;
    }
  } // namespace

  std::string_view wordsFor(std::string_view id) {
    const auto* it = std::ranges::find(kWords, id, &Words::id);
    return it != kWords.end() ? it->words : std::string_view{};
  }

  double fits(std::string_view query, std::string_view name, std::string_view words) {
    const std::vector<std::string> asked = split(query);
    const std::vector<std::string> named = split(name);
    const std::vector<std::string> further = split(words);
    double sum = 0.0;
    for (const std::string& one : asked) {
      const auto begins = [&](const std::string& word) { return word.starts_with(one); };
      if (const auto it = std::ranges::find_if(named, begins); it != named.end()) {
        sum += it == named.begin() ? 4.0 : 3.0;
        sum += it->size() == one.size() ? 0.5 : 0.0;
      } else if (const auto other = std::ranges::find_if(further, begins); other != further.end()) {
        // The words stand in the order of how likely they are meant.
        sum += 2.0 - 0.5 * static_cast<double>(other - further.begin()) / static_cast<double>(further.size());
        sum += other->size() == one.size() ? 0.5 : 0.0;
      } else {
        return 0.0;
      }
    }
    return asked.empty() ? 0.0 : sum / static_cast<double>(asked.size());
  }

} // namespace viewer::tools
