#include "ui/text/document_input.h"

#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/pointer_axis.h"
#include "platform/input_events.h"
#include "render/scene/input_area.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>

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
    TextMetrics measureGlyph(char32_t, float) override { return {}; }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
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

int main() {
  brackets();
  indexing();
  differential();
  inputMethod();
  large();
  occurrences();
  acrossPages();
  splitPositions();
  joinedSteps();
  typingRuns();
  typingInput();
  editFilter();
  scrolling();
  followsAnotherField();
}
