// Two pages on one note: random edits through each, and the cases around sharing it.
#include "core/input/key_modifiers.h"
#include "page.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/text/document_input.h"

#include <cstdio>
#include <cstdlib>
#include <linux/input-event-codes.h>
#include <random>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  using desk::text::DocumentInput;
  using desk::text::Selection;
  using desk::text::Snapshot;

  std::string g_case = "start";

  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s (%s)\n", what, g_case.c_str());
      std::exit(1);
    }
  }

  DocumentInput* find(Node* node) {
    if (auto* field = dynamic_cast<DocumentInput*>(node)) {
      return field;
    }
    for (const auto& child : node->children()) {
      if (auto* field = find(child.get())) {
        return field;
      }
    }
    return nullptr;
  }

  struct Side {
    int edited = 0;
    std::vector<std::function<void(notes::Copied)>> copying;
    notes::Files waiting;
    std::unique_ptr<notes::Page> page;
    std::unique_ptr<Node> scene;

    Side() {
      page = std::make_unique<notes::Page>(
          "/notes",
          notes::PageEvents{
              .edited = [this] { ++edited; },
              .openLink = {},
              .copy = [this](std::vector<desk::notes::Attachment>, std::function<void(notes::Copied)> done) {
                copying.push_back(std::move(done));
              },
              .change = {},
              .pickPictures = {},
              .pastePicture = [this](notes::Files files) { waiting = std::move(files); },
          }
      );
      scene = page->build(520, 800);
    }

    [[nodiscard]] DocumentInput& field() const { return *find(scene.get()); }

    void type(const std::string& text) const { field().textInputApplyEdit({.commitText = text, .hasCommitText = true}); }

    void key(std::uint32_t symbol, std::uint32_t modifiers = 0) const {
      field().inputArea()->dispatchKey(symbol, 0, modifiers, true);
    }
  };

  void agree(const Side& a, const Side& b) {
    const std::string body = a.page->body();
    check(b.page->body() == body, "the two pages hold different texts");
    const Snapshot text(body);
    for (const Side* side : {&a, &b}) {
      DocumentInput& field = side->field();
      check(field.current(), "a page shows an old text");
      const Selection view = field.selection();
      check(view.anchor <= text.size() && view.caret <= text.size(), "a selection lies outside the text");
      check(text.boundary(view.anchor) && text.boundary(view.caret), "a caret cuts a character");
      if (!field.composing()) {
        check(
            field.firstByte() <= body.size() && body.compare(field.firstByte(), field.value().size(), field.value()) == 0,
            "a field holds other text than the note"
        );
      }
    }
  }

  std::size_t at(const std::string& body, std::mt19937& random) {
    const Snapshot text(body);
    std::size_t byte = random() % (body.size() + 1);
    while (!text.boundary(byte)) {
      --byte;
    }
    return byte;
  }

  void randomly() {
    const std::vector<std::string> words{"a", "word ", "é", "漢字", " ", "\n", "- ", "# ", "[ ] ", "==", "@2026-12-24 ", "#key"};
    std::mt19937 random(20261224);
    for (int round = 0; round < 300; ++round) {
      Side a, b;
      std::string start = "# Title\n\nfirst line\n- [ ] a task #key\n";
      if (round % 5 == 0) {
        for (int i = 0; i < 2000; ++i) {
          start += "a line of a long note, number " + std::to_string(i) + "\n";
        }
      }
      a.page->show(start, "/notes", true, 1);
      b.page->share(*a.page);
      agree(a, b);
      for (int step = 0; step < 80; ++step) {
        Side& by = random() % 2 != 0 ? a : b;
        Side& other = &by == &a ? b : a;
        const std::string before = a.page->body();
        const int edited = by.edited;
        const int others = other.edited;
        const auto kind = static_cast<unsigned>(random() % 10);
        g_case = "round " + std::to_string(round) + " step " + std::to_string(step) + " kind " + std::to_string(kind);
        bool typed = true;
        switch (kind) {
        case 0:
          by.field().reveal({at(before, random), at(before, random)});
          typed = false;
          break;
        case 1:
        case 2:
          by.type(words[random() % words.size()]);
          break;
        case 3:
          by.key(random() % 2 != 0 ? XKB_KEY_BackSpace : XKB_KEY_Return);
          break;
        case 4:
          by.key(XKB_KEY_z, KeyMod::Ctrl);
          break;
        case 5:
          by.key(XKB_KEY_y, KeyMod::Ctrl);
          break;
        case 6: {
          std::string next = before;
          const std::size_t from = at(next, random);
          std::size_t to = at(next, random);
          to = std::max(from, std::min(to, from + 40));
          while (!Snapshot(before).boundary(to)) {
            ++to;
          }
          next.replace(from, to - from, words[random() % words.size()]);
          by.page->adopt(next);
          check(by.page->body() == next, "adopt did not take");
          other.page->adopt(next);
          typed = false;
          break;
        }
        case 7:
          by.field().textInputApplyEdit({.preeditText = "ni", .preeditCursorBegin = 2, .preeditCursorEnd = 2, .hasPreedit = true});
          typed = false;
          break;
        case 8:
          by.type(std::string(1 + random() % 9000, 'x') + "\n");
          break;
        default:
          by.type("");
          break;
        }
        check(other.edited == others, "edited() came from a page nobody typed in");
        if (typed && a.page->body() != before && kind != 4 && kind != 5) {
          check(by.edited > edited, "a typed change was not reported");
        }
        agree(a, b);
      }
    }
  }

  void carets() {
    g_case = "carets";
    Side a, b;
    a.page->show("one two three", "/notes", true, 1);
    b.page->share(*a.page);

    b.field().reveal({8, 8});
    a.field().reveal({0, 0});
    a.type("zero ");
    check(b.field().selection() == Selection{13, 13}, "a caret after an insertion moves with its text");

    b.field().reveal({11, 11});
    a.field().reveal({9, 12});
    a.type("2");
    check(a.page->body() == "zero one 2 three", "the replaced range");
    check(b.field().selection() == Selection{10, 10}, "a caret inside a replaced range ends after the replacement");

    g_case = "composition";
    b.field().reveal({16, 16});
    b.field().textInputApplyEdit({.preeditText = "ni", .preeditCursorBegin = 2, .preeditCursorEnd = 2, .hasPreedit = true});
    a.field().reveal({0, 0});
    a.type(">");
    check(b.field().composing() && b.field().value() == ">zero one 2 threeni", "a composition stays open, at its text");
    check(b.page->body() == ">zero one 2 three", "a composition is not part of the note");
    b.field().textInputApplyEdit({.commitText = "!", .hasCommitText = true, .hasPreedit = true});
    check(a.page->body() == ">zero one 2 three!", "the commit goes where the composition stood");
    agree(a, b);
  }

  void history() {
    g_case = "history";
    Side a, b;
    a.page->show("text", "/notes", true, 1);
    b.page->share(*a.page);
    a.field().reveal({4, 4});
    a.type(" from a");
    b.key(XKB_KEY_z, KeyMod::Ctrl);
    check(a.page->body() == "text" && b.page->body() == "text", "the other page undoes it");
    a.key(XKB_KEY_y, KeyMod::Ctrl);
    check(b.page->body() == "text from a", "and the first redoes it");
    a.page->adopt("text from a, merged");
    b.page->adopt("text from a, merged");
    b.key(XKB_KEY_z, KeyMod::Ctrl);
    check(a.page->body() == "text from a", "a merge is one step");
    agree(a, b);

    g_case = "not UTF-8";
    a.page->adopt("broken \xff");
    check(a.page->body() == "broken \xff" && b.page->body() == "broken \xff", "both pages show it");
    b.field().reveal({0, 0});
    b.type("x");
    check(a.page->body() == "broken \xff", "and neither writes into it");
  }

  void showAndClose() {
    g_case = "show while shared";
    Side a, b;
    a.page->show("shared", "/notes", true, 1);
    b.page->share(*a.page);
    b.page->show("own", "/notes", true, 2);
    b.field().reveal({3, 3});
    b.type(" text");
    check(a.page->body() == "shared" && b.page->body() == "own text", "show() ends the sharing");
    b.page->share(*a.page);
    a.page->show("another", "/notes", true, 3);
    check(b.page->body() == "shared", "the other page keeps the document");
    b.field().reveal({6, 6});
    b.type("!");
    check(a.page->body() == "another" && b.page->body() == "shared!", "and writes it alone");

    for (const bool first : {true, false}) {
      g_case = first ? "the first page closes" : "the second page closes";
      auto one = std::make_unique<Side>();
      auto two = std::make_unique<Side>();
      one->page->show("kept", "/notes", true, 1);
      two->page->share(*one->page);
      auto& gone = first ? one : two;
      auto& stays = first ? two : one;
      // The page goes, its scene a moment later, as a window closes.
      gone->page.reset();
      stays->field().reveal({4, 4});
      stays->type(" on");
      stays->page->setRoom(100);
      stays->page->moved("/notes/Work");
      stays->page->refresh();
      gone.reset();
      stays->type(" and on");
      stays->key(XKB_KEY_z, KeyMod::Ctrl);
      check(stays->page->body().starts_with("kept"), "the remaining page goes on");
    }
  }

  void lateFiles() {
    g_case = "a copy running while its page closes";
    for (const bool before : {false, true}) {
      auto one = std::make_unique<Side>();
      auto two = std::make_unique<Side>();
      one->page->show("words\n", "/notes", true, 1);
      two->page->share(*one->page);
      one->field().reveal({5, 5});
      one->key(XKB_KEY_v, KeyMod::Ctrl);
      check(static_cast<bool>(one->waiting), "the paste key asks for a picture");
      const notes::Files files = one->waiting;
      std::function<void(notes::Copied)> done;
      Side* copier = one.get();
      if (before) {
        // Closed before the clipboard answered: the page that stays takes the file.
        one.reset();
        copier = two.get();
      }
      files({{.source = {}, .name = "a.png", .bytes = "png"}});
      check(copier->copying.size() == 1, "the file is copied");
      done = copier->copying.front();
      one.reset();
      done(std::vector<std::filesystem::path>{".files/a.png"});
      check(two->page->body() == "words\n![a.png](.files/a.png)\n", "the page that stays names the file");
      check(two->edited == 1, "and reports the edit");
    }
  }

  // Where reveal() puts the caret: the line with that text nearest the place it was, behind its words.
  void revealing() {
    g_case = "reveal";
    const std::string body = "# Plan\n- [ ] milk @2026-12-24 #key\nrice\n- [ ] milk\n";
    const std::size_t first = body.find("milk") + 4;
    const std::size_t second = body.rfind("milk") + 4;
    Side one;
    const auto caret = [&one] { return one.field().selection().caret; };
    one.page->show(body, "/notes", true, 1);
    one.page->reveal({"- [ ] milk @2026-12-24 #key", 1});
    check(caret() == first, "the caret stands at the end of the words, before the marks");
    one.page->reveal({"- [ ] milk", 0});
    check(caret() == second, "a changed line is not taken for the one with other text");
    one.page->show("milk\nrice\nmilk\nrice\n", "/notes", true, 2);
    one.page->reveal({"milk", 3});
    check(caret() == 14, "of two lines with that text, the nearest");
    one.page->reveal({"gone", 1});
    check(caret() == 0, "a line that is gone leads to the top");

    // A page that was never built keeps the place for its first view, through a change of the note.
    Side other;
    notes::Page later("/notes", {});
    other.page->show("a\nb\nc\n", "/notes", true, 3);
    later.share(*other.page);
    later.reveal({"c", 2});
    other.page->adopt("new\na\nb\nc\n");
    later.setSmall(true);
    const std::unique_ptr<Node> scene = later.build(304, 296);
    check(find(scene.get())->selection().caret == 9, "the first view starts at the revealed line");
  }

} // namespace

int main() {
  carets();
  history();
  showAndClose();
  lateFiles();
  revealing();
  randomly();
  std::puts("page_share: ok");
}
