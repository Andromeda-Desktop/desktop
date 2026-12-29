#include "assist/dictation.h"

#include "check.h"

#include <array>
#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>

using andromeda::Dictation;
using andromeda::DictationEdit;
using andromeda::DictationState;
using andromeda::DictationTarget;

namespace {

  constexpr uintptr_t kNotes = 1;
  constexpr uintptr_t kOther = 2;

  DictationTarget field(uintptr_t id) { return {.field = id, .surface = id, .textInput = true}; }

  // The text fields of the windows as their apps would show them.
  struct Fields {
    std::map<uintptr_t, std::string> preedit;
    std::string committed; // "1:hello " per commit
    std::string typed;

    void apply(const Dictation::Edits& edits) {
      for (const DictationEdit& edit : edits) {
        switch (edit.kind) {
        case DictationEdit::Kind::Preedit:
          preedit[edit.field] = edit.text;
          break;
        case DictationEdit::Kind::Commit:
          preedit[edit.field].clear();
          committed += std::to_string(edit.field) + ":" + edit.text + " ";
          break;
        case DictationEdit::Kind::Type:
          typed += edit.text;
          break;
        }
      }
    }
  };

} // namespace

ANDROMEDA_TEST(committedTextStaysAndThePreeditLeavesWithTheFocus) {
  Dictation dictation;
  Fields fields;
  fields.apply(dictation.start(field(kNotes)));
  CHECK(dictation.state() == DictationState::Ready);
  fields.apply(dictation.commit("hello"));
  fields.apply(dictation.preedit("wor"));
  CHECK_EQ(fields.preedit[kNotes], std::string("wor"));
  fields.apply(dictation.leave(kNotes));
  fields.apply(dictation.retarget(field(kOther)));
  CHECK_EQ(fields.preedit[kNotes], std::string());
  CHECK_EQ(fields.committed, std::string("1:hello "));
  CHECK(dictation.state() == DictationState::Ready);
  fields.apply(dictation.preedit("world"));
  CHECK_EQ(fields.preedit[kOther], std::string("world"));
  CHECK_EQ(fields.preedit[kNotes], std::string());
}

ANDROMEDA_TEST(theShellHearsOfEveryNewTargetOnce) {
  Dictation dictation;
  Fields fields;
  fields.apply(dictation.start(field(kNotes)));
  CHECK(dictation.announce());
  fields.apply(dictation.retarget(field(kNotes)));
  CHECK(!dictation.announce());

  // Another field in the same state, the old preedit already removed.
  fields.apply(dictation.preedit("wor"));
  fields.apply(dictation.retarget(field(kOther)));
  CHECK_EQ(fields.preedit[kNotes], std::string());
  CHECK(dictation.state() == DictationState::Ready);
  CHECK(dictation.announce());
  CHECK(!dictation.announce());

  // One text input moves with its client to another window.
  DictationTarget moved = field(kOther);
  moved.surface = kNotes;
  fields.apply(dictation.retarget(moved));
  CHECK(dictation.announce());

  // Windows without text input take keys; windows that take nothing are all the same.
  const auto window = [](uintptr_t surface, bool textInput) {
    return DictationTarget{.surface = surface, .textInput = textInput};
  };
  fields.apply(dictation.retarget(window(kNotes, false)));
  CHECK(dictation.announce());
  fields.apply(dictation.retarget(window(kOther, false)));
  CHECK(dictation.state() == DictationState::KeysOnly);
  CHECK(dictation.announce());
  fields.apply(dictation.retarget(window(kNotes, true)));
  CHECK(dictation.announce());
  fields.apply(dictation.retarget(window(kOther, true)));
  CHECK(!dictation.announce());

  // A second start is answered by the same state.
  fields.apply(dictation.start(window(kOther, true)));
  CHECK(dictation.announce());
}

