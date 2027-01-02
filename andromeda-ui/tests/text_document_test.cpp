#include "ui/text/document_input.h"

#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/pointer_axis.h"
#include "platform/input_events.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "ui/controls/input.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <glib.h>
#include <random>
#include <set>

using desk::text::Document;
using desk::text::DocumentInput;
using desk::text::Selection;
using desk::text::Snapshot;

namespace {
  void check(bool result, const char* what) {
    if (!result) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      std::exit(1);
    }
  }

  void indexing() {
    std::string expected(8191, 'x');
    expected += "好\n🙂\n";
    Document doc(expected);
    const auto original = doc.text();
    check(original.lines() == 3 && original.lineStart(1) == 8195 && original.lineStart(2) == expected.size(), "line offsets");
    check(original.characterAt(8199) == 8194 && original.byteAt(8194) == 8199, "unicode offsets");
    Selection view{8194,8191};
    check(!doc.replace({8192,8194}, "a", view) && !doc.replace(view, "\xc0\x80", view), "invalid slices");
    check(doc.replace(view, "new\nline", view) && doc.text().lines() == 4, "replace selection");
    check(doc.undo(view) && view == Selection{8194,8191} && doc.text() == original, "undo restores selection");
    check(doc.redo(view) && view.caret == 8199 && doc.revision() == 3, "redo");
    check(doc.undo(view) && doc.replace(view, "why", view) && !doc.redo(view), "fork history");
    check(original.read() == expected, "snapshot for background writer");
  }

  void differential() {
    std::mt19937 rng(4812);
    std::string expected;
    Document doc;
    Selection cursor;
    for (int i = 0; i < 5000; ++i) {
      const auto pos = rng() % (expected.size() + 1);
      const auto len = std::min<std::size_t>(rng() % 4, expected.size() - pos);
      std::string insert(rng() % 14, i % 8 ? 'x' : '\n');
      doc.replace({pos, pos + len}, insert, cursor);
      expected.replace(pos, len, insert);
      const auto& text = doc.text();
      check(text.size() == expected.size() && text.read(pos, 32) == expected.substr(pos, 32), "splice and slice");
      check(text.lineAt(pos) == static_cast<std::size_t>(std::count(expected.begin(), expected.begin() + pos, '\n')),
            "prefix line count");
      const auto last = pos ? expected.rfind('\n', pos - 1) : std::string::npos;
      check(text.lineStart(text.lineAt(pos)) == last + 1, "line start");
    }
    check(doc.text().read() == expected, "random edit sequence");
  }

  void inputMethod() {
    auto doc = std::make_shared<Document>("first\nworld");
    DocumentInput input(doc, {11,6});
    std::size_t calls = 0;
    input.onEdit([&] { ++calls; });
    input.textInputApplyEdit({.preeditText = "ni", .preeditCursorBegin = 2, .preeditCursorEnd = 2, .hasPreedit = true});
    check(input.value() == "first\nni" && doc->text().read() == "first\nworld" && !calls, "preedit is temporary");
    check(input.textInputState().surroundingText == "first\nworld", "preedit surrounding");
    input.textInputResetPreedit();
    check(input.value() == "first\nworld" && input.selection() == Selection{11,6}, "cancel restores selection");
    input.textInputApplyEdit({.preeditText = "nihao", .hasPreedit = true});
    input.textInputApplyEdit({.commitText = "你好", .hasCommitText = true, .hasPreedit = true});
    check(doc->text().read() == "first\n你好" && calls == 1, "commit once");
    check(input.accessible()->caretOffset == 8 && input.accessible()->text == "first\n你好", "accessible offsets");
    input.textInputApplyEdit({.deleteBeforeLength = 3, .hasDelete = true});
    check(doc->text().read() == "first\n你" && calls == 2, "delete surrounding");
    check(input.history(false) && input.history(false) && input.value() == "first\nworld", "undo across preedit");
    DocumentInput locked(doc, {}, true);
    locked.textInputApplyEdit({.commitText = "no", .hasCommitText = true});
    check(doc->text().read() == "first\nworld", "read only");
    std::weak_ptr<Document> lifetime = doc;
    doc.reset();
    input.textInputApplyEdit({.commitText = "x", .hasCommitText = true});
    check(!lifetime.expired() && lifetime.lock()->text().read() == "first\nx", "view outlives owner");
  }

  void occurrences() {
    auto doc=std::make_shared<Document>("first first first");
    DocumentInput field(doc,{1,1});
    check(field.selectNext() && field.selection()==Selection{0,5},"first word");
    check(field.selectNext() && field.selection()==Selection{6,11},"next selection");
    field.textInputApplyEdit({.commitText="你好",.hasCommitText=true});
    check(doc->text().read()=="你好 你好 first","replace two occurrences as one transaction");
    field.textInputApplyEdit({.commitText="!",.hasCommitText=true});
    check(doc->text().read()=="你好! 你好! first","extra carets persist");
    check(field.history(false) && doc->text().read()=="你好 你好 first","undo both carets");
    check(field.history(false) && doc->text().read()=="first first first","undo both replacements");
    auto again=std::make_shared<Document>("first first first");
    DocumentInput carets(again,{1,1});
    check(carets.selectNext() && carets.selectNext() && carets.selection()==Selection{6,11},"select two matches");
    const auto typedAt=again->revision();
    carets.textInputApplyEdit({.commitText="first",.hasCommitText=true});
    check(again->revision()==typedAt && carets.selection()==Selection{11,11},"the same text over the matches is no edit");
    carets.textInputApplyEdit({.commitText="!",.hasCommitText=true});
    check(again->text().read()=="first! first! first","both carets stay after the same text");
    std::vector<Selection> invalid{{0,5},{4,8}};
    Selection cursor{};
    check(!doc->replaceMany(invalid,"bad",cursor) && doc->text().read()=="first first first","atomic refusal");
    std::vector<Selection> unchanged{{0,5},{12,17}};
    const auto revision=doc->revision();
    check(!doc->replaceMany(unchanged,"first",cursor) && doc->revision()==revision,
          "replacing every match with itself is no edit");
  }

  void splitPositions() {
    Document document("first second third");
    Selection first{}, other{18,13};
    std::vector<Selection> ranges{{0,5},{6,12}};
    check(document.replaceMany(ranges,"你",first),"two simultaneous replacements");
    other=document.rebase(other);
    check(other==Selection{13,8} && document.text().read(other.start(),5)=="third","other view follows both edits");
    check(document.undo(first) && document.rebase(other)==Selection{18,13},"undo reprojects second view");
    check(document.redo(first) && document.rebase({18,13})==other,"redo reprojects second view");
    check(document.replace({0,0},"🙂",first) && document.rebase(other)==Selection{17,12},"insert before peer selection");

    Document typed("abcdefghij");
    Selection caret{}, peer{3,3};
    for (const char* key : {"x","y","z"}) {
      check(typed.replace(caret,key,caret,Document::Merge::Typing),"type a key");
      peer=typed.rebase(peer);
    }
    check(peer==Selection{6,6} && typed.text().read(6,1)=="d","keys typed in one undo step move the peer once each");
    for (int i=0;i<2;++i) {
      check(typed.replace({caret.caret-1,caret.caret},"",caret,Document::Merge::Deleting),"backspace");
      peer=typed.rebase(peer);
    }
    check(peer==Selection{4,4} && typed.text().read(4,1)=="d","backspaces in one undo step move the peer once each");
    for (int i=0;i<2;++i) {
      check(typed.replace({caret.caret,caret.caret+1},"",caret,Document::Merge::Deleting),"delete");
      peer=typed.rebase(peer);
    }
    check(peer==Selection{2,2} && typed.text().read(2,1)=="d","deletes in one undo step move the peer once each");
    check(typed.undo(caret) && typed.rebase(peer)==Selection{6,6} && typed.text().read(6,1)=="d",
          "undo of a merged step moves the peer back");
  }

  void acrossPages() {
    const auto left=std::string(10000,'a');
    const auto right=std::string(20000,'b');
    const auto source=left+"你好"+right;
    auto doc=std::make_shared<Document>(source);
    DocumentInput input(doc,{10000,10000});
    input.inputArea()->dispatchKey(XKB_KEY_End,0,KeyMod::Ctrl|KeyMod::Shift,true);
    check(input.selection()==Selection{10000,source.size()} && input.selectedText()=="你好"+right,
          "shift-end keeps offscreen Unicode anchor");
    input.textInputApplyEdit({.commitText="!",.hasCommitText=true});
    check(doc->text().read()==left+"!","typing replaces the entire cross-page selection");
    check(input.history(false) && input.selection()==Selection{10000,source.size()},"undo restores full selection");
    input.reveal({source.size()-3,0});
    check(input.selectedText()==source.substr(0,source.size()-3),"reverse selection extends past page");
    input.inputArea()->dispatchKey(XKB_KEY_Delete,0,0,true);
    check(doc->text().read()=="bbb","reverse cross-page deletion");
    check(input.history(false) && doc->text().read()==source,"undo reverse deletion");
    input.reveal({0,8192},desk::text::Viewport{0,62});
    check(input.viewport()==desk::text::Viewport{0,62},"pending viewport restore");
    input.inputArea()->dispatchKey(XKB_KEY_Right,0,KeyMod::Shift,true);
    check(input.selection()==Selection{0,8193},"extend Shift+Right across a shaped page");
    input.inputArea()->dispatchKey(XKB_KEY_Left,0,0,true);
    check(input.selection()==Selection{0,0},"collapse to true anchor");
  }

  void joinedSteps() {
    using Merge = Document::Merge;
    std::mt19937 random(91);
    const auto piece = [&] {
      static const char* const kPieces[] = {"", "a", "bc", "é", "\n", "@1"};
      return std::string(kPieces[random() % 6]) + kPieces[random() % 6];
    };
    for (int round = 0; round < 2000; ++round) {
      Document document("h\ni");
      Selection view{};
      check(document.replace({1, 1}, "é0", view), "a step before");
      const std::string before = document.text().read();
      const auto edit = [&](Merge merge) {
        const auto at = [&] {
          std::size_t byte = random() % (document.text().size() + 1);
          while (!document.text().boundary(byte)) --byte;
          return byte;
        };
        return document.replace({at(), at()}, piece(), view, merge);
      };
      if (!edit(Merge::None)) continue;
      for (int i = 0; i < 4; ++i) edit(Merge::Join);
      const std::string after = document.text().read();
      if (after != before) {
        check(document.undo(view) && document.text().read() == before, "one undo takes back every joined edit");
        check(document.redo(view) && document.text().read() == after, "one redo brings them back");
      }
    }

    Document document("note");
    Selection view{};
    check(document.replace({4, 4}, " one", view) && document.replace({5, 8}, "two", view, Merge::Join), "written twice");
    check(document.replace({4, 8}, "", view, Merge::Join) && !document.undo(view), "a step back to its start is gone");
    check(document.replace({4, 4}, " six", view, Merge::Join) && document.undo(view) && document.text().read() == "note",
          "joining goes on as a new step");
    check(document.redo(view) && document.replace({0, 0}, "a ", view, Merge::Join) && document.undo(view)
              && document.text().read() == "note six",
          "nothing joins a step that was redone");
  }

  void typingRuns() {
    using Merge = Document::Merge;
    Document typed;
    Selection view{};
    for (std::size_t i = 0; i < 400; ++i) check(typed.replace({i,i}, "x", view, Merge::Typing), "type a character");
    check(typed.text().read() == std::string(400, 'x'), "typed text");
    check(typed.undo(view) && typed.text().read().empty() && !typed.undo(view), "one undo removes a whole typing run");
    check(typed.redo(view) && typed.text().read() == std::string(400, 'x'), "redo restores the run");
    check(typed.undo(view) && typed.replace({0,0}, "ab", view, Merge::Typing) &&
          typed.replace({0,0}, "z", view, Merge::Typing) && typed.undo(view) && typed.text().read() == "ab" &&
          typed.undo(view) && typed.text().read().empty(), "a jump starts a new undo step");
    check(typed.replace({0,0}, "ab", view, Merge::Typing) && typed.replace({2,2}, "c", view, Merge::None) &&
          typed.replace({3,3}, "d", view, Merge::Typing) && typed.undo(view) && typed.text().read() == "abc",
          "an edit that is not a keystroke never merges");

    Document backspaced("abcdef");
    for (const std::size_t at : {5U, 4U, 3U}) check(backspaced.replace({at,at+1}, "", view, Merge::Deleting), "backspace");
    check(backspaced.text().read() == "abc" && backspaced.undo(view) && backspaced.text().read() == "abcdef" &&
          !backspaced.undo(view), "one undo restores a run of backspaces");

    Document forward("abcdef");
    for (std::size_t i = 0; i < 3; ++i) check(forward.replace({1,2}, "", view, Merge::Deleting), "forward delete");
    check(forward.text().read() == "aef" && forward.undo(view) && forward.text().read() == "abcdef" &&
          !forward.undo(view), "one undo restores a run of forward deletes");
  }

  using Places = std::vector<Document::Replacement>;

  bool outside(Document& doc, Places places) { return doc.adopt(std::move(places)); }

  std::size_t boundaryIn(const std::string& text, std::mt19937& random) {
    std::size_t at = random() % (text.size() + 1);
    while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xc0U) == 0x80U) --at;
    return at;
  }

  std::string somePiece(std::mt19937& random) {
    static const char* const kPieces[] = {"", "a", "bc", "é", "\n", "@1 "};
    return kPieces[random() % 6];
  }

  // Five runs of text kept apart by '#', which nobody types or removes: the user writes in runs 1 and 3, somebody else
  // in 0, 2 and 4. So no outside change ever touches an own one, and the whole history has to survive every one.
  struct Runs {
    std::array<std::string, 5> run{"head\n", "first", " between ", "second", "tail"};
    [[nodiscard]] std::string text() const { return run[0] + '#' + run[1] + '#' + run[2] + '#' + run[3] + '#' + run[4]; }
    [[nodiscard]] std::size_t start(std::size_t index) const {
      std::size_t at = 0;
      for (std::size_t i = 0; i < index; ++i) at += run[i].size() + 1;
      return at;
    }
  };
  struct Cursor {
    std::size_t run = 1, anchor = 0, caret = 0;
  };
  struct Step {
    std::string one, three; // the own runs this step goes back to
    Cursor view;
    bool single = true;
  };

  void outsideApart() {
    using Merge = Document::Merge;
    std::mt19937 random(2512);
    std::size_t carried = 0;
    for (int round = 0; round < 1500; ++round) {
      Runs model;
      Document doc(model.text());
      std::deque<Step> undo, redo;
      Merge last = Merge::None;
      bool joinable = false, foreign = false;
      std::size_t tail = 0, run = 1, caret = 0;
      Selection view{};
      const auto at = [&](const Cursor& cursor) {
        return Selection{model.start(cursor.run) + cursor.anchor, model.start(cursor.run) + cursor.caret};
      };
      const auto keep = [&](const Step& step) {
        undo.push_back(step);
        if (undo.size() > 256) undo.pop_front();
        redo.clear();
      };
      const auto own = [&](std::size_t from, std::size_t to, const std::string& piece, Merge merge) {
        const auto base = model.start(run);
        const bool same = model.run[run].substr(from, to - from) == piece;
        view = {base + from, base + to};
        check(doc.replace({base + from, base + to}, piece, view, merge) == !same, "an own edit");
        if (same) return;
        if (merge == Merge::Typing && !(from == to && !piece.empty())) merge = Merge::None;
        if (merge == Merge::Deleting && !(from != to && piece.empty())) merge = Merge::None;
        const bool continues = (merge == Merge::Typing || merge == Merge::Deleting) && merge == last && !undo.empty() &&
            redo.empty() && (base + from == tail || (merge == Merge::Deleting && base + to == tail));
        const bool joins = merge == Merge::Join && joinable && !undo.empty() && redo.empty() && undo.back().single;
        joinable = true;
        const Step prior{model.run[1], model.run[3], {run, from, to}, true};
        model.run[run].replace(from, to - from, piece);
        if (joins) {
          if (model.run[1] == undo.back().one && model.run[3] == undo.back().three) {
            undo.pop_back();
            joinable = false;
          }
        } else if (continues) {
          if (merge == Merge::Typing) tail = base + from + piece.size();
          else if (base + to == tail) tail = base + from;
        } else {
          keep(prior);
          tail = merge == Merge::Typing ? base + from + piece.size() : base + from;
        }
        last = merge;
        caret = from + piece.size();
      };
      const auto history = [&](bool forward) {
        auto& source = forward ? redo : undo;
        auto& target = forward ? undo : redo;
        const Cursor passed{run, caret, caret};
        view = at(passed);
        const bool done = forward ? doc.redo(view) : doc.undo(view);
        check(done == !source.empty(), "a step was lost or made up");
        if (!done) return false;
        const Step step = source.back();
        source.pop_back();
        target.push_back({model.run[1], model.run[3], passed, step.single});
        model.run[1] = step.one;
        model.run[3] = step.three;
        check(doc.text().read() == model.text(), "a step takes back or brings back only what the user wrote");
        check(view == at(step.view), "a step's selection moves with the text around it");
        run = step.view.run;
        caret = step.view.caret;
        last = Merge::None;
        joinable = false;
        if (foreign) ++carried;
        return true;
      };
      for (int step = 0; step < 60; ++step) {
        caret = std::min(caret, model.run[run].size());
        while (caret < model.run[run].size() && (static_cast<unsigned char>(model.run[run][caret]) & 0xc0U) == 0x80U)
          --caret;
        const auto kind = random() % 12;
        const auto peerRun = random() % 5;
        const auto peerAt = boundaryIn(model.run[peerRun], random);
        const Selection peer{model.start(peerRun) + peerAt, model.start(peerRun) + peerAt};
        const auto revision = doc.revision();
        bool fromOutside = false;
        switch (kind) {
        case 0:
        case 1: {
          static const char* const kKeys[] = {"a", "é", "\n"};
          own(caret, caret, kKeys[random() % 3], Merge::Typing);
          break;
        }
        case 2:
          if (caret) {
            auto from = caret - 1;
            while (from && (static_cast<unsigned char>(model.run[run][from]) & 0xc0U) == 0x80U) --from;
            own(from, caret, "", Merge::Deleting);
          }
          break;
        case 3:
          if (caret < model.run[run].size()) {
            auto to = caret + 1;
            while (to < model.run[run].size() && (static_cast<unsigned char>(model.run[run][to]) & 0xc0U) == 0x80U) ++to;
            own(caret, to, "", Merge::Deleting);
          }
          break;
        case 4:
        case 5: {
          if (kind == 5 && joinable && redo.empty() && !undo.empty() && undo.back().single) run = undo.back().view.run;
          const auto a = boundaryIn(model.run[run], random), b = boundaryIn(model.run[run], random);
          own(std::min(a, b), std::max(a, b), somePiece(random), kind == 5 ? Merge::Join : Merge::None);
          break;
        }
        case 6: {
          const auto piece = somePiece(random);
          std::array<std::size_t, 2> from{}, to{};
          std::vector<Selection> ranges;
          bool same = true;
          for (std::size_t i = 0; i < 2; ++i) {
            const auto r = 1 + 2 * i;
            const auto a = boundaryIn(model.run[r], random), b = boundaryIn(model.run[r], random);
            from[i] = std::min(a, b);
            to[i] = std::max(a, b);
            ranges.push_back({model.start(r) + from[i], model.start(r) + to[i]});
            same = same && model.run[r].substr(from[i], to[i] - from[i]) == piece;
          }
          view = ranges.front();
          const Step prior{model.run[1], model.run[3], {1, from[0], to[0]}, false};
          check(doc.replaceMany(ranges, piece, view) == !same, "an own edit at two places");
          if (!same) {
            keep(prior);
            for (std::size_t i = 0; i < 2; ++i) model.run[1 + 2 * i].replace(from[i], to[i] - from[i], piece);
            last = Merge::None;
            joinable = false;
          }
          break;
        }
        case 7:
        case 8: {
          fromOutside = true;
          Places places;
          auto next = model.run;
          bool differs = false; // places that cancel each other out are a change too
          for (const std::size_t r : {std::size_t{0}, std::size_t{2}, std::size_t{4}}) {
            const auto count = random() % 3;
            std::vector<std::size_t> cuts;
            for (std::size_t i = 0; i < 2 * count; ++i) cuts.push_back(boundaryIn(model.run[r], random));
            std::sort(cuts.begin(), cuts.end());
            std::vector<std::string> pieces;
            for (std::size_t i = 0; i < count; ++i) {
              pieces.push_back(somePiece(random));
              places.push_back({{model.start(r) + cuts[2 * i], model.start(r) + cuts[2 * i + 1]}, pieces.back()});
              differs = differs || model.run[r].substr(cuts[2 * i], cuts[2 * i + 1] - cuts[2 * i]) != pieces.back();
            }
            for (std::size_t i = count; i > 0; --i)
              next[r].replace(cuts[2 * i - 2], cuts[2 * i - 1] - cuts[2 * i - 2], pieces[i - 1]);
          }
          check(outside(doc, places) == differs, "an outside change");
          model.run = next;
          if (differs) {
            last = Merge::None;
            joinable = false;
            foreign = true;
          }
          break;
        }
        case 9:
          history(false);
          break;
        case 10:
          history(true);
          break;
        default:
          run = random() % 2 ? 1 : 3;
          caret = boundaryIn(model.run[run], random);
          break;
        }
        check(doc.text().read() == model.text(), "the document and the model differ");
        const bool ownRun = peerRun % 2 == 1;
        if (doc.revision() != revision && ownRun == fromOutside) {
          const auto there = model.start(peerRun) + peerAt;
          check(doc.rebase(peer) == Selection{there, there}, "a second view stays at its text");
        }
      }
      const std::string end = doc.text().read();
      std::size_t steps = 0;
      while (history(false)) ++steps;
      check(model.run[1] == "first" && model.run[3] == "second", "everything undone is the first own text");
      for (; steps; --steps) check(history(true), "everything redone");
      check(doc.text().read() == end, "redoing everything gives the text before the undos");
    }
    check(carried > 1000, "the run undid across outside changes");
  }

  // Every character is used once, so each one in the text says where it came from.
  std::string utf8Of(const std::u32string& text) {
    std::string out;
    for (const char32_t c : text) {
      char bytes[6];
      out.append(bytes, static_cast<std::size_t>(g_unichar_to_utf8(c, bytes)));
    }
    return out;
  }

  struct Delta {
    std::set<char32_t> in, out; // what the step put in and took out
    bool single = true;
    bool exposed = false; // an outside change came since it was pushed
    std::u32string back;  // the text it returns to when none came
  };

  // Outside changes anywhere: they may cross what the user did, which drops history, but nothing of theirs may go and
  // nothing they removed may return.
  void outsideAnywhere() {
    using Merge = Document::Merge;
    std::mt19937 random(1225);
    std::size_t carried = 0, dropped = 0;
    for (int round = 0; round < 600; ++round) {
      char32_t fresh = 0x4e00; // every character is three bytes
      const auto some = [&](std::size_t count) {
        std::u32string out;
        for (std::size_t i = 0; i < count; ++i) out += fresh++;
        return out;
      };
      std::u32string text = some(12);
      Document doc(utf8Of(text));
      std::set<char32_t> visible(text.begin(), text.end()), dead;
      std::set<std::pair<char32_t, char32_t>> before; // pairs seen in this order
      std::deque<Delta> undo, redo;
      Merge last = Merge::None;
      bool joinable = false;
      std::size_t tail = 0, caret = 0;
      Selection view{};
      const auto read = [&] {
        const std::string bytes = doc.text().read();
        std::u32string out;
        for (const char* p = bytes.data(); p < bytes.data() + bytes.size(); p = g_utf8_next_char(p))
          out += g_utf8_get_char(p);
        return out;
      };
      const auto keep = [&](Delta step) {
        undo.push_back(std::move(step));
        if (undo.size() > 256) undo.pop_front();
        redo.clear();
      };
      const auto own = [&](std::size_t from, std::size_t to, std::size_t count, Merge merge) {
        if (from == to && !count) return;
        const auto added = some(count);
        const auto removed = text.substr(from, to - from);
        view = {3 * from, 3 * to};
        check(doc.replace(view, utf8Of(added), view, merge), "an own edit");
        if (merge == Merge::Typing && !(from == to && count)) merge = Merge::None;
        if (merge == Merge::Deleting && !(from != to && !count)) merge = Merge::None;
        const bool continues = (merge == Merge::Typing || merge == Merge::Deleting) && merge == last && !undo.empty() &&
            redo.empty() && (3 * from == tail || (merge == Merge::Deleting && 3 * to == tail));
        const bool joins = merge == Merge::Join && joinable && !undo.empty() && redo.empty() && undo.back().single;
        joinable = true;
        for (const char32_t c : removed) visible.erase(c);
        visible.insert(added.begin(), added.end());
        if (joins || continues) {
          auto& step = undo.back();
          for (const char32_t c : removed)
            if (!step.in.erase(c)) step.out.insert(c);
          step.in.insert(added.begin(), added.end());
          if (joins && step.in.empty() && step.out.empty()) {
            undo.pop_back();
            joinable = false;
          }
          if (continues && merge == Merge::Typing) tail = 3 * (from + count);
          else if (continues && 3 * to == tail) tail = 3 * from;
        } else {
          keep({{added.begin(), added.end()}, {removed.begin(), removed.end()}, true, false, text});
          tail = merge == Merge::Typing ? 3 * (from + count) : 3 * from;
        }
        last = merge;
        caret = from + count;
      };
      const auto history = [&](bool forward) {
        auto& source = forward ? redo : undo;
        auto& target = forward ? undo : redo;
        const bool done = forward ? doc.redo(view) : doc.undo(view);
        if (!done) {
          if (!source.empty()) {
            check(source.back().exposed, "a step went without an outside change");
            source.clear();
            ++dropped;
          }
          return false;
        }
        check(!source.empty(), "a step was made up");
        const Delta step = source.back();
        source.pop_back();
        // Redo replays the step's own direction; undo runs it backwards.
        for (const char32_t c : forward ? step.out : step.in) visible.erase(c);
        const auto& back = forward ? step.in : step.out;
        visible.insert(back.begin(), back.end());
        target.push_back({step.in, step.out, step.single, false, text});
        if (step.exposed) ++carried;
        else check(read() == step.back, "with no outside change a step returns to the very text");
        last = Merge::None;
        joinable = false;
        return true;
      };
      const auto verify = [&] {
        text = read();
        const std::set<char32_t> now(text.begin(), text.end());
        check(now.size() == text.size(), "a character stands twice");
        for (const char32_t c : now) check(!dead.contains(c), "a character removed outside came back");
        check(now == visible, "a step removed or brought back a character that is not its own");
        for (std::size_t i = 0; i < text.size(); ++i)
          for (std::size_t j = i + 1; j < text.size(); ++j) {
            check(!before.contains({text[j], text[i]}), "two characters changed places");
            before.insert({text[i], text[j]});
          }
      };
      for (int step = 0; step < 50; ++step) {
        caret = std::min(caret, text.size());
        const auto pick = [&] { return static_cast<std::size_t>(random() % (text.size() + 1)); };
        const auto kind = random() % 11;
        switch (kind) {
        case 0:
        case 1:
          own(caret, caret, 1, Merge::Typing);
          break;
        case 2:
          if (caret) own(caret - 1, caret, 0, Merge::Deleting);
          break;
        case 3: {
          const auto from = pick();
          own(from, std::min(text.size(), from + random() % 4), random() % 3, Merge::None);
          break;
        }
        case 4: {
          const auto from = random() % 2 ? caret : pick();
          own(from, std::min(text.size(), from + random() % 3), random() % 3, Merge::Join);
          break;
        }
        case 5: {
          std::array<std::size_t, 4> cuts{pick(), pick(), pick(), pick()};
          std::sort(cuts.begin(), cuts.end());
          if (cuts[0] == cuts[1] && cuts[2] == cuts[3]) break;
          std::vector<Selection> ranges{{3 * cuts[0], 3 * cuts[1]}, {3 * cuts[2], 3 * cuts[3]}};
          view = ranges.front();
          Delta delta{{}, {}, false, false, text};
          for (std::size_t i = 0; i < 4; i += 2)
            for (std::size_t at = cuts[i]; at < cuts[i + 1]; ++at) delta.out.insert(text[at]);
          check(doc.replaceMany(ranges, "", view), "two deletions");
          for (const char32_t c : delta.out) visible.erase(c);
          keep(std::move(delta));
          last = Merge::None;
          joinable = false;
          break;
        }
        case 6:
        case 7: {
          const auto count = 1 + random() % 3;
          std::vector<std::size_t> cuts;
          for (std::size_t i = 0; i < 2 * count; ++i) cuts.push_back(pick());
          std::sort(cuts.begin(), cuts.end());
          Places places;
          std::set<char32_t> gone, come;
          for (std::size_t i = 0; i < count; ++i) {
            const auto from = cuts[2 * i];
            const auto to = std::min(cuts[2 * i + 1], from + random() % 4);
            const auto added = some(random() % 3);
            places.push_back({{3 * from, 3 * to}, utf8Of(added)});
            for (std::size_t at = from; at < to; ++at) gone.insert(text[at]);
            come.insert(added.begin(), added.end());
          }
          if (gone.empty() && come.empty()) break;
          const auto peerAt = text.empty() ? 0 : random() % text.size();
          const std::u32string was = text;
          check(outside(doc, places), "an outside change");
          for (const char32_t c : gone) {
            visible.erase(c);
            dead.insert(c);
          }
          visible.insert(come.begin(), come.end());
          for (auto* stack : {&undo, &redo})
            for (auto& entry : *stack) entry.exposed = true;
          last = Merge::None;
          joinable = false;
          if (!was.empty() && !gone.contains(was[peerAt])) {
            const auto now = read();
            const auto rebased = doc.rebase({3 * peerAt, 3 * peerAt}).caret;
            std::size_t low = 0;
            for (std::size_t i = peerAt; i > 0; --i)
              if (!gone.contains(was[i - 1])) {
                low = 3 * (now.find(was[i - 1]) + 1);
                break;
              }
            check(rebased >= low && rebased <= 3 * now.find(was[peerAt]), "a second view stays between its neighbours");
          }
          break;
        }
        case 8:
          history(false);
          break;
        case 9:
          history(true);
          break;
        default:
          caret = pick();
          break;
        }
        verify();
      }
      const std::u32string end = text;
      std::size_t steps = 0;
      while (history(false)) {
        verify();
        ++steps;
      }
      for (; steps; --steps) {
        check(history(true), "everything redone");
        verify();
      }
      check(text == end, "redoing everything gives the text before the undos");
    }
    check(carried > 1000 && dropped > 100, "the run both carried and dropped history");
  }

  void outsideCases() {
    using Merge = Document::Merge;
    const auto read = [](const Document& doc) { return doc.text().read(); };
    {
      Document doc("x");
      Selection view{1, 1};
      check(doc.replace(view, "abc", view) && outside(doc, {{{4, 4}, "\nY"}}), "a line captured behind the typing");
      check(doc.undo(view) && read(doc) == "x\nY" && view == Selection{1, 1} && !doc.undo(view),
            "undo takes back the typing and leaves the captured line");
      check(doc.redo(view) && read(doc) == "xabc\nY", "redo brings the typing back in front of it");
    }
    {
      Document doc("abcd");
      Selection view{1, 3};
      check(doc.replace(view, "", view) && outside(doc, {{{1, 1}, "Z"}}) && read(doc) == "aZd", "at a deletion");
      check(doc.undo(view) && read(doc) == "abcZd" && view == Selection{1, 3},
            "where text was deleted, the outside text stays behind what comes back");
      check(doc.redo(view) && read(doc) == "aZd", "and the deletion is redone");
    }
    {
      Document doc("ab");
      Selection view{1, 1};
      check(doc.replace(view, "q", view) && outside(doc, {{{1, 1}, "Z"}}) && read(doc) == "aZqb", "in front of typing");
      check(doc.undo(view) && read(doc) == "aZb" && view == Selection{2, 2},
            "text in front of the typing stays in front, and the caret behind it");
    }
    {
      Document doc("one two three");
      Selection view{};
      check(doc.replace({0, 0}, "A ", view) && doc.replace({6, 6}, "B ", view) && doc.replace({17, 17}, " C", view),
            "three steps");
      check(outside(doc, {{{6, 7}, "x"}}), "the middle one is written over");
      check(doc.undo(view) && read(doc) == "A one x two three" && !doc.undo(view),
            "the newer step stays; the one written over and those behind it go");
      check(doc.redo(view) && read(doc) == "A one x two three C", "the newer step redoes");
    }
    {
      Document doc("aa bb cc");
      Selection view{};
      std::vector<Selection> ranges{{0, 2}, {6, 8}};
      check(doc.replaceMany(ranges, "x", view) && outside(doc, {{{2, 4}, "middle"}}) && read(doc) == "x middle x",
            "between the two places of one step");
      check(doc.undo(view) && read(doc) == "aa middle cc" && doc.redo(view) && read(doc) == "x middle x",
            "both places move on their own");
    }
    {
      Document doc("note");
      Selection view{};
      check(doc.replace({4, 4}, " one", view) && doc.undo(view) && outside(doc, {{{0, 0}, "> "}}) && doc.redo(view) &&
                read(doc) == "> note one",
            "a redo moves with an outside change");
      Document cut("keep drop");
      check(cut.replace({4, 9}, "", view) && cut.undo(view) && outside(cut, {{{5, 9}, "that"}}) && !cut.redo(view) &&
                read(cut) == "keep that",
            "a redo that would delete outside text is gone");
    }
    {
      Document doc;
      Selection view{};
      check(doc.replace({0, 0}, "a", view, Merge::Typing) && outside(doc, {{{1, 1}, "Z"}}) &&
                doc.replace({1, 1}, "b", view, Merge::Typing) && doc.undo(view) && read(doc) == "aZ" &&
                doc.undo(view) && read(doc) == "Z",
            "an outside change ends the typing run");
      Document joined("n");
      check(joined.replace({1, 1}, " 9", view) && outside(joined, {{{3, 3}, "!"}}) &&
                joined.replace({1, 3}, " 10", view, Merge::Join) && joined.undo(view) && read(joined) == "n 9!",
            "nothing joins a step across an outside change");
      Document back("note");
      check(back.replace({0, 0}, ">", view) && back.replace({5, 5}, " @1", view) &&
                back.replace({5, 8}, "", view, Merge::Join) && back.replace({5, 5}, " @2", view, Merge::Join) &&
                back.undo(view) && read(back) == ">note" && back.undo(view) && read(back) == "note",
            "a join after a step that came to nothing is a step of its own");
    }
    {
      Document doc("hé");
      const auto revision = doc.revision();
      check(!outside(doc, {}) && !outside(doc, {{{0, 1}, "h"}}) && doc.revision() == revision,
            "the same text is no change");
      Document peer("one two three");
      check(outside(peer, {{{0, 0}, "> "}, {{8, 13}, "3"}}) && read(peer) == "> one two 3" &&
                peer.rebase({4, 7}) == Selection{6, 9},
            "a second view stays at its text between two places");
    }
    {
      // One line captured, a few places and a rewrite of thousands, all far behind 256 steps of typing.
      std::string lines;
      for (int i = 0; i < 5000; ++i) lines += "a\n";
      Selection view{};
      for (const std::size_t count : {std::size_t{1}, std::size_t{16}, std::size_t{5000}}) {
        Document doc(lines);
        for (int i = 0; i < 256; ++i) check(doc.replace({0, 0}, "x", view), "a step");
        Places places;
        for (std::size_t i = 0; i < count; ++i) places.push_back({{256 + 2 * i + 1, 256 + 2 * i + 1}, "\r"});
        check(outside(doc, places), "outside");
        const std::string now = doc.text().read();
        std::size_t undone = 0;
        while (doc.undo(view)) ++undone;
        check(now.substr(undone) == doc.text().read(), "undo takes back typing alone, whatever the change outside was");
        check(count > 1 || undone == 256, "one line from outside keeps every step");
      }
    }
  }

  void typingInput() {
    auto doc = std::make_shared<Document>();
    DocumentInput input(doc, {});
    for (std::size_t i = 0; i < 300; ++i) input.textInputApplyEdit({.commitText = "x", .hasCommitText = true});
    check(doc->text().size() == 300 && input.history(false) && doc->text().size() == 0 && !input.history(false),
          "typing 300 characters is one undo step");
  }

  void editFilter() {
    auto doc = std::make_shared<Document>("ab");
    DocumentInput input(doc, {1,1});
    std::size_t calls = 0, seen = 0;
    DocumentInput::EditKey::Kind last = DocumentInput::EditKey::Kind::Backspace;
    input.onEdit([&] { ++calls; });
    input.setEditFilter([&](const DocumentInput::EditKey& key, const Snapshot& text, Selection view)
                            -> std::optional<DocumentInput::Replacement> {
      ++seen;
      last = key.kind;
      if (key.kind == DocumentInput::EditKey::Kind::Text && key.text == "(") {
        check(text.read() == "ab" && view == Selection{1,1}, "the filter sees the document and the selection");
        return DocumentInput::Replacement{{1,1}, "()", {2,2}};
      }
      if (key.kind == DocumentInput::EditKey::Kind::Enter)
        return DocumentInput::Replacement{{1,1}, "\n  ", {4,4}};
      return std::nullopt;
    });
    input.inputArea()->dispatchKey('(', '(', 0, true);
    check(doc->text().read() == "a()b" && input.selection() == Selection{2,2} && calls == 1,
          "the filter's text and caret replace the key");
    input.inputArea()->dispatchKey('x', 'x', 0, true);
    check(doc->text().read() == "a(x)b" && last == DocumentInput::EditKey::Kind::Text, "an unanswered key types normally");
    check(input.history(false) && input.history(false) && doc->text().read() == "ab" && !input.history(false),
          "the filter's edit is one undo step apart from the typing around it");
    check(input.selection() == Selection{1,1}, "undo restores the selection before the key");
    input.reveal({1,1});
    input.inputArea()->dispatchKey(XKB_KEY_Return, 0, 0, true);
    check(doc->text().read() == "a\n  b" && input.selection() == Selection{4,4}, "Enter is filtered");
    check(input.history(false) && doc->text().read() == "ab", "Enter and its indent undo together");
    const auto before = seen;
    input.inputArea()->dispatchKey('(', '(', KeyMod::Ctrl, true);
    check(seen == before, "a chord is not typing");
    input.history(false);
    check(doc->text().read() == "ab", "back to the original text");
    input.setEditFilter({});
    input.reveal({1,1});
    input.inputArea()->dispatchKey('(', '(', 0, true);
    check(doc->text().read() == "a(b", "without a filter the key types as before");
  }

  // Every character is 8 px wide and every row 20 px high.
  class GridRenderer final : public Renderer {
  public:
    static constexpr float kAdvance = 8.0F;
    static constexpr float kRow = 20.0F;
    TextMetrics measureText(std::string_view, float, const TextFont&, float, int, TextAlign, TextEllipsize, bool) override {
      return TextMetrics{.bottom = kRow};
    }
    TextMetrics measureFont(float, const TextFont&) override { return TextMetrics{.bottom = kRow}; }
    void measureTextCursorStops(std::string_view, float, const std::vector<std::size_t>& bytes, std::vector<float>& out,
                                const TextFont&) override {
      out.assign(bytes.size(), 0.0F);
    }
    void measureTextCursorStopsWrapped(std::string_view text, float, const std::vector<std::size_t>& bytes, float width,
                                       std::vector<TextCursorStop>& out, const TextFont&) override {
      const auto columns = width > 0 ? static_cast<std::size_t>(width / kAdvance) : text.size() + 1;
      std::size_t row = 0, column = 0;
      out.clear();
      for (const auto byte : bytes) {
        if (byte && text[byte - 1] == '\n') ++row, column = 0;
        else if (byte && ++column == columns) ++row, column = 0;
        out.push_back({static_cast<float>(column) * kAdvance, static_cast<float>(row) * kRow, kRow});
      }
    }
    void prepareText(std::string_view text, float, float, const TextFont&) override { prepared += text; }
    TextMetrics measureGlyph(char32_t, float) override { return {}; }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
    std::string prepared;
  };

  struct ScrollBench {
    GridRenderer renderer;
    AnimationManager frames;
    std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
    std::shared_ptr<Document> doc;
    DocumentInput input;

    ScrollBench(std::string text, Selection view) : doc(std::make_shared<Document>(text)), input(doc, view) {
      frames.tickAt(time);
      input.setAnimationManager(&frames);
      input.setSize(400.0F, 300.0F);
      input.layout(renderer);
    }
    void finger(float px) {
      InputClock::now += 8;
      const auto scale = InputArea::PointerData{.axisSource = AxisSource::Finger, .axisValue = 1.0}.scrollDelta(1.0F);
      input.inputArea()->dispatchAxis(100.0F, 100.0F, PointerAxis::Vertical, AxisSource::Finger, px / scale, 0, 0, 0.0F);
    }
    // Runs `move` and returns how far it scrolled the text, measured on a row that is on screen before and after.
    template <typename Move> float scrolledBy(Move move) {
      std::size_t row = input.firstByte();
      while (!input.visibleAt(row) || input.visibleAt(row)->y < 140.0F) ++row;
      const float before = input.visibleAt(row)->y;
      move();
      input.layout(renderer);
      const auto after = input.visibleAt(row);
      check(after.has_value(), "the text on screen stays on screen across a page load");
      return before - after->y;
    }
    float frame() {
      return scrolledBy([&] { frames.tickAt(time += std::chrono::milliseconds(8)); });
    }
  };

  void scrollsAcrossPages(std::string text) {
    const auto size = text.size();
    ScrollBench bench(std::move(text), {10, 20});
    check(bench.input.firstByte() == 0 && bench.input.value().size() < size, "one page of the text is loaded");
    for (int i = 0; i < 600; ++i) {
      const float moved = bench.scrolledBy([&] { bench.finger(16.0F); });
      check(std::abs(moved - 16.0F) < 1.01F, "the text follows the finger across page loads");
    }
    check(bench.input.firstByte() > 0, "scrolling loads the text ahead");
    check(bench.input.selection() == Selection{10, 20}, "scrolling keeps the selection");
    (void)bench.input.inputArea()->dispatchAxisStop(PointerAxis::Vertical);
    float speed = bench.frame();
    check(std::abs(speed - 16.0F) < 2.1F, "a glide starts at the finger's speed");
    while (bench.frames.hasActive()) {
      const float next = bench.frame();
      check(next <= speed + 1.01F && next >= -0.01F, "a glide slows down evenly across page loads");
      speed = next;
    }
    for (int i = 0; i < 600; ++i) {
      const float moved = bench.scrolledBy([&] { bench.finger(-14.0F); });
      check(std::abs(moved + 14.0F) < 1.01F, "the text follows the finger back");
    }
    bench.input.inputArea()->dispatchKey(XKB_KEY_Right, 0, 0, true);
    bench.input.layout(bench.renderer);
    check(bench.input.selection() == Selection{20, 20} && bench.input.visibleAt(20), "a key returns to the selection");
    for (int i = 0; i < 600; ++i) {
      bench.finger(16.0F);
      bench.input.layout(bench.renderer);
    }
    check(!bench.input.visibleAt(20) && bench.input.selectedText().empty(), "a caret is not a selection");
    bench.input.textInputApplyEdit({.commitText = "b", .hasCommitText = true});
    bench.input.layout(bench.renderer);
    check(bench.doc->text().read(20, 1) == "b" && bench.input.visibleAt(20), "typing edits at the caret and shows it");
  }

  void scrolling() {
    std::string lines;
    for (int i = 0; i < 3000; ++i) lines += std::string(static_cast<std::size_t>(i * 7 % 90), 'a') + "\n";
    scrollsAcrossPages(lines);
    scrollsAcrossPages(std::string(200000, 'a'));

    ScrollBench end(lines, {lines.size(), lines.size()});
    check(end.input.visibleAt(lines.size()).has_value(), "the caret at the end is on screen");
    for (int i = 0; i < 40; ++i) end.finger(16.0F);
    end.input.layout(end.renderer);
    (void)end.input.inputArea()->dispatchAxisStop(PointerAxis::Vertical);
    while (end.frames.hasActive()) {
      end.frames.tickAt(end.time += std::chrono::milliseconds(8));
      end.input.layout(end.renderer);
    }
    const auto last = end.input.visibleAt(lines.size());
    check(last && last->y > 250.0F, "text pulled past the end of the document returns to it");
  }

  // A load while the page scrolls costs its frame neither the window's layout nor the shaping of the new lines.
  void scrollLoadsAreReady() {
    std::string lines;
    for (int i = 0; i < 2000; ++i) lines += "line " + std::to_string(i) + "\n";
    GridRenderer renderer;
    Node window;
    auto* field = static_cast<DocumentInput*>(
        window.addChild(std::make_unique<DocumentInput>(std::make_shared<Document>(lines), Selection{}))
    );
    field->setSize(400.0F, 300.0F);
    field->layout(renderer);
    window.clearLayoutDirty();
    window.layoutLocalPending(renderer);
    const auto end = [&] { return field->firstByte() + field->value().size(); };
    for (const float px : {16.0F, -16.0F}) {
      int loads = 0;
      for (int i = 0; i < 500; ++i) {
        const auto first = field->firstByte(), last = end();
        InputClock::now += 8;
        const auto scale = InputArea::PointerData{.axisSource = AxisSource::Finger, .axisValue = 1.0}.scrollDelta(1.0F);
        field->inputArea()->dispatchAxis(100.0F, 100.0F, PointerAxis::Vertical, AxisSource::Finger, px / scale, 0, 0, 0.0F);
        check(!window.layoutDirty(), "scrolling never lays out the window");
        const auto added = px > 0 && end() > last ? lines.substr(last, end() - last)
            : px < 0 && field->firstByte() < first ? lines.substr(field->firstByte(), first - field->firstByte())
                                                   : std::string{};
        for (std::size_t at = 0; at < added.size(); at = added.find('\n', at) + 1) {
          const auto line = added.substr(at, added.find('\n', at) + 1 - at);
          check(renderer.prepared.find(line) != std::string::npos, "a line that joins the page was shaped before");
        }
        loads += added.empty() ? 0 : 1;
        window.layoutLocalPending(renderer);
      }
      check(loads > 5, "the page grew while it scrolled");
      renderer.prepared.clear();
    }
  }

  // A search marks only the matches in these bytes, so they cover the rows on screen and follow them.
  void visibleRange() {
    std::string lines;
    for (int i = 0; i < 100; ++i) lines += "line\n";
    ScrollBench bench(lines, {0, 0});
    const auto top = bench.input.visibleBytes();
    check(top && top->first == 0, "the range starts with the first row on screen");
    check(bench.input.visibleAt(top->second - 1) && !bench.input.visibleAt(top->second) && top->second < lines.size() / 2,
          "the range ends at the bottom of the view");
    (void)bench.input.inputArea()->dispatchAxis(100.0F, 100.0F, PointerAxis::Vertical, AxisSource::Wheel, 100.0, 0, 0,
                                                1.0F);
    while (bench.frames.hasActive()) (void)bench.frame();
    bench.input.layout(bench.renderer);
    const auto down = bench.input.visibleBytes();
    check(down && down->first > 0 && down->second > top->second, "the range follows the view");
  }

  // A rebuilt scene gives a keyed field its focus and caret back (a find field across a theme change).
  void rebuiltField() {
    InputDispatcher dispatcher;
    const auto build = [] {
      auto field = std::make_unique<Input>();
      field->setValue("needle");
      field->inputArea()->setTabFocusKey("find.query");
      return field;
    };
    auto first = build();
    dispatcher.setSceneRoot(first.get());
    dispatcher.setFocus(first->inputArea());
    first->selectRange(2, 2);
    auto kept = dispatcher.captureTabFocus();
    dispatcher.setSceneRoot(nullptr);
    first.reset();
    auto second = build();
    dispatcher.setSceneRoot(second.get());
    dispatcher.restoreTabFocus(std::move(kept));
    check(dispatcher.focusedArea() == second->inputArea(), "the field has the keyboard again");
    check(second->caret() == 2 && second->selectionAnchor() == 2, "the caret stays where it was");
    dispatcher.setSceneRoot(nullptr);
  }

  void followsAnotherField() {
    std::string text;
    for (int i = 0; i < 4000; ++i) text += "line " + std::to_string(i) + "\n";
    ScrollBench reader(text, {Snapshot(text).lineStart(2000), Snapshot(text).lineStart(2000)});
    DocumentInput writer(reader.doc, {0, 0});
    reader.input.follow();
    auto at = reader.input.selection().caret;
    const auto y = [&] {
      reader.input.layout(reader.renderer);
      const auto stop = reader.input.visibleAt(at);
      check(stop.has_value(), "the text a follower shows stays loaded");
      return stop->y;
    };
    const float before = y();
    const auto type = [&](const std::string& added) {
      writer.textInputApplyEdit({.commitText = added, .hasCommitText = true});
      at += added.size();
      check(reader.input.current() && reader.input.selection() == Selection{at, at}, "a follower's caret moves with its text");
      check(std::abs(y() - before) < 0.5F, "what a follower shows stays where it is");
    };
    type("new\nlines\nabove\n");
    // Inside the follower's page, above what it shows.
    const auto inside = reader.doc->text().lineStart(reader.doc->text().lineAt(at) - 30);
    writer.reveal({inside, inside});
    type("x\ny\n");
    type(std::string(100000, 'p') + "\n");
    check(reader.input.value().size() <= 16384, "a follower's page stays a page");

    reader.input.textInputApplyEdit({.preeditText = "ni", .preeditCursorBegin = 2, .preeditCursorEnd = 2, .hasPreedit = true});
    writer.textInputApplyEdit({.commitText = "more\n", .hasCommitText = true});
    at += 5;
    check(reader.input.composing() && reader.input.selection() == Selection{at, at}, "a follower keeps composing");
    reader.input.textInputApplyEdit({.commitText = "!", .hasCommitText = true, .hasPreedit = true});
    check(reader.doc->text().read(at, 7) == "!line 2", "and commits at its text");
  }

  void large() {
    const std::string body(1000000, 'm');
    auto doc = std::make_shared<Document>(body);
    DocumentInput input(doc, {999999,999999});
    check(input.value().size() <= 8192, "bounded unbroken line");
    input.textInputApplyEdit({.commitText = "终", .hasCommitText = true});
    check(doc->text().read(999999) == "终m", "edit end of long line");
    input.reveal({0,0});
    input.textInputApplyEdit({.commitText = "a\n", .hasCommitText = true});
    check(doc->text().lineStart(1) == 2 && doc->text().read(1000001) == "终m", "move viewport");
    check(input.history(false) && input.history(false) && doc->text().read() == body, "undo across pages");
    input.inputArea()->dispatchKey('a','a',KeyMod::Ctrl,true);
    input.textInputApplyEdit({.commitText="replacement",.hasCommitText=true});
    check(doc->text().read()=="replacement","select all replaces entire document, not visible page");
    check(input.history(false) && doc->text().read()==body,"undo large selection");
  }
}

