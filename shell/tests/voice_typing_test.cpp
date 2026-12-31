#include "speech/voice_typing.h"

#include "fake_speech_client.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <string>
#include <vector>

using namespace std::chrono_literals;
using Field = VoiceTyping::Field;

namespace {

  struct Harness {
    FakeSpeechClient client;
    std::vector<std::string> field; // the dictate requests
    std::vector<VoiceTyping::Notice> notices;
    VoiceTyping::Clock::time_point now{1h};
    bool compositor = true;
    VoiceTyping typing{
        client,
        {
            .start = [this] {
              if (compositor) {
                field.emplace_back("start");
              }
              return compositor;
            },
            .preedit = [this](const std::string& text) { field.push_back("preedit " + text); },
            .commit = [this](const std::string& text) { field.push_back("commit " + text); },
            .end = [this] { field.emplace_back("end"); },
            .language = [] { return std::string("de"); },
            .notice = [this](VoiceTyping::Notice notice) { notices.push_back(notice); },
            .changed = [] {},
            .levelChanged = [] {},
            .now = [this] { return now; },
            .wake = [](auto /*delay*/) {},
        }
    };

    std::uint32_t start(Field where) {
      typing.toggle();
      typing.onField(where);
      return client.accept(client.listens.back());
    }
    SpeechClient::Session& session() { return client.listens.back().session; }
    bool stopped(std::uint32_t id) const {
      return typing.state() == VoiceTyping::State::Idle && client.count("stop " + std::to_string(id)) == 1;
    }
  };

  void typesWhatIsHeard() {
    Harness h;
    const std::uint32_t id = h.start(Field::Ready);
    TEST_CHECK(h.client.listens.back().source == "microphone");
    TEST_CHECK(h.client.listens.back().language == "de");
    h.session().heard("hel", false);
    h.session().heard("Hello", true);
    h.session().heard(" wor", false);
    // The shortcut keeps the words that show.
    h.typing.toggle();
    TEST_CHECK((h.field == std::vector<std::string>{
                    "start", "preedit hel", "commit Hello", "preedit  wor", "commit  wor", "end"
                }));
    TEST_CHECK(h.stopped(id));
  }

  void onlyFieldsThatTakeWords() {
    for (const Field where : {Field::NoField, Field::Protected, Field::Composing}) {
      Harness h;
      h.start(where);
      h.session().heard("secret", false);
      h.session().heard("secret", true);
      h.session().heard("more", false);
      h.typing.toggle();
      TEST_CHECK((h.field == std::vector<std::string>{"start", "end"}));
    }
    Harness keys;
    keys.start(Field::KeysOnly);
    keys.session().heard("hel", false);
    keys.session().heard("hello", true);
    keys.session().heard(" wor", false);
    keys.typing.toggle();
    TEST_CHECK((keys.field == std::vector<std::string>{"start", "commit hello", "end"}));
  }

  void longTextGoesInRequestsOfWholeCharacters() {
    Harness h;
    h.start(Field::Ready);
    std::string text = "a";
    while (text.size() < 9000) {
      text += "ü";
    }
    h.session().heard(text, false);
    const std::string preedit = h.field.back().substr(std::string("preedit ").size());
    TEST_CHECK(preedit.size() <= VoiceTyping::kRequestBytes && text.ends_with(preedit));
    TEST_CHECK(preedit.starts_with("ü"));
    h.field.clear();
    h.session().heard(text, true);
    std::string typed;
    for (const std::string& request : h.field) {
      TEST_CHECK(request.starts_with("commit "));
      const std::string piece = request.substr(std::string("commit ").size());
      TEST_CHECK(piece.size() <= VoiceTyping::kRequestBytes);
      TEST_CHECK(piece.size() % 2 == (typed.empty() ? 1U : 0U));
      typed += piece;
    }
    TEST_CHECK(typed == text);

    // Between words where there are spaces.
    std::string words;
    while (words.size() < 9000) {
      words += "word ";
    }
    h.field.clear();
    h.session().heard(words, true);
    std::string joined;
    for (const std::string& request : h.field) {
      const std::string piece = request.substr(std::string("commit ").size());
      TEST_CHECK(piece.size() <= VoiceTyping::kRequestBytes && piece.ends_with(' '));
      joined += piece;
    }
    TEST_CHECK(joined == words);
  }