ANDROMEDA_TEST(aPasswordFieldIsSentNothing) {
  Dictation dictation;
  Fields fields;
  DictationTarget secret = field(kNotes);
  secret.secret = true;
  fields.apply(dictation.start(secret));
  CHECK(dictation.state() == DictationState::Protected);
  fields.apply(dictation.preedit("hunter"));
  fields.apply(dictation.commit("hunter2"));
  CHECK(fields.preedit.empty());
  CHECK(fields.committed.empty());
  CHECK(fields.typed.empty());
}

ANDROMEDA_TEST(wordsWaitWhileTheInputMethodComposes) {
  Dictation dictation;
  Fields fields;
  fields.apply(dictation.start(field(kNotes)));
  fields.apply(dictation.preedit("one"));
  DictationTarget composing = field(kNotes);
  composing.composing = true;
  // The field now shows the input method's preedit, which must not be removed.
  const Dictation::Edits edits = dictation.retarget(composing);
  CHECK(edits.empty());
  CHECK(dictation.state() == DictationState::Composing);
  CHECK(dictation.commit("one").empty());
  CHECK(dictation.end().empty());
}

ANDROMEDA_TEST(onlyFinalWordsReachAnAppWithoutTextInput) {
  Dictation dictation;
  Fields fields;
  fields.apply(dictation.start({.field = 0, .surface = kNotes, .textInput = false}));
  CHECK(dictation.state() == DictationState::KeysOnly);
  fields.apply(dictation.preedit("hal"));
  fields.apply(dictation.commit("hello"));
  CHECK_EQ(fields.typed, std::string("hello"));
  CHECK(fields.preedit.empty());
}

ANDROMEDA_TEST(onlyTheFirstWordsOfATargetLoseTheirSpace) {
  Dictation dictation;
  Fields fields;
  fields.apply(dictation.start(field(kNotes)));
  fields.apply(dictation.preedit(" hel"));
  CHECK_EQ(fields.preedit[kNotes], std::string("hel"));
  fields.apply(dictation.commit(" hello"));
  fields.apply(dictation.preedit(" wor"));
  CHECK_EQ(fields.preedit[kNotes], std::string(" wor"));
  fields.apply(dictation.commit(" world"));
  CHECK_EQ(fields.committed, std::string("1:hello 1: world "));

  // Another field, back again, and a second start.
  fields.committed.clear();
  fields.apply(dictation.retarget(field(kOther)));
  fields.apply(dictation.commit(" one"));
  fields.apply(dictation.retarget(field(kNotes)));
  fields.apply(dictation.commit(" two"));
  fields.apply(dictation.start(field(kNotes)));
  fields.apply(dictation.commit(" three"));
  CHECK_EQ(fields.committed, std::string("2:one 1:two 1:three "));

  // Typed keys, window by window.
  fields.apply(dictation.retarget({.surface = kNotes}));
  fields.apply(dictation.commit(" ls"));
  fields.apply(dictation.commit(" -a"));
  CHECK_EQ(fields.typed, std::string("ls -a"));
  fields.typed.clear();
  fields.apply(dictation.retarget({.surface = kOther}));
  fields.apply(dictation.commit(" pwd"));
  CHECK_EQ(fields.typed, std::string("pwd"));
}

ANDROMEDA_TEST(aFieldThatShowsItsTextDecidesTheSpace) {
  using andromeda::DictationBefore;
  using andromeda::dictationBefore;
  CHECK(dictationBefore("", 0, 0) == DictationBefore::Blank);
  CHECK(dictationBefore("fifty", 5, 5) == DictationBefore::Text);
  CHECK(dictationBefore("fifty ", 6, 6) == DictationBefore::Blank);
  CHECK(dictationBefore("one\n", 4, 4) == DictationBefore::Blank);
  CHECK(dictationBefore("one\u00a0", 5, 5) == DictationBefore::Blank);
  // A selection counts from its start, whichever end holds the cursor.
  CHECK(dictationBefore("hello world", 11, 6) == DictationBefore::Blank);
  CHECK(dictationBefore("hello world", 3, 11) == DictationBefore::Text);
  CHECK(dictationBefore("fifty", 99, 99) == DictationBefore::Text);

  const auto run = [](DictationBefore before) {
    Dictation dictation;
    Fields fields;
    DictationTarget target = field(kNotes);
    target.before = before;
    fields.apply(dictation.start(target));
    fields.apply(dictation.preedit(" per"));
    const std::string shown = fields.preedit[kNotes];
    // Some apps count the preedit as text before the cursor; the words must not move.
    target.before = DictationBefore::Text;
    fields.apply(dictation.retarget(target));
    fields.apply(dictation.commit(" percent"));
    return std::pair{shown, fields.committed};
  };
  CHECK(run(DictationBefore::Text) == std::pair(std::string(" per"), std::string("1: percent ")));
  CHECK(run(DictationBefore::Blank) == std::pair(std::string("per"), std::string("1:percent ")));
}