void brackets() {
  using Pair = std::optional<std::pair<std::size_t, std::size_t>>;
  using desk::text::matchBracket;
  const std::string nested = "f(a(b)c)[x]{y}";
  check(matchBracket(nested, 2) == Pair{{1, 7}} && matchBracket(nested, 1) == Pair{{1, 7}}, "opener, caret before it");
  check(matchBracket(nested, 8) == Pair{{7, 1}}, "closer, caret after it");
  check(matchBracket(nested, 4) == Pair{{3, 5}} && matchBracket(nested, 6) == Pair{{5, 3}}, "inner pair");
  check(matchBracket(nested, 7) == Pair{{7, 1}}, "the closer at the caret when no bracket precedes it");
  check(matchBracket(nested, 9) == Pair{{8, 10}} && matchBracket(nested, 10) == Pair{{10, 8}}, "square pair");
  check(matchBracket("a(b]c)", 2) == Pair{{1, 5}}, "other bracket kinds do not nest");
  check(matchBracket("a(b", 2) == std::nullopt && matchBracket("a)b", 2) == std::nullopt, "no partner in page");
  check(matchBracket("ab cd", 2) == std::nullopt && matchBracket("", 0) == std::nullopt, "no bracket at caret");
  check(matchBracket("(a)", 0) == Pair{{0, 2}} && matchBracket("(a)", 3) == Pair{{2, 0}}, "page edges");
  check(matchBracket("(a)", 9) == std::nullopt, "caret outside page");
  check(matchBracket("(你)", 4) == Pair{{4, 0}}, "multi-byte text between");
  check(matchBracket(")(", 1) == std::nullopt, "wrong order has no partner");

  auto doc = std::make_shared<Document>("x (a [b] c) y");
  DocumentInput input(doc, {3, 3});
  check(input.matchingBrackets() == Pair{{2, 10}}, "the opener before the caret");
  input.reveal({11, 11});
  check(input.matchingBrackets() == Pair{{10, 2}}, "the closer before the caret");
  input.reveal({0, 0});
  check(input.matchingBrackets() == std::nullopt, "caret away from brackets");

  const auto filler = std::string(20000, 'a');
  auto big = std::make_shared<Document>("(" + filler + ")" + filler + "(" + filler + ")");
  DocumentInput page(big, {1, 1});
  check(page.matchingBrackets() == std::nullopt, "partner beyond the page is not found");
  DocumentInput far(big, {filler.size() + 2, filler.size() + 2});
  check(far.matchingBrackets() == std::nullopt, "closer whose opener is beyond the page");
  auto small = std::make_shared<Document>(std::string(9000, 'a') + "(b)");
  DocumentInput tail(small, {9003, 9003});
  const auto tailMatch = tail.matchingBrackets();
  check(tailMatch && tailMatch->first == 9002 && tailMatch->second == 9000, "offsets are document offsets, not page offsets");
}

TEST_MAIN(text_document) {
  brackets();
  indexing();
  differential();
  inputMethod();
  large();
  occurrences();
  acrossPages();
  splitPositions();
  joinedSteps();
  outsideCases();
  outsideApart();
  outsideAnywhere();
  typingRuns();
  typingInput();
  editFilter();
  scrolling();
  scrollLoadsAreReady();
  visibleRange();
  rebuiltField();
  followsAnotherField();
  return 0;
}