  void noFieldIsNotToldWhileTheStartSettles() {
    Harness h;
    h.start(Field::NoField);
    TEST_CHECK(h.typing.field() != Field::NoField);
    h.now += 200ms;
    h.typing.tick();
    TEST_CHECK(h.typing.field() == Field::NoField);
    h.typing.onField(Field::Ready);
    TEST_CHECK(h.typing.field() == Field::Ready);
  }

  void wordsSaidBeforeAMoveStayOutOfTheNewField() {
    Harness h;
    h.start(Field::Ready);
    h.session().heard("Dear Jo", false);
    h.typing.onField(Field::Ready); // another field
    h.session().heard("Dear Jonas thank", false);
    h.session().heard("Dear Jonas thank you", true);
    h.session().heard(" fine", false);
    // The half-said word stays behind, the space before the next one comes along.
    TEST_CHECK((h.field == std::vector<std::string>{
                    "start", "preedit Dear Jo", "preedit  thank", "commit  thank you", "preedit  fine"
                }));

    Harness rewritten;
    rewritten.start(Field::Ready);
    rewritten.session().heard("their going", false);
    rewritten.typing.onField(Field::Ready);
    rewritten.session().heard("they're going home", true);
    TEST_CHECK(rewritten.field.back() == "commit  home");

    Harness onlySpaces;
    onlySpaces.start(Field::Ready);
    onlySpaces.session().heard("well then", false);
    onlySpaces.typing.onField(Field::Ready);
    onlySpaces.session().heard("well then  ", true);
    TEST_CHECK((onlySpaces.field == std::vector<std::string>{"start", "preedit well then"}));

    Harness through; // over a moment without a field
    through.start(Field::Ready);
    through.session().heard("one two", false);
    through.typing.onField(Field::NoField);
    through.typing.onField(Field::Ready);
    through.session().heard("one two three", false);
    TEST_CHECK(through.field.back() == "preedit  three");

    Harness stopped;
    stopped.start(Field::Ready);
    stopped.session().heard("half a sentence", false);
    stopped.typing.onField(Field::Ready);
    stopped.typing.toggle();
    TEST_CHECK((stopped.field == std::vector<std::string>{"start", "preedit half a sentence", "end"}));

    Harness unspacedWords;
    unspacedWords.start(Field::Ready);
    unspacedWords.session().heard("今日は", false);
    unspacedWords.typing.onField(Field::Ready);
    unspacedWords.session().heard("今日はいい天気", true);
    TEST_CHECK(unspacedWords.field.back() == "commit いい天気");
  }

  void anInputMethodsPreeditIsNoMove() {
    Harness h;
    h.start(Field::Ready);
    h.session().heard("so far", false);
    h.typing.onField(Field::Composing);
    h.typing.onField(Field::Ready);
    h.session().heard("so far so good", true);
    TEST_CHECK(h.field.back() == "commit so far so good");

    Harness late; // the compositor learns of the field just after the start
    late.start(Field::NoField);
    late.session().heard("hello", false);
    late.typing.onField(Field::Ready);
    late.session().heard("hello there", true);
    TEST_CHECK(late.field.back() == "commit hello there");
  }

  void silenceEndsIt() {
    Harness h;
    const std::uint32_t id = h.start(Field::Ready);
    h.now += 9s;
    h.session().heard("still here", false);
    h.now += 9s;
    h.typing.tick();
    TEST_CHECK(h.typing.state() == VoiceTyping::State::Listening);
    h.now += 1s;
    h.typing.tick();
    TEST_CHECK(h.stopped(id));
    TEST_CHECK(h.field.back() == "end");
    TEST_CHECK(h.field[h.field.size() - 2] == "commit still here");
  }

