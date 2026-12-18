#include "ui/text/document_input.h"

#include "render/scene/accessible.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "render/scene/input_area.h"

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

  void scrolledAway() {
    auto doc = std::make_shared<Document>(std::string(40000, 'a'));
    DocumentInput input(doc, {10,20});
    check(input.firstByte() == 0, "window starts at the selection");
    check(input.scrollWindow(true) && input.firstByte() > 0, "wheel scrolls the window past its page");
    check(input.selection() == Selection{10,20}, "scrolling keeps the selection");
    input.inputArea()->dispatchKey(XKB_KEY_Right, 0, 0, true);
    check(input.selection() == Selection{20,20} && input.firstByte() == 0, "a key returns to the selection");
    check(input.scrollWindow(true) && input.selectedText().empty(), "a caret is not a selection");
    input.textInputApplyEdit({.commitText = "b", .hasCommitText = true});
    check(doc->text().read(20, 1) == "b" && input.firstByte() == 0, "typing edits at the caret, not at the window");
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
  typingRuns();
  typingInput();
  editFilter();
  scrolledAway();
}
