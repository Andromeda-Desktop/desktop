// Two pages on one note: random edits through each, and the cases around sharing it.
#include "core/input/key_modifiers.h"
#include "library.h"
#include "notes/store.h"
#include "open_note.h"
#include "page.h"
#include "page_marks.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/text/document_input.h"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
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
    std::function<void()> tell; // what the window does with an edit
    std::vector<std::function<void(notes::Copied)>> copying;
    notes::Files waiting;
    std::unique_ptr<notes::Page> page;
    std::unique_ptr<Node> scene;

    Side() {
      page = std::make_unique<notes::Page>(
          "/notes",
          notes::PageEvents{
              .edited =
                  [this] {
                    ++edited;
                    if (tell) {
                      tell();
                    }
                  },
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
    check(a.page->body() == "text, merged", "a merge is no step: undo takes back what was typed before it");
    a.key(XKB_KEY_y, KeyMod::Ctrl);
    check(b.page->body() == "text from a, merged", "and redo brings that back");
    agree(a, b);

    g_case = "not UTF-8";
    a.page->adopt("broken \xff");
    check(a.page->body() == "broken \xff" && b.page->body() == "broken \xff", "both pages show it");
    b.field().reveal({0, 0});
    b.type("x");
    check(a.page->body() == "broken \xff", "and neither writes into it");
  }

  // A line written into the file while the note is open: read back, merged into the page, and still in the file after
  // Ctrl+Z and the save that follows.
  void outsideLineStays() {
    g_case = "outside line and undo";
    std::string pattern = (std::filesystem::temp_directory_path() / "page-share-XXXXXX").string();
    check(mkdtemp(pattern.data()) != nullptr, "a folder for the note");
    const std::filesystem::path folder = pattern;
    const std::filesystem::path file = folder / "Plan.md";
    std::ofstream(file) << "# Plan\n\nfirst\n";
    const auto slurp = [&file] {
      std::ifstream in(file, std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };

    desk::notes::Store store(folder, [](const std::filesystem::path&, std::string_view) { return false; });
    Side one;
    notes::OpenNotes open([&one](notes::View) { return one.page->body(); }, folder);
    std::deque<notes::Job> waiting;
    std::vector<notes::SessionId> timers;
    const std::function<void(notes::Jobs)> run = [&](notes::Jobs jobs) {
      for (notes::Job& job : jobs) {
        waiting.push_back(std::move(job));
      }
    };
    // Every job asked for so far, and every timer they set.
    const auto settle = [&] {
      while (!waiting.empty() || !timers.empty()) {
        if (waiting.empty()) {
          const notes::SessionId id = timers.back();
          timers.pop_back();
          run(open.timer(id));
          continue;
        }
        notes::Job job = std::move(waiting.front());
        waiting.pop_front();
        if (const auto* timer = std::get_if<notes::TimerJob>(&job)) {
          timers.push_back(timer->id);
        } else if (auto* adopt = std::get_if<notes::AdoptJob>(&job)) {
          one.page->adopt(std::move(adopt->body));
        } else if (const auto* load = std::get_if<notes::ReadJob>(&job)) {
          const auto read = store.load(load->path);
          check(read.has_value(), "the note is read");
          run(open.read(load->id, read->text));
        } else if (const auto* save = std::get_if<notes::SaveJob>(&job)) {
          const auto saved = notes::saveNote(store, save->path, save->base, save->next);
          check(saved.has_value(), "the note is written");
          run(open.saved(save->id, saved->text));
        }
      }
    };

    const auto loaded = store.load("Plan.md");
    check(loaded.has_value(), "the note is there");
    run(open.show("Plan.md", loaded->text, true));
    one.page->show(open.shownBody(), folder, true, 1);
    one.tell = [&] { run(open.edited()); };
    one.page->toEnd();
    one.type("typed\n");
    settle();
    check(slurp().find("typed") != std::string::npos, "the typing is saved");

    std::ofstream(file, std::ios::app) << "- captured\n";
    run(open.changed("Plan.md"));
    settle();
    check(one.page->body().find("- captured") != std::string::npos, "the page shows the captured line");

    one.key(XKB_KEY_z, KeyMod::Ctrl);
    settle();
    const std::string written = slurp();
    std::filesystem::remove_all(folder);
    check(written.find("typed") == std::string::npos, "undo took back the typing");
    check(written.find("- captured\n") != std::string::npos, "and the file still has the captured line");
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

  // The times of a note's lines, each written once and recognized as its line's mark as long as its text stands.
  const std::vector<std::string> kTimes{
      "@2026-12-24 09:00", "@2026-12-25 10:01", "@2026-12-26 11:02", "@2026-12-27 12:03", "@2026-12-28 13:04"
  };

  std::string marksKept(const std::string& body) {
    const std::vector<notes::marks::Line> lines = notes::marks::parse(body);
    for (const std::string& time : kTimes) {
      const std::size_t at = body.find(time);
      if (at == std::string::npos) {
        continue;
      }
      const notes::marks::Line& line = lines[notes::marks::lineAt(lines, at)];
      const std::string content = body.substr(line.first, line.end - line.first);
      // A line has one time: of two that a join brought together, one is words.
      if (!line.code && !line.whenMark && content.find("@20") == content.rfind("@20")) {
        return time;
      }
    }
    for (const notes::marks::Line& line : lines) {
      const std::string content = body.substr(line.first, line.end - line.first);
      if (!line.code && !line.keyMark && content.ends_with("#key")) {
        return "#key";
      }
    }
    return {};
  }

  // Whether every byte of `before` still stands in `after`, in order.
  bool keeps(const std::string& before, const std::string& after) {
    std::size_t at = 0;
    for (const char c : after) {
      if (at < before.size() && before[at] == c) {
        ++at;
      }
    }
    return at == before.size();
  }

  // Where a click can put the caret: in a line's words, or behind all of it.
  std::size_t clickable(const std::string& body, std::mt19937& random) {
    const std::vector<notes::marks::Line> lines = notes::marks::parse(body);
    const notes::marks::Line& line = lines[random() % lines.size()];
    if (random() % 3 == 0 || line.shownEnd <= line.words) {
      return random() % 2 == 0 ? line.end : line.shownEnd;
    }
    const Snapshot text(body);
    std::size_t byte = line.words + random() % (line.shownEnd - line.words + 1);
    while (!text.boundary(byte)) {
      --byte;
    }
    return byte;
  }

  // Typing, deleting, undo and outside changes by two pages on one note: typed text stays, and a time stays a time
  // unless its own characters went.
  void marksStay() {
    std::mt19937 random(20261225);
    std::size_t steps = 0;
    for (int round = 0; round < 400; ++round) {
      Side a, b;
      std::string start = "# Title\n\n";
      start += "- [ ] alpha " + kTimes[0] + "\n- beta " + kTimes[1] + " #key\ngamma " + kTimes[2] + " delta\n";
      start += "- [ ] " + kTimes[3] + "\n==lit== words " + kTimes[4] + "\nlast\n";
      a.page->show(start, "/notes", true, 1);
      b.page->share(*a.page);
      std::string trail;
      for (int step = 0; step < 60; ++step, ++steps) {
        Side& by = random() % 2 != 0 ? a : b;
        Side& other = &by == &a ? b : a;
        if (random() % 2 == 0) {
          const std::size_t caret = clickable(a.page->body(), random);
          by.field().reveal({caret, caret});
          trail += " click " + std::to_string(caret) + (&by == &a ? "a" : "b") + ";";
        }
        const std::string before = a.page->body();
        if (random() % 8 == 0) {
          const std::size_t anchor = clickable(before, random);
          const std::size_t caret = clickable(before, random);
          by.field().reveal({anchor, caret});
          trail += " select " + std::to_string(anchor) + "-" + std::to_string(caret) + ";";
        }
        const Selection view = by.field().selection();
        const std::string token = "t" + std::to_string(step) + "z";
        const auto kind = static_cast<unsigned>(random() % 9);
        trail += std::string(&by == &a ? " a" : " b") + std::to_string(kind) + "@" + std::to_string(view.caret) + ";";
        g_case = "marks round " + std::to_string(round) + " step " + std::to_string(step) + ":" + trail;
        bool typing = false;
        switch (kind) {
        case 0:
          by.type(token);
          typing = true;
          break;
        case 1:
          by.type(random() % 2 == 0 ? " " : " " + token);
          typing = true;
          break;
        case 2: {
          // Enter on an item with nothing in it takes its mark away.
          const std::vector<notes::marks::Line> lines = notes::marks::parse(before);
          const notes::marks::Line& line = lines[notes::marks::lineAt(lines, view.caret)];
          typing = line.words != line.shownEnd || line.words == line.first || line.whenMark || line.keyMark;
          by.key(XKB_KEY_Return);
          break;
        }
        case 3:
          by.key(XKB_KEY_BackSpace);
          break;
        case 4:
          by.key(XKB_KEY_Delete);
          break;
        case 5:
          by.key(XKB_KEY_z, KeyMod::Ctrl);
          break;
        case 6:
          by.key(XKB_KEY_y, KeyMod::Ctrl);
          break;
        case 7: {
          // Another program writes words or a line.
          const std::vector<notes::marks::Line> lines = notes::marks::parse(before);
          const notes::marks::Line& line = lines[random() % lines.size()];
          std::string next = before;
          next.insert(line.words, random() % 3 == 0 ? token + "\n" : token + " ");
          by.page->adopt(next);
          other.page->adopt(next);
          typing = true;
          break;
        }
        default:
          by.field().textInputApplyEdit(
              {.preeditText = "ni", .preeditCursorBegin = 2, .preeditCursorEnd = 2, .hasPreedit = true}
          );
          by.type(token);
          typing = true;
          break;
        }
        const std::string after = a.page->body();
        if (typing && view.anchor == view.caret && !keeps(before, after)) {
          std::fprintf(stderr, "before:\n%s\nafter:\n%s\n", before.c_str(), after.c_str());
          check(false, "typed text was lost");
        }
        if (const std::string lost = marksKept(after); !lost.empty()) {
          std::fprintf(stderr, "before:\n%s\nafter:\n%s\n", before.c_str(), after.c_str());
          check(false, "a time turned into plain text");
        }
        agree(a, b);
      }
    }
    std::printf("page_share: %zu random steps around time marks\n", steps);
  }

} // namespace

int main() {
  marksStay();
  carets();
  history();
  outsideLineStays();
  showAndClose();
  lateFiles();
  revealing();
  randomly();
  std::puts("page_share: ok");
}