  void theCompositorEndsIt() {
    Harness h;
    const std::uint32_t id = h.start(Field::Ready);
    h.typing.onField(Field::Off);
    TEST_CHECK(h.stopped(id));
    TEST_CHECK((h.field == std::vector<std::string>{"start"}));
  }

  void anOldAnswerLeavesTheNextOneRunning() {
    Harness h;
    h.start(Field::Ready);
    h.typing.toggle();
    h.typing.toggle();
    h.typing.onField(Field::Off); // answers the first end
    TEST_CHECK(h.typing.state() == VoiceTyping::State::Starting);
    h.typing.onField(Field::Ready);
    h.typing.onField(Field::Off);
    TEST_CHECK(h.typing.state() == VoiceTyping::State::Idle);
  }

  void missingDyingAndNoLanguage() {
    {
      Harness h;
      h.compositor = false;
      h.typing.toggle();
      TEST_CHECK(h.client.listens.empty());
      TEST_CHECK(h.notices == std::vector{VoiceTyping::Notice::Unavailable});
    }
    {
      Harness h;
      h.typing.toggle();
      FakeSpeechClient::refuse(h.client.listens.back(), SpeechClient::Error::Unavailable);
      TEST_CHECK(h.typing.state() == VoiceTyping::State::Idle);
      TEST_CHECK(h.field.back() == "end");
      TEST_CHECK(h.notices == std::vector{VoiceTyping::Notice::Unavailable});
    }
    {
      Harness h;
      h.start(Field::Ready);
      h.session().ended(SpeechClient::EndReason::Unavailable);
      TEST_CHECK(h.typing.state() == VoiceTyping::State::Idle);
      TEST_CHECK(h.field.back() == "end");
      TEST_CHECK(h.notices == std::vector{VoiceTyping::Notice::Unavailable});
    }
    {
      Harness h;
      h.typing.toggle();
      FakeSpeechClient::refuse(h.client.listens.back(), SpeechClient::Error::NoModel);
      TEST_CHECK(h.typing.state() == VoiceTyping::State::NeedsLanguage);
      TEST_CHECK(h.field.back() == "end");
    }
    {
      Harness h;
      h.start(Field::Ready);
      h.session().ended(SpeechClient::EndReason::Replaced);
      TEST_CHECK(h.typing.state() == VoiceTyping::State::Idle);
      TEST_CHECK(h.notices.empty());
    }
  }

  void lockEndsItWithoutTyping() {
    Harness h;
    const std::uint32_t id = h.start(Field::Ready);
    h.session().heard("half a", false);
    h.typing.setLocked(true);
    TEST_CHECK(h.stopped(id));
    TEST_CHECK((h.field == std::vector<std::string>{"start", "preedit half a", "end"}));
    h.typing.toggle();
    TEST_CHECK(h.client.listens.size() == 1);
  }

  void cancelKeepsOnlyWhatIsFinal() {
    Harness h;
    const std::uint32_t id = h.start(Field::Ready);
    h.session().heard("Hello", true);
    h.session().heard(" half", false);
    h.typing.cancel();
    TEST_CHECK(h.stopped(id));
    TEST_CHECK((h.field == std::vector<std::string>{"start", "commit Hello", "preedit  half", "end"}));
  }

} // namespace

TEST_MAIN(voice_typing) {
  cancelKeepsOnlyWhatIsFinal();
  typesWhatIsHeard();
  onlyFieldsThatTakeWords();
  longTextGoesInRequestsOfWholeCharacters();
  noFieldIsNotToldWhileTheStartSettles();
  wordsSaidBeforeAMoveStayOutOfTheNewField();
  anInputMethodsPreeditIsNoMove();
  silenceEndsIt();
  theCompositorEndsIt();
  anOldAnswerLeavesTheNextOneRunning();
  missingDyingAndNoLanguage();
  lockEndsItWithoutTyping();
  return 0;
}
