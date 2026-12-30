#include "notes/attach.h"
#include "notes/index.h"
#include "notes/merge.h"
#include "notes/note.h"
#include "notes/store.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <sys/xattr.h>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;
  using namespace desk::notes;

  const std::atomic<bool> kGo = false;

  std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  void spit(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
  }

  struct Folder {
    fs::path base;
    fs::path root;
    Index index;
    Store store;

    explicit Folder(std::string_view name)
        : base(fs::path("/var/tmp/agent/notes-store-run") / (std::string(name) + "-" + std::to_string(getpid()))),
          root(base / "Notes"), index(root, base / "cache" / "index"),
          store(root, [this](const fs::path& note, std::string_view id) { return index.isCopy(note, id); }) {
      fs::remove_all(base);
      fs::create_directories(base);
    }
    ~Folder() { fs::remove_all(base); }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    std::string text(const fs::path& note) const { return slurp(root / note); }
    std::vector<std::string> hidden() const {
      std::vector<std::string> found;
      for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const std::string name = entry.path().filename().string();
        if (name.starts_with(".part-") || name.starts_with(".swap-")) {
          found.push_back(name);
        }
      }
      return found;
    }
  };

  void checkBytes() {
    const std::vector<std::string> texts = {
        "",
        "one",
        "one\ntwo\n",
        "one\r\ntwo\r\n\r\n",
        "one\r\ntwo\nthree",
        "\xef\xbb\xbf# Title\n",
        "---\ntags:\n  - a\n  - b\n# comment\nid: x\nzeta: 1\n---\nbody",
        "---\r\nid: x\r\n---\r\n",
        "---\nnot front matter\n---\n",
        "---\n- [ ] a list between two rules\n---\n",
        "---\nid: never closed\n",
        "\xff\xfe bad \xc3\n",
        std::string("nul \0 byte\n", 11),
        "```\n# not a heading\n- [ ] not a check\n",
    };
    for (const std::string& text : texts) {
      const Note note = Note::parse(text);
      TEST_CHECK(note.text() == text);
      std::string rebuilt{note.frontMatter()};
      for (const Line& line : note.lines()) {
        rebuilt += line.content + line.ending;
      }
      TEST_CHECK(rebuilt == text);
    }
    TEST_CHECK(Note::parse("---\nnot front matter\n---\n").frontMatter().empty());
    TEST_CHECK(Note::parse("---\n- [ ] a\n---\n").frontMatter().empty());
    TEST_CHECK(Note::parse("---\nid: never closed\n").frontMatter().empty());
  }

  void checkMarks() {
    const Note note = Note::parse(
        "# Trip ==to== Santorini\n- [ ] book @2026-12-24 16:00 #key\n  - [X] pack\n- sunrise ==not sunset== `==code==`\n"
        "plain @2026-02-30 @2026-03-01 issue#key\n```\n- [ ] in code #key\n```\n"
    );
    const auto& lines = note.lines();
    TEST_CHECK(lines[0].kind == LineKind::Heading);
    TEST_CHECK(plainText(lines[0]) == "Trip to Santorini");
    TEST_CHECK(lines[0].highlights == (std::vector<Range>{{9, 11}}));
    TEST_CHECK(lines[1].kind == LineKind::Check && !lines[1].done && lines[1].key);
    TEST_CHECK(lines[1].when && lines[1].when->time == std::chrono::minutes(16 * 60));
    TEST_CHECK(lines[1].when->date == std::chrono::year(2026) / 12 / 24);
    TEST_CHECK(plainText(lines[1]) == "book");
    TEST_CHECK(lines[2].kind == LineKind::Check && lines[2].done && !lines[2].key);
    TEST_CHECK(lines[3].kind == LineKind::Bullet && lines[3].highlights.size() == 1);
    TEST_CHECK(lines[4].kind == LineKind::Text && !lines[4].key);
    TEST_CHECK(lines[4].when && lines[4].when->date == std::chrono::year(2026) / 3 / 1 && !lines[4].when->time);
    TEST_CHECK(lines[6].code && lines[6].kind == LineKind::Text && !lines[6].key);
    TEST_CHECK(note.title("file") == "Trip to Santorini");
    TEST_CHECK(Note::parse("\n\n- first line\n## second\n").title("file") == "first line");
    TEST_CHECK(Note::parse("intro\n# Real\n").title("file") == "Real");
    TEST_CHECK(Note::parse("\n  \n").title("file") == "file");
  }

  void checkEdits() {
    Note note = Note::parse("---\r\nzeta: 1\r\nalpha: 2\r\n---\r\n- [ ] milk\r\ncall Ravi #key");
    TEST_CHECK(note.setDone(0, true));
    TEST_CHECK(note.setKey(0, true));
    TEST_CHECK(note.setKey(1, false));
    TEST_CHECK(note.setWhen(1, When{std::chrono::year(2026) / 12 / 24, std::chrono::minutes(9 * 60 + 5)}));
    TEST_CHECK(note.text() == "---\r\nzeta: 1\r\nalpha: 2\r\n---\r\n- [x] milk #key\r\ncall Ravi @2026-12-24 09:05");
    TEST_CHECK(note.setWhen(1, std::nullopt));
    TEST_CHECK(note.setKey(1, true));
    TEST_CHECK(note.setWhen(1, When{std::chrono::year(2027) / 1 / 2, std::nullopt}));
    TEST_CHECK(note.lines()[1].content == "call Ravi @2027-01-02 #key");
    TEST_CHECK(note.addLine(2, "bye"));
    TEST_CHECK(note.text().ends_with("#key\r\nbye"));
    TEST_CHECK(note.addLine(0, "top"));
    TEST_CHECK(note.lines()[0].content == "top" && note.lines()[0].ending == "\r\n");
    TEST_CHECK(!note.setContent(0, "two\nlines"));
    TEST_CHECK(!note.setContent(99, "x"));
    TEST_CHECK(!note.setDone(0, true));
    TEST_CHECK(!note.setContent(0, "\xff"));

    TEST_CHECK(note.setDesktop("cream"));
    const auto id = note.field("id");
    TEST_CHECK(id.has_value() && id->size() == 36);
    TEST_CHECK(note.field("desktop") == "cream");
    TEST_CHECK(note.frontMatter().starts_with("---\r\nzeta: 1\r\nalpha: 2\r\nid: "));
    TEST_CHECK(note.setDesktop(std::nullopt));
    TEST_CHECK(!note.field("desktop") && note.field("id") == id);

    Note bare = Note::parse("words");
    TEST_CHECK(bare.setField("deleted", "2026-12-23T00:00:00Z My \"own\": notebook"));
    TEST_CHECK(bare.field("deleted") == "2026-12-23T00:00:00Z My \"own\": notebook");
    TEST_CHECK(bare.setField("deleted", std::nullopt));
    TEST_CHECK(bare.text() == "words");

    const std::string invalid = "- [ ] caf\xe9\n";
    Note latin = Note::parse(invalid);
    TEST_CHECK(!latin.editable());
    TEST_CHECK(!latin.setDone(0, true) && !latin.addLine(1, "x") && !latin.setDesktop("cream"));
    TEST_CHECK(!latin.setKey(0, true) && !latin.setContent(0, "x") && !latin.setWhen(0, std::nullopt));
    TEST_CHECK(latin.text() == invalid);

    Note huge = Note::parse(std::string(kMaxEditableBytes + 1, 'a'));
    TEST_CHECK(!huge.editable() && !huge.addLine(0, "x") && huge.text().size() == kMaxEditableBytes + 1);
  }

  void checkMerge() {
    TEST_CHECK(merge("a\nb\n", "a\nb\nc\n", "z\na\nb\n") == "z\na\nb\nc\n");
    TEST_CHECK(merge("a\nb\nc\n", "a\nOURS\nc\n", "a\nTHEIRS\nc\n") == "a\nTHEIRS\nOURS\nc\n");
    TEST_CHECK(merge("a\nb\n", "a\nsame\n", "a\nsame\n") == "a\nsame\n");
    TEST_CHECK(merge("a\n", "a\nx\ny\n", "a\nx\nz\n") == "a\nx\nz\ny\n");
    TEST_CHECK(merge("a\nb\nc\n", "a\nc\n", "a\nb\nc\nd\n") == "a\nc\nd\n");
    TEST_CHECK(merge("a\nb\n", "b\n", "a\nB\n") == "B\n");
    TEST_CHECK(merge("a\nb\n", "a\n", "a\nb changed\n") == "a\nb changed\n");
    // One side checked a line, the other checked it and wrote under it: the check appears once.
    TEST_CHECK(
        merge("h\nold\n- [x] m\n", "h\nold\n- [ ] m\n", "h\n- [ ] m\n- n\n") == "h\n- [ ] m\n- n\n"
    );
    // Endings alone are no change.
    TEST_CHECK(merge("a\nb\n", "a\nb\nc\n", "a\r\nb\r\n") == "a\r\nb\r\nc\r\n");
    TEST_CHECK(merge("a\nb", "a\nb\nc", "A\nb") == "A\nb\nc");
    TEST_CHECK(merge("a", "a\nb\n", "A") == "A\nb\n");
    TEST_CHECK(
        merge("---\nid: x\n---\nt\n", "---\nid: x\ndesktop: dark\n---\nt\n", "---\nid: x\ntags: a\n---\nt\n")
        == "---\nid: x\ntags: a\ndesktop: dark\n---\nt\n"
    );
    TEST_CHECK(
        merge("---\ndesktop: a\n---\n", "---\ndesktop: ours\n---\n", "---\ndesktop: theirs\n---\n")
        == "---\ndesktop: ours\n---\n"
    );
    TEST_CHECK(merge("t\n", "---\ndesktop: a\nid: q\n---\nt\n", "t\nmore\n") == "---\ndesktop: a\nid: q\n---\nt\nmore\n");
    TEST_CHECK(combine("a\nb\nc\n", "a\nx\nc\n") == "a\nx\nb\nc\n");

    // A rewrite past the exact diff still keeps every line.
    std::string base;
    std::string ours;
    std::string theirs;
    for (int i = 0; i < 3000; ++i) {
      base += "line " + std::to_string(i) + "\n";
      ours += (i % 2 == 0 ? "ours " : "line ") + std::to_string(i) + "\n";
      theirs += (i % 3 == 0 ? "theirs " : "line ") + std::to_string(i) + "\n";
    }
    const std::string merged = merge(base, ours, theirs);
    for (int i = 0; i < 3000; ++i) {
      if (i % 2 == 0) {
        TEST_CHECK(merged.contains("ours " + std::to_string(i) + "\n"));
      }
      if (i % 3 == 0) {
        TEST_CHECK(merged.contains("theirs " + std::to_string(i) + "\n"));
      }
    }
  }

  void checkNames() {
    TEST_CHECK(safeFileName("a/b\\c") == "a-b\\c");
    TEST_CHECK(safeFileName("../../etc/passwd") == "-..-etc-passwd");
    TEST_CHECK(safeFileName(" . .hidden") == "hidden");
    TEST_CHECK(safeFileName("bell\x07 del\x7f c1\xc2\x85 nul") == "bell del c1 nul");
    TEST_CHECK(safeFileName("bad \xff utf8") == "bad  utf8");
    TEST_CHECK(safeFileName("...") == "Untitled");
    std::string longTitle;
    for (int i = 0; i < 100; ++i) {
      longTitle += "\xe0\xa4\x95";
    }
    TEST_CHECK(safeFileName(longTitle) == longTitle.substr(0, 180));
    TEST_CHECK(safeFileName("a" + longTitle) == "a" + longTitle.substr(0, 177));
  }

  void checkFiles() {
    Folder folder("files");
    Store& store = folder.store;
    TEST_CHECK(!fs::exists(folder.root));

    const auto first = store.create("Work", "# Plan\nbody\n");
    TEST_CHECK(first && first->path == "Work/Plan.md");
    const Note created = Note::parse(first->text);
    TEST_CHECK(created.field("id") && created.field("created"));
    const auto second = store.create("Work", "# Plan\n");
    TEST_CHECK(second && second->path == "Work/Plan 2.md");
    const auto untitled = store.create("", "");
    TEST_CHECK(untitled && untitled->path == "Untitled.md");
    const auto escaping = store.create("../out", "# ../../x\n");
    TEST_CHECK(escaping && escaping->path == "-out/-..-x.md");

    // The file follows the title only when asked.
    Note renamed = Note::parse(second->text);
    TEST_CHECK(renamed.setContent(0, "# Plan B"));
    const auto saved = store.save(second->path, second->text, renamed.text());
    TEST_CHECK(saved && saved->path == "Work/Plan 2.md");
    TEST_CHECK(store.followTitle(saved->path) == fs::path("Work/Plan B.md"));
    TEST_CHECK(store.followTitle("Work/Plan B.md") == fs::path("Work/Plan B.md"));
    spit(folder.root / "Work/Other.md", "# Plan\n");
    TEST_CHECK(store.followTitle("Work/Other.md") == fs::path("Work/Plan 2.md"));
    TEST_CHECK(store.followTitle("Work/Plan 2.md") == fs::path("Work/Plan 2.md"));

    TEST_CHECK(store.move("Work/Plan 2.md", "Home") == fs::path("Home/Plan 2.md"));
    TEST_CHECK(store.move("Home/Plan 2.md", "Home") == fs::path("Home/Plan 2.md"));

    const std::string before = folder.text("Work/Plan.md");
    const auto removed = store.remove("Work/Plan.md");
    TEST_CHECK(removed == fs::path(".deleted/Plan.md") && !fs::exists(folder.root / "Work/Plan.md"));
    TEST_CHECK(Note::parse(folder.text(*removed)).field("deleted")->ends_with("Z Work"));
    TEST_CHECK(store.remove(*removed).error() == Failure::Outside);
    fs::remove_all(folder.root / "Work");
    TEST_CHECK(store.restore(*removed) == fs::path("Work/Plan.md"));
    TEST_CHECK(folder.text("Work/Plan.md") == before);
    TEST_CHECK(store.deleteForever("Work/Plan.md").error() == Failure::Outside);
    const auto again = store.remove("Work/Plan.md");
    TEST_CHECK(again && store.deleteForever(*again).has_value() && !fs::exists(folder.root / *again));

    // A note that cannot be rewritten is moved as it is.
    const std::string latin = "caf\xe9\n";
    spit(folder.root / "Work/latin.md", latin);
    const auto kept = store.remove("Work/latin.md");
    TEST_CHECK(kept == fs::path(".deleted/Work/latin.md") && folder.text(*kept) == latin);
    TEST_CHECK(store.restore(*kept) == fs::path("Work/latin.md") && folder.text("Work/latin.md") == latin);
    TEST_CHECK(store.load("Work/latin.md")->text == latin);
    TEST_CHECK(store.save("Work/latin.md", latin, "cafe\n").error() == Failure::Refused);
    TEST_CHECK(store.edit("Work/latin.md", AddLine{std::nullopt, "x"}).error() == Failure::Refused);
    TEST_CHECK(folder.text("Work/latin.md") == latin);

    // Rewriting keeps the mode and the tags Files sets.
    spit(folder.root / "mode.md", "a\n");
    fs::permissions(folder.root / "mode.md", fs::perms::owner_read | fs::perms::owner_write);
    const fs::path tagged = folder.root / "mode.md";
    TEST_CHECK(::setxattr(tagged.c_str(), "user.xdg.tags", "Work", 4, 0) == 0);
    TEST_CHECK(store.save("mode.md", "a\n", "b\n"));
    TEST_CHECK(fs::status(tagged).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
    char tags[8] = {};
    TEST_CHECK(::getxattr(tagged.c_str(), "user.xdg.tags", tags, sizeof tags) == 4);
    TEST_CHECK(std::string_view(tags, 4) == "Work");
    TEST_CHECK(folder.hidden().empty());
  }

  void checkAttach() {
    Folder folder("attach");
    const fs::path& root = folder.root;
    spit(folder.base / "from/a b.png", "one");
    spit(folder.base / "from/other/a b.png", "two");
    const auto from = [&](const char* name) { return Attachment{folder.base / "from" / name, {}, {}}; };

    TEST_CHECK(longestPath(from("a b.png")) == fs::path(".files/a b 10000.png"));
    TEST_CHECK(longestPath({{}, "../../.hidden", "four"}) == fs::path(".files/hidden 10000"));
    TEST_CHECK(attach(root, from("a b.png")) == fs::path(".files/a b.png"));
    TEST_CHECK(slurp(root / ".files/a b.png") == "one");
    // Equal bytes are used again; other bytes of the same name get a number.
    TEST_CHECK(attach(root, from("a b.png")) == fs::path(".files/a b.png"));
    TEST_CHECK(attach(root, from("other/a b.png")) == fs::path(".files/a b 2.png"));
    TEST_CHECK(attach(root, from("other/a b.png")) == fs::path(".files/a b 2.png"));
    TEST_CHECK(slurp(root / ".files/a b.png") == "one" && slurp(root / ".files/a b 2.png") == "two");
    TEST_CHECK(attach(root, {{}, "Picture.png", "three"}) == fs::path(".files/Picture.png"));
    TEST_CHECK(attach(root, {{}, "../../.hidden", "four"}) == fs::path(".files/hidden"));
    const std::string big(700 * 1024, 'x');
    spit(folder.base / "from/big.bin", big);
    TEST_CHECK(attach(root, from("big.bin")) == fs::path(".files/big.bin") && slurp(root / ".files/big.bin") == big);
    TEST_CHECK(attach(root, from("big.bin")) == fs::path(".files/big.bin"));

    // A file inside the Notes folder stays where it is, also when it is reached from outside.
    spit(root / "Work/in.pdf", "in");
    TEST_CHECK(attach(root, {root / "Work/in.pdf", {}, {}}) == fs::path("Work/in.pdf"));
    fs::create_symlink(root / "Work/in.pdf", folder.base / "from/link.pdf");
    TEST_CHECK(attach(root, from("link.pdf")) == fs::path("Work/in.pdf"));

    TEST_CHECK(attach(root, from("missing")).error() == Failure::Missing);
    TEST_CHECK(attach(root, from("other")).error() == Failure::Refused);
    TEST_CHECK(folder.hidden().empty());

    // No symlink below the Notes folder is followed: not the files folder, not a name in it.
    spit(folder.base / "secret/s", "secret");
    fs::create_symlink(folder.base / "secret/s", root / ".files/new.txt");
    spit(folder.base / "from/new.txt", "secret");
    TEST_CHECK(attach(root, from("new.txt")) == fs::path(".files/new 2.txt"));
    TEST_CHECK(slurp(folder.base / "secret/s") == "secret");
    fs::remove_all(root / ".files");
    fs::create_directory_symlink(folder.base / "secret", root / ".files");
    TEST_CHECK(attach(root, from("a b.png")).error() == Failure::Outside);
    TEST_CHECK(std::distance(fs::directory_iterator(folder.base / "secret"), fs::directory_iterator()) == 1);

    // The files folder is no notebook.
    TEST_CHECK(!folder.store.load(".files/new.md"));
  }

  void checkTargetsMove() {
    Folder folder("targets");
    Store& store = folder.store;
    const std::string body = "![p](../.files/a%20b.png)\nsee [s](side.txt) and `[c](side.txt)` https://e.org/x\n";
    const auto made = store.create("Work", "# N\n" + body);
    TEST_CHECK(made && made->path == "Work/N.md");
    const std::string first = made->text;

    TEST_CHECK(store.move("Work/N.md", "Home") == fs::path("Home/N.md"));
    TEST_CHECK(folder.text("Home/N.md").find("[s](../Work/side.txt) and `[c](side.txt)`") != std::string::npos);
    TEST_CHECK(folder.text("Home/N.md").find("![p](../.files/a%20b.png)") != std::string::npos);
    TEST_CHECK(store.move("Home/N.md", "") == fs::path("N.md"));
    TEST_CHECK(folder.text("N.md").find("![p](.files/a%20b.png)") != std::string::npos);
    TEST_CHECK(folder.text("N.md").find("[s](Work/side.txt)") != std::string::npos);
    TEST_CHECK(store.move("N.md", "Work") == fs::path("Work/N.md"));
    TEST_CHECK(folder.text("Work/N.md") == first);

    const auto removed = store.remove("Work/N.md");
    TEST_CHECK(removed == fs::path(".deleted/N.md"));
    TEST_CHECK(folder.text(*removed).find("[s](../Work/side.txt)") != std::string::npos);
    TEST_CHECK(store.restore(*removed) == fs::path("Work/N.md"));
    TEST_CHECK(folder.text("Work/N.md") == first);
  }

  void checkOutsideTheFolder() {
    Folder folder("outside");
    Store& store = folder.store;
    spit(folder.base / "secret/s.md", "secret\n");
    spit(folder.root / "Work/n.md", "n\n");
    fs::create_directory_symlink(folder.base / "secret", folder.root / "Link");
    fs::create_symlink(folder.base / "secret/s.md", folder.root / "file.md");
    fs::create_directory_symlink(folder.base / "secret", folder.root / ".deleted");

    for (const char* path : {"../secret/s.md", "Work/../../secret/s.md", "/etc/x.md", "Link/s.md", "file.md",
                             "a/b/c.md", "Work/.lock", "Work/n.txt", ""}) {
      TEST_CHECK(!store.load(path));
      TEST_CHECK(!store.save(path, "secret\n", "changed\n"));
      TEST_CHECK(!store.edit(path, AddLine{std::nullopt, "x"}));
      TEST_CHECK(!store.remove(path));
      TEST_CHECK(!store.followTitle(path));
    }
    // A path another program sends is judged by its name alone, before any file is looked at.
    for (const char* path : {"../secret/s.md", "Work/../../secret/s.md", "/etc/x.md", "a/b/c.md", "Work/n.txt",
                             ".deleted/n.md", ""}) {
      TEST_CHECK(!isNotePath(path));
    }
    TEST_CHECK(isNotePath("n.md") && isNotePath("Work/n.md"));
    TEST_CHECK(store.create("Link", "# n\n").error() == Failure::Outside);
    TEST_CHECK(store.move("Work/n.md", "Link").error() == Failure::Outside);
    TEST_CHECK(!store.remove("Work/n.md"));
    TEST_CHECK(fs::exists(folder.root / "Work/n.md"));
    TEST_CHECK(slurp(folder.base / "secret/s.md") == "secret\n");
    TEST_CHECK(std::distance(fs::directory_iterator(folder.base / "secret"), fs::directory_iterator()) == 1);

    folder.index.refresh(kGo);
    TEST_CHECK(folder.index.rows().size() == 1);

    // The Notes folder itself may be a link.
    fs::create_directory_symlink(folder.root, folder.base / "linked");
    Store linked(folder.base / "linked", [](const fs::path&, std::string_view) { return false; });
    TEST_CHECK(linked.load("Work/n.md")->text == "n\n");
  }

  void checkWriters() {
    Folder folder("writers");
    Store& store = folder.store;
    spit(folder.root / "n.md", "# T\n- [ ] milk\n- [ ] milk\nkey #key\n");

    // A card finds its line by content, then nearest position.
    auto edited = store.edit("n.md", CheckLine{{"- [ ] milk", 3}, true});
    TEST_CHECK(edited && edited->text == "# T\n- [ ] milk\n- [x] milk\nkey #key\n");
    edited = store.edit("n.md", CheckLine{{"- [ ] milk", 1}, true});
    TEST_CHECK(edited && edited->text == "# T\n- [x] milk\n- [x] milk\nkey #key\n");
    TEST_CHECK(store.edit("n.md", CheckLine{{"- [ ] milk", 1}, true})->text == edited->text);
    TEST_CHECK(store.edit("n.md", CheckLine{{"- [ ] gone", 1}, true}).error() == Failure::LineNotFound);
    edited = store.edit("n.md", AddLine{LineRef{"# T", 0}, "- [ ] eggs"});
    TEST_CHECK(edited && edited->text == "# T\n- [ ] eggs\n- [x] milk\n- [x] milk\nkey #key\n");
    // The line changed under the card: both are kept.
    spit(folder.root / "n.md", "# T\ntheirs #key\n");
    edited = store.edit("n.md", ChangeLine{{"key #key", 1}, "ours #key"});
    TEST_CHECK(edited && edited->text == "# T\ntheirs #key\nours #key\n");

    // A late save from an old version merges.
    const std::string base = edited->text;
    spit(folder.root / "n.md", "# T\ntheirs #key\nours #key\noutside\n");
    const auto merged = store.save("n.md", base, "# T\ntheirs #key\nours #key\nlate\n");
    TEST_CHECK(merged && merged->text == "# T\ntheirs #key\nours #key\noutside\nlate\n");
    TEST_CHECK(store.save("n.md", base, base)->text == merged->text);

    // Deleted while there are edits: they are written back. Without edits it stays deleted.
    fs::remove(folder.root / "n.md");
    TEST_CHECK(store.save("n.md", base, base).error() == Failure::Missing);
    TEST_CHECK(store.edit("n.md", AddLine{std::nullopt, "x"}).error() == Failure::Missing);
    TEST_CHECK(store.save("n.md", base, base + "back\n")->text == base + "back\n");
    TEST_CHECK(folder.text("n.md") == base + "back\n");
    TEST_CHECK(folder.hidden().empty());
  }

  void checkCopies() {
    Folder folder("copies");
    const auto original = folder.store.create("", "# Plan\n");
    TEST_CHECK(original);
    fs::copy_file(folder.root / original->path, folder.root / "Plan copy.md");
    folder.index.refresh(kGo);
    const auto id = Note::parse(original->text).field("id");

    const auto kept = folder.store.edit(original->path, AddLine{std::nullopt, "mine"});
    TEST_CHECK(kept && Note::parse(kept->text).field("id") == id);
    folder.index.update(original->path);
    const auto changed = folder.store.edit("Plan copy.md", AddLine{std::nullopt, "theirs"});
    TEST_CHECK(changed && Note::parse(changed->text).field("id") != id);
    folder.index.update("Plan copy.md");

    // A rename the index has not seen is not a copy.
    fs::rename(folder.root / original->path, folder.root / "Renamed.md");
    const auto renamed = folder.store.edit("Renamed.md", AddLine{std::nullopt, "more"});
    TEST_CHECK(renamed && Note::parse(renamed->text).field("id") == id);
  }

  void checkIndex() {
    Folder folder("index");
    spit(folder.root / "Work/a.md", "---\nid: 1\ndesktop: cream\n---\n# Website launch\n![hero](<pics/a (1).png> \"Hero\")\n"
                                    "Page ==opens== fast #key\n- [x] ship @2026-12-24 #key\n");
    spit(folder.root / "b.md", "# Groceries\nRice, website notes, \xc3\x89" "COLE\ncall @2026-12-30 10:00\n");
    spit(folder.root / ".deleted/c.md", "---\ndeleted: \"2026-12-23T00:00:00Z Home\"\n---\n# Old website\n");
    spit(folder.root / "Work/deeper/d.md", "not listed\n");
    spit(folder.root / "Work/notes.txt", "not listed\n");
    spit(folder.root / "latin.md", "caf\xe9\n");
    const auto base = fs::last_write_time(folder.root / "Work/a.md");
    fs::last_write_time(folder.root / "b.md", base - std::chrono::hours(1));
    fs::last_write_time(folder.root / "latin.md", base - std::chrono::hours(2));

    Index& index = folder.index;
    TEST_CHECK(!index.load());
    std::size_t found = 0;
    TEST_CHECK(index.refresh(kGo, [&](const std::vector<Row>& rows) { found += rows.size(); }));
    TEST_CHECK(!index.refresh(kGo));
    TEST_CHECK(found == 3);

    const auto rows = index.rows();
    TEST_CHECK(rows.size() == 3);
    TEST_CHECK(rows[0].path == "Work/a.md" && rows[0].notebook == "Work" && rows[0].title == "Website launch");
    TEST_CHECK(rows[0].preview == "Page opens fast" && rows[0].picture == "pics/a (1).png");
    TEST_CHECK(rows[0].paper == "cream" && rows[0].keyPoints == 2 && rows[0].keyPointsDone == 1);
    TEST_CHECK(rows[2].path == "latin.md" && !rows[2].editable && rows[2].title == "caf\xef\xbf\xbd");
    TEST_CHECK(index.deleted().size() == 1 && index.deleted()[0].notebook == "Home");

    // The key points, and every other line with a day.
    const Listing listing = index.listing();
    const std::vector<ListedLine>& lines = listing.lines;
    TEST_CHECK(lines.size() == 3 && lines[0].text == "Page opens fast" && lines[0].key && !lines[0].check);
    TEST_CHECK(lines[1].check && lines[1].done && lines[1].when && lines[1].content.starts_with("- [x] ship"));
    TEST_CHECK(lines[2].text == "call" && !lines[2].key);
    TEST_CHECK(listing.rows == index.rows() && listing.notes == (std::vector<ListedNote>{{0, 0, 2}, {1, 2, 1}}));
    TEST_CHECK(listing.rows[1].path == "b.md" && listing.rows[1].title == "Groceries");
    TEST_CHECK(index.keyPoints("Work/a.md") == std::vector<ListedLine>(lines.begin(), lines.begin() + 2));
    TEST_CHECK(index.keyPoints("b.md").empty());
    Index marks(folder.root, folder.base / "marks", Index::Holds::Marks);
    marks.refresh(kGo);
    TEST_CHECK(marks.listing().lines.empty() && marks.listing().notes.empty());
    TEST_CHECK(marks.keyPoints("Work/a.md") == index.keyPoints("Work/a.md"));

    const auto paths = [&](std::string_view query) {
      std::vector<std::string> out;
      for (const Row& row : *index.search(query, kGo)) {
        out.push_back(row.path.string());
      }
      return out;
    };
    TEST_CHECK(paths("WEBSITE") == (std::vector<std::string>{"Work/a.md", "b.md"}));
    TEST_CHECK(paths("rice website") == std::vector<std::string>{"b.md"});
    TEST_CHECK(paths("\xc3\xa9" "cole") == std::vector<std::string>{"b.md"});
    TEST_CHECK(paths("website absent").empty());
    // Decomposed and precomposed spellings match, beside plain words and across lines.
    spit(folder.root / "e.md", "plain Zu\xcc\x88rich\nnext STRASSE\n");
    TEST_CHECK(index.update("e.md"));
    TEST_CHECK(paths("z\xc3\xbcrich strasse plain") == std::vector<std::string>{"e.md"});
    TEST_CHECK(paths("stra\xc3\x9f" "e") == std::vector<std::string>{"e.md"});
    fs::remove(folder.root / "e.md");
    TEST_CHECK(index.update("e.md"));
    TEST_CHECK(paths("  ").size() == 3);
    // Title hits come first even when older.
    fs::last_write_time(folder.root / "b.md", base + std::chrono::hours(1));
    TEST_CHECK(index.update("b.md"));
    TEST_CHECK(index.rows()[0].path == "b.md");
    TEST_CHECK(paths("website") == (std::vector<std::string>{"Work/a.md", "b.md"}));
    const std::atomic<bool> stop = true;
    TEST_CHECK(!index.search("website", stop));

    TEST_CHECK(index.save());
    const fs::path cache = folder.base / "cache" / "index";
    TEST_CHECK(fs::status(cache).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
    Index warm(folder.root, cache);
    TEST_CHECK(warm.load() && warm.rows() == index.rows() && warm.listing() == index.listing());
    TEST_CHECK(warm.deleted() == index.deleted() && !warm.refresh(kGo));
    TEST_CHECK(*warm.search("website", kGo) == *index.search("website", kGo));

    const std::string good = slurp(cache);
    const auto flippedAt = [&good](std::size_t at) {
      std::string flipped = good;
      flipped[at] = static_cast<char>(flipped[at] ^ 1);
      return flipped;
    };
    // The folder's name comes first in the list part; the texts end the file.
    const std::size_t listed = good.find(folder.root.string());
    for (const std::string& damaged : {std::string(), good.substr(0, 12), good.substr(0, good.size() - 3),
                                       flippedAt(listed), flippedAt(listed + folder.root.string().size() + 20),
                                       std::string("not an index at all, just text")}) {
      spit(cache, damaged);
      Index rebuilt(folder.root, cache);
      TEST_CHECK(!rebuilt.load() && rebuilt.rows().empty());
      TEST_CHECK(rebuilt.refresh(kGo) && rebuilt.rows() == index.rows());
    }
    // Damage in the texts leaves the lists, and refresh() reads the notes again.
    spit(cache, flippedAt(good.size() - 1));
    Index mended(folder.root, cache);
    TEST_CHECK(mended.load() && mended.rows() == index.rows() && mended.listing() == index.listing());
    TEST_CHECK(mended.refresh(kGo) && *mended.search("rice website", kGo) == *index.search("rice website", kGo));
    spit(cache, good);
    // The texts are there for a search and a save before any refresh(), and an older one never replaces a newer.
    Index early(folder.root, cache);
    TEST_CHECK(early.load() && *early.search("rice website", kGo) == *index.search("rice website", kGo));
    Index saved(folder.root, cache);
    TEST_CHECK(saved.load() && saved.save() && slurp(cache).size() == good.size());
    Index newer(folder.root, cache);
    TEST_CHECK(newer.load());
    const std::string before = slurp(folder.root / "b.md");
    spit(folder.root / "b.md", "# Website\n\npasta\n");
    TEST_CHECK(newer.update("b.md"));
    TEST_CHECK(newer.search("pasta", kGo)->size() == 1 && newer.search("rice website", kGo)->empty());
    spit(folder.root / "b.md", before);
    spit(cache, good);
    TEST_CHECK(!Index(folder.base, cache).load());

    fs::remove(folder.root / "b.md");
    TEST_CHECK(index.update("b.md") && index.rows().size() == 2);
  }

} // namespace

TEST_MAIN(notes_store) {
  checkBytes();
  checkMarks();
  checkEdits();
  checkMerge();
  checkNames();
  checkFiles();
  checkAttach();
  checkTargetsMove();
  checkOutsideTheFolder();
  checkWriters();
  checkCopies();
  checkIndex();
  return 0;
}