ANDROMEDA_TEST(noRandomOrderLeavesAPreeditBehindOrWritesAPassword) {
  std::mt19937 random(7);
  std::set<DictationState> seen;
  for (int run = 0; run < 3000; ++run) {
    Dictation dictation;
    std::map<uintptr_t, std::string> shown;
    std::array<bool, 4> secret{};
    DictationTarget target;
    bool safe = true;

    const auto apply = [&](const Dictation::Edits& edits) {
      for (const DictationEdit& edit : edits) {
        switch (edit.kind) {
        case DictationEdit::Kind::Preedit:
          safe = safe && (edit.text.empty() || (edit.field == target.field && !secret[edit.field]));
          shown[edit.field] = edit.text;
          break;
        case DictationEdit::Kind::Commit:
          safe = safe && edit.field == target.field && !secret[edit.field];
          shown[edit.field].clear();
          break;
        case DictationEdit::Kind::Type:
          safe = safe && target.surface != 0 && !target.textInput && target.field == 0;
          break;
        }
      }
    };
    const auto retarget = [&] { apply(dictation.retarget(target)); };

    for (int step = 0; step < 60; ++step) {
      switch (random() % 8) {
      case 0:
        apply(dictation.start(target));
        break;
      case 1:
        if (random() % 3 == 0) {
          apply(dictation.end());
        }
        break;
      case 2:
        apply(dictation.preedit(random() % 4 == 0 ? "" : "words"));
        break;
      case 3:
        apply(dictation.commit("words"));
        break;
      case 4: {
        // The focus moves: to another field, a window without one, one without text input, or nowhere.
        if (random() % 2 == 0) {
          apply(dictation.leave(target.field));
        }
        const uintptr_t next = random() % 4;
        const uint32_t kind = random() % 4;
        target = {.field = next, .surface = kind != 0 ? next + 1 : 0, .textInput = kind != 1};
        if (next == 0 || kind < 2) {
          target.field = 0;
        }
        target.secret = secret[target.field];
        retarget();
        break;
      }
      case 5:
        if (target.field != 0) {
          secret[target.field] = !secret[target.field];
          target.secret = secret[target.field];
          retarget();
        }
        break;
      case 6:
        if (target.field != 0) {
          target.composing = !target.composing;
          if (target.composing) {
            shown[target.field].clear(); // the input method's preedit takes its place
          }
          retarget();
        }
        break;
      case 7: {
        // Off is reached from every state.
        Dictation ended = dictation;
        std::map<uintptr_t, std::string> left = shown;
        for (const DictationEdit& edit : ended.end()) {
          left[edit.field] = edit.text;
        }
        CHECK(ended.state() == DictationState::Off);
        for (const auto& [id, text] : left) {
          CHECK(text.empty());
        }
        break;
      }
      }
      seen.insert(dictation.state());
      for (const auto& [id, text] : shown) {
        if (!text.empty()) {
          safe = safe && dictation.state() == DictationState::Ready && id == target.field;
        }
      }
      if (!safe) {
        CHECK(safe);
        return;
      }
    }
  }
  CHECK_EQ(seen.size(), size_t{6});
}

int main() { return RUN_TESTS(); }
