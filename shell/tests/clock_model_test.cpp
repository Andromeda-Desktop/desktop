#include "shell/desktop/clock_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "tokens/desktop_clock.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace {

  using desktop_clock::Material;
  using desktop_clock::Settings;
  using desktop_clock::SettingsMap;
  using namespace std::chrono;

  using Lines = std::vector<std::string>;

  // 23 December 2026 is a Wednesday.
  system_clock::time_point at(int hour, int minute) {
    return sys_days{2026y / December / 23d} + hours(hour) + minutes(minute);
  }

  void useZone(const char* zone) {
    ::setenv("TZ", zone, 1);
    ::tzset();
  }

  void checkHours() {
    const Settings settings;
    TEST_CHECK(desktop_clock::stateAt(settings, at(9, 5), true, true).time == "09:05");
    TEST_CHECK(desktop_clock::stateAt(settings, at(9, 5), false, true).time == "9:05");
    TEST_CHECK(desktop_clock::stateAt(settings, at(21, 40), false, true).time == "9:40");
    TEST_CHECK(desktop_clock::stateAt(settings, at(12, 0), true, true).time == "12:00");
    TEST_CHECK(desktop_clock::stateAt(settings, at(12, 0), false, true).time == "12:00");
    TEST_CHECK(desktop_clock::stateAt(settings, at(0, 0), true, true).time == "00:00");
    TEST_CHECK(desktop_clock::stateAt(settings, at(0, 0), false, true).time == "12:00");
    TEST_CHECK(desktop_clock::stateAt(settings, at(9, 5), true, true).date == "Wednesday 23 December");
    // Midnight turns the date with the time.
    const ClockState before = desktop_clock::stateAt(settings, at(23, 59), true, true);
    const ClockState after = desktop_clock::stateAt(settings, at(24, 0), true, true);
    TEST_CHECK(before.time == "23:59" && before.date == "Wednesday 23 December");
    TEST_CHECK(after.time == "00:00" && after.date == "Thursday 24 December");
  }

  void checkDaylightSaving() {
    Settings settings;
    settings.timezone = "Europe/Berlin";
    const auto spring = sys_days{2026y / March / 29d};
    TEST_CHECK(desktop_clock::stateAt(settings, spring + minutes(59), true, true).time == "01:59");
    TEST_CHECK(desktop_clock::stateAt(settings, spring + hours(1), true, true).time == "03:00");
    const auto autumn = sys_days{2026y / October / 25d};
    TEST_CHECK(desktop_clock::stateAt(settings, autumn + minutes(59), true, true).time == "02:59");
    TEST_CHECK(desktop_clock::stateAt(settings, autumn + hours(1), true, true).time == "02:00");

    useZone("Europe/Berlin");
    TEST_CHECK(desktop_clock::stateAt(Settings{}, spring + hours(1), true, true).time == "03:00");
    useZone("UTC");
  }

  void checkLines() {
    Settings settings;
    TEST_CHECK(desktop_clock::stateAt(settings, at(9, 5), true, true).clockLines == Lines{"09:05"});
    settings.stacked = true;
    TEST_CHECK((desktop_clock::stateAt(settings, at(9, 5), true, true).clockLines == Lines{"09", "05"}));
    TEST_CHECK((desktop_clock::stateAt(settings, at(9, 5), false, true).clockLines == Lines{"9", "05"}));

    settings.face = "devanagari";
    const ClockState script = desktop_clock::stateAt(settings, at(9, 5), true, true);
    TEST_CHECK((script.clockLines == Lines{"०९", "०५"}));
    TEST_CHECK(script.time == "०९:०५");
    // The date stays in the desktop's language.
    TEST_CHECK(script.date == "Wednesday 23 December");
  }

  void checkMaterialAndDate() {
    Settings settings;
    TEST_CHECK(desktop_clock::stateAt(settings, at(9, 5), true, true).clockGlass);
    // Where glass is not wanted, as under Reduce Transparency, the digits are solid.
    const ClockState solid = desktop_clock::stateAt(settings, at(9, 5), true, false);
    TEST_CHECK(!solid.clockGlass && !solid.clockTint);
    settings.material = Material::Tint;
    const ClockState tint = desktop_clock::stateAt(settings, at(9, 5), true, true);
    TEST_CHECK(tint.clockTint && !tint.clockGlass);
    settings.material = Material::Solid;
    const ClockState plain = desktop_clock::stateAt(settings, at(9, 5), true, true);
    TEST_CHECK(!plain.clockTint && !plain.clockGlass);

    settings.date = false;
    TEST_CHECK(desktop_clock::stateAt(settings, at(9, 5), true, true).date.empty());
    TEST_CHECK(desktop_clock::spokenText(settings, at(9, 5), true) == "09:05, Wednesday 23 December");
    settings.stacked = true;
    TEST_CHECK(desktop_clock::spokenText(settings, at(9, 5), false) == "9:05, Wednesday 23 December");
  }

  void checkSavedSettings() {
    TEST_CHECK(desktop_clock::settingsFrom({}) == Settings{});
    TEST_CHECK(desktop_clock::drawsClock({}));
    TEST_CHECK(desktop_clock::drawsClock({{"clock_style", std::string("digital")}}));
    TEST_CHECK(!desktop_clock::drawsClock({{"clock_style", std::string("analog")}}));
    TEST_CHECK(!desktop_clock::drawsClock({{"clock_style", std::string("word-grid")}}));

    const Settings read = desktop_clock::settingsFrom(
        {{"face", std::string("serif")},
         {"size", std::int64_t{96}},
         {"material", std::string("tint")},
         {"frost", std::int64_t{40}},
         {"stacked", true},
         {"behind", false},
         {"date", false}}
    );
    TEST_CHECK(read.face == "serif" && read.size == 96.0F && read.material == Material::Tint && read.frost == 40);
    TEST_CHECK(desktop_clock::settingsFrom({}).frost == 0 && desktop_clock::settingsFrom({{"frost", std::int64_t{400}}}).frost == 100);
    TEST_CHECK(read.stacked && !read.behind && !read.date);

    const Settings hostile = desktop_clock::settingsFrom(
        {{"face", std::string("gone")}, {"size", 1.0e9}, {"weight", std::int64_t{-5}}, {"material", 3.0}}
    );
    TEST_CHECK(hostile.face == "light" && hostile.size == Tokens::componentDesktopClockSizeMax);
    TEST_CHECK(hostile.weight == 0 && hostile.material == Material::Glass);

    // The old default format says nothing of its own: the desktop's 12 or 24 hours apply.
    const Settings old = desktop_clock::settingsFrom({{"format", std::string("{:%H:%M}")}});
    TEST_CHECK(desktop_clock::stateAt(old, at(21, 40), false, true).time == "9:40");
    const Settings dotted = desktop_clock::settingsFrom({{"format", std::string("{:%H.%M}")}});
    TEST_CHECK(desktop_clock::stateAt(dotted, at(21, 40), false, true).time == "21.40");
    const Settings seconds = desktop_clock::settingsFrom({{"format", std::string("{:%H:%M:%S}")}});
    TEST_CHECK(desktop_clock::stateAt(seconds, at(21, 40), true, true).time == "21:40");
    // Formats with letters use the system font with no clock-face axes.
    const Settings ampm = desktop_clock::settingsFrom({{"face", std::string("soft")}, {"format", std::string("{:%-I:%M %p}")}});
    const ClockState ampmState = desktop_clock::stateAt(ampm, at(21, 40), false, true);
    TEST_CHECK(ampmState.clockFamily.empty() && ampmState.clockVariations.empty() && ampmState.clockWeight == 900);
    const Settings day = desktop_clock::settingsFrom({{"face", std::string("slim")}, {"format", std::string("{:%a %H:%M}")}});
    const ClockState dayState = desktop_clock::stateAt(day, at(9, 5), true, true);
    TEST_CHECK(dayState.clockFamily.empty() && dayState.clockVariations.empty());
    // Devanagari digits stay on the Devanagari clock face.
    const Settings deva = desktop_clock::settingsFrom({{"face", std::string("devanagari")}});
    const ClockState devaState = desktop_clock::stateAt(deva, at(9, 5), true, true);
    TEST_CHECK(!devaState.clockFamily.empty() && !devaState.clockVariations.empty());
  }

  // The user's own text: its fonts by script, its limits, and nothing of the time.
  void checkWords() {
    using desktop_clock::kWordsType;
    TEST_CHECK(desktop_clock::drawn(kWordsType, {}) && desktop_clock::drawn(desktop_clock::kClockType, {}));
    TEST_CHECK(!desktop_clock::drawn("label", {}));
    TEST_CHECK(desktop_clock::settingsFrom(desktop_clock::kClockType, {}) == Settings{});
    TEST_CHECK(desktop_clock::hasDevanagari("Hi नमस्ते") && !desktop_clock::hasDevanagari("Hi ö ਕ"));

    const Settings read = desktop_clock::settingsFrom(
        kWordsType, {{"text", std::string("Stay\ncurious")}, {"face", std::string("brush")}, {"spacing", std::int64_t{99}},
                     {"tilt", std::int64_t{-90}}, {"size", 5.0}, {"stacked", true}}
    );
    TEST_CHECK(read.words && read.face == "brush" && !read.stacked && !read.date);
    TEST_CHECK(read.spacing == desktop_clock::kSpacingMax && read.tilt == -desktop_clock::kTiltMax);
    TEST_CHECK(read.size == Tokens::componentDesktopClockWordsMin);
    const ClockState state = desktop_clock::stateAt(read, at(9, 5), true, true);
    TEST_CHECK(state.clockWords && state.clockLines == (std::vector<std::string>{"Stay", "curious"}));
    TEST_CHECK(state == desktop_clock::stateAt(read, at(21, 40), true, true));
    TEST_CHECK(desktop_clock::spokenText(read, at(9, 5), true) == "Stay curious");

    const auto textAt = [](const std::string& text) {
      return desktop_clock::settingsFrom(kWordsType, {{"text", text}}).text;
    };
    const auto prefix = std::string(397, 'a');
    TEST_CHECK(textAt(prefix + "कि") == prefix);
    TEST_CHECK(textAt(prefix + "क्षि") == prefix);
    TEST_CHECK(textAt(std::string(394, 'a') + "कि") == std::string(394, 'a') + "कि");
    TEST_CHECK(textAt(std::string(399, 'a') + "e\xcc\x81") == std::string(399, 'a'));
    TEST_CHECK(textAt(std::string(396, 'a') + "👩‍💻") == std::string(396, 'a'));
    TEST_CHECK(textAt(std::string(396, 'a') + "🇳🇵") == std::string(396, 'a'));
    TEST_CHECK(textAt(std::string(400, 'a') + "b") == std::string(400, 'a'));
    TEST_CHECK(textAt(std::string(500, '\x80')).empty());
    TEST_CHECK(textAt(std::string("abc\0x", 5)) == "abc");
    TEST_CHECK(textAt(std::string(1000000, 'a')) == std::string(400, 'a'));
    TEST_CHECK(textAt("नमस्ते Hello") == "नमस्ते Hello");

    // Nepali words get a font that writes them, and keep one that does.
    const auto faceFor = [](const char* face, const char* text) {
      return desktop_clock::settingsFrom(kWordsType, {{"text", std::string(text)}, {"face", std::string(face)}}).face;
    };
    TEST_CHECK(desktop_clock::wordFace(faceFor("brush", "नमस्ते"), "नमस्ते").devanagari);
    TEST_CHECK(faceFor("tillana", "नमस्ते") == "tillana" && faceFor("gone", "Hello") == "poster");
    int nepali = 0;
    for (const desktop_clock::Face& face : desktop_clock::wordFaces()) {
      nepali += desktop_clock::writes(face, "नमस्ते") ? 1 : 0;
      TEST_CHECK(desktop_clock::writes(face, "Hello") != desktop_clock::writes(face, "नमस्ते"));
      TEST_CHECK(!face.strokes.empty() && face.weight >= face.weightMin && face.weight <= face.weightMax);
    }
    TEST_CHECK(nepali >= 5);

    // A very long one ends between two letters, and three lines are shown.
    std::string endless;
    for (int i = 0; i < 300; ++i) {
      endless += "न";
    }
    const std::string kept = desktop_clock::settingsFrom(kWordsType, {{"text", endless}}).text;
    TEST_CHECK(!kept.empty() && kept.size() < endless.size() && kept.size() % 3 == 0);
    const Settings lines = desktop_clock::settingsFrom(kWordsType, {{"text", std::string("a\nb\nc\nd")}});
    TEST_CHECK(desktop_clock::stateAt(lines, at(9, 5), true, true).clockLines.size() == 3);
  }

  void checkOldBoxes() {
    TEST_CHECK(desktop_clock::sizeFromBox(0.0F, 0.0F, 1.0F) == Tokens::componentDesktopClockSizeMin);
    TEST_CHECK(std::round(desktop_clock::sizeFromBox(400.0F, 100.0F, 1.0F)) == 60.0F);
    TEST_CHECK(std::round(desktop_clock::sizeFromBox(400.0F, 300.0F, 1.0F)) == 100.0F);
    TEST_CHECK(std::round(desktop_clock::sizeFromBox(400.0F, 300.0F, 2.0F)) == 50.0F);
    TEST_CHECK(desktop_clock::sizeFromBox(4.0e6F, 3.0e6F, 1.0F) == Tokens::componentDesktopClockSizeMax);
  }

  void checkNextMinute() {
    const auto minute = at(9, 5);
    TEST_CHECK(desktop_clock::untilNextMinute(minute) == milliseconds(60000));
    TEST_CHECK(desktop_clock::untilNextMinute(minute + milliseconds(30500)) == milliseconds(29500));
    TEST_CHECK(desktop_clock::untilNextMinute(minute + milliseconds(59999)) == milliseconds(1));
  }

  void checkThinStrokes() {
    for (const desktop_clock::Face& face : desktop_clock::faces()) {
      for (const int weight : {face.weightMin, face.weight, face.weightMax}) {
        for (const float height : {40.0F, 64.0F, 96.0F, 320.0F}) {
          Settings settings;
          settings.face = face.id;
          settings.weight = weight;
          const float stroke = desktop_clock::thinnestStroke(settings) * height;
          const float grow = desktop_clock::strokeGrow(settings, height);
          TEST_CHECK(stroke > 0.0F);
          // At least 5 px as drawn, and no heavier than that where the face was thinner.
          TEST_CHECK(stroke + 2.0F * grow >= 5.0F - 0.001F);
          TEST_CHECK(grow == 0.0F || std::abs(stroke + 2.0F * grow - 5.0F) < 0.001F);
          // The saved weight is the drawn one.
          TEST_CHECK(desktop_clock::stateAt(settings, at(9, 5), true, true).clockWeight == weight);
        }
      }
    }
    Settings bold;
    bold.face = "bold";
    TEST_CHECK(desktop_clock::strokeGrow(bold, 212.0F) == 0.0F);
    Settings thin;
    thin.weight = 100;
    TEST_CHECK(desktop_clock::strokeGrow(thin, 64.0F) > 1.0F);
  }

} // namespace

TEST_MAIN(clock_model) {
  useZone("UTC");
  checkHours();
  checkDaylightSaving();
  checkLines();
  checkMaterialAndDate();
  checkSavedSettings();
  checkWords();
  checkOldBoxes();
  checkNextMinute();
  checkThinStrokes();
  return 0;
}
