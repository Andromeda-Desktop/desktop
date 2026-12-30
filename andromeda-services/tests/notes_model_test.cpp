#include "notes/index.h"
#include "notes/links.h"
#include "notes/note.h"
#include "notes/store.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <limits>
#include <map>
#include <optional>
#include <print>
#include <random>
#include <set>
#include <source_location>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <variant>
#include <vector>

namespace {

  namespace fs = std::filesystem;
  using namespace desk::notes;

  std::uint64_t g_seed = 0;
  int g_step = 0;

  void check(bool ok, std::string_view what, std::source_location at = std::source_location::current()) {
    if (ok) {
      return;
    }
    std::println(stderr, "{}:{}: seed {} step {}: {}", at.file_name(), at.line(), g_seed, g_step, what);
    std::println(stderr, "rerun with NOTES_SEED={}", g_seed);
    std::exit(EXIT_FAILURE);
  }

  std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  void spit(const fs::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
  }

  // The tokens t<number>z of a text, one entry per occurrence.
  std::multiset<std::string> tokensIn(std::string_view text) {
    std::multiset<std::string> found;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] != 't') {
        continue;
      }
      std::size_t end = i + 1;
      while (end < text.size() && text[end] >= '0' && text[end] <= '9') {
        ++end;
      }
      if (end > i + 1 && end < text.size() && text[end] == 'z') {
        found.emplace(text.substr(i, end - i + 1));
      }
    }
    return found;
  }

  std::set<std::string> tokenSet(std::string_view text) {
    const auto all = tokensIn(text);
    return {all.begin(), all.end()};
  }

  using Snapshot = std::map<std::string, std::string>;

  Snapshot notesUnder(const fs::path& root) {
    Snapshot found;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
      if (entry.is_regular_file() && entry.path().extension() == ".md"
          && !entry.path().filename().string().starts_with(".")) {
        found[entry.path().lexically_relative(root).string()] = slurp(entry.path());
      }
    }
    return found;
  }

  std::map<std::string, std::string> swapsByFolder(const fs::path& root) {
    std::map<std::string, std::string> found;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
      if (entry.path().filename().string().starts_with(".swap-")) {
        found[entry.path().parent_path().lexically_relative(root).string()] += slurp(entry.path()) + "\n";
      }
    }
    return found;
  }

  std::string folderOf(const std::string& path) {
    const std::string parent = fs::path(path).parent_path().string();
    return parent.empty() ? "." : parent;
  }

  // Ids and dates differ between two runs of one operation.
  std::string withoutStamps(std::string_view text) {
    std::string out;
    for (std::size_t start = 0; start < text.size();) {
      std::size_t end = text.find('\n', start);
      end = end == std::string_view::npos ? text.size() : end + 1;
      const std::string_view line = text.substr(start, end - start);
      if (line.starts_with("id: ") || line.starts_with("created: ") || line.starts_with("deleted: ")) {
        out += line.substr(0, line.find(':') + 1);
      } else {
        out += line;
      }
      start = end;
    }
    return out;
  }

  // A check line is the same line in both states.
  std::string unchecked(std::string line) {
    if (const auto at = line.find("- [x] "); at != std::string::npos) {
      line.replace(at, 6, "- [ ] ");
    }
    return line;
  }

  enum class Kind : std::uint8_t { Save, Edit, Create, Remove, Restore, Move };

  struct Op {
    Kind kind = Kind::Save;
    std::string path;
    std::string base;
    std::string next;
    std::string notebook;
    LineEdit edit = AddLine{};
  };

  struct Outcome {
    std::optional<Failure> failure;
    std::string path;
    std::string text;
  };

  Outcome run(Store& store, const Op& op) {
    const auto document = [&](const std::expected<Document, Failure>& result) {
      return result ? Outcome{std::nullopt, result->path.string(), result->text} : Outcome{result.error(), op.path, {}};
    };
    const auto moved = [&](const std::expected<fs::path, Failure>& result) {
      return result ? Outcome{std::nullopt, result->string(), {}} : Outcome{result.error(), op.path, {}};
    };
    switch (op.kind) {
    case Kind::Save:
      return document(store.save(op.path, op.base, op.next));
    case Kind::Edit:
      return document(store.edit(op.path, op.edit));
    case Kind::Create:
      return document(store.create(op.notebook, op.next));
    case Kind::Remove:
      return moved(store.remove(op.path));
    case Kind::Restore:
      return moved(store.restore(op.path));
    case Kind::Move:
      return moved(store.move(op.path, op.notebook));
    }
    return {};
  }

  struct Expected {
    std::set<std::string> tokens;
    bool copy = false;
    // A union with a displaced version may hold one line in two states.
    bool recovered = false;
  };

  class World {
  public:
    World(fs::path base, std::uint64_t seed)
        : m_base(std::move(base)), m_root(m_base / "Notes"), m_rng(seed), m_index(m_root, m_base / "cache" / "index"),
          m_store(makeStore(m_root, m_index)) {
      fs::remove_all(m_base);
      fs::create_directories(m_root);
    }

    void step() {
      // A write recovers its whole folder, so it can change notes it was not asked about.
      const bool pending = !swapsByFolder(m_root).empty();
      switch (pick(20)) {
      case 0:
        create();
        break;
      case 1:
        open();
        break;
      case 2:
      case 3:
      case 4:
        appSave();
        break;
      case 5:
        snapshotCard();
        break;
      case 6:
      case 7:
        cardEdit();
        break;
      case 8:
      case 9:
        outsideRewrite();
        break;
      case 10:
        outsideRename();
        break;
      case 11:
        outsideCopy();
        break;
      case 12:
        outsideDelete();
        break;
      case 13:
        followTitle();
        break;
      case 14:
        removeOrRestore();
        break;
      case 15:
        moveNote();
        break;
      case 16:
        deleteForever();
        break;
      case 17:
        racedWrite();
        break;
      default:
        crashedWrite();
        break;
      }
      if (pending) {
        m_index.refresh(m_never);
      }
      verify();
    }

    void finish() {
      recover();
      verify();
    }

  private:
    static Store makeStore(const fs::path& root, Index& index, Store::StepHook hook = {}) {
      return Store(
          root, [&index](const fs::path& note, std::string_view id) { return index.isCopy(note, id); }, std::move(hook)
      );
    }

    std::size_t pick(std::size_t count) { return static_cast<std::size_t>(m_rng() % count); }

    std::string token() { return "t" + std::to_string(++m_token) + "z"; }

    std::string notebook() {
      static constexpr std::string_view kNames[] = {"", "Work", "Home"};
      return std::string(kNames[pick(3)]);
    }

    std::string record(std::string line) {
      m_lines.insert(unchecked(line));
      return line;
    }

    std::string newLine() {
      switch (pick(5)) {
      case 0:
        return record("- [ ] " + token());
      case 1:
        return record("- " + token() + " #key");
      case 2:
        return record("## " + token());
      case 3:
        return record("- [ ] " + token() + " #key");
      default:
        return record("words " + token());
      }
    }

    std::vector<std::string> paths(bool deleted) {
      std::vector<std::string> found;
      for (const auto& [path, expected] : m_files) {
        if (path.starts_with(".deleted/") == deleted) {
          found.push_back(path);
        }
      }
      return found;
    }

    std::optional<std::string> somePath(bool deleted = false) {
      const auto found = paths(deleted);
      if (found.empty()) {
        return std::nullopt;
      }
      return found[pick(found.size())];
    }

    std::optional<std::string> disk(const std::string& path) {
      if (!fs::exists(m_root / path)) {
        return std::nullopt;
      }
      return slurp(m_root / path);
    }

    void reindex(const std::string& path) { m_index.update(path); }

    void markOtherHoldersAsCopies(const std::string& path, const std::string& text) {
      const auto id = Note::parse(text).field("id");
      if (!id) {
        return;
      }
      for (auto& [other, expected] : m_files) {
        if (other != path && Note::parse(disk(other).value_or("")).field("id") == id) {
          expected.copy = true;
        }
      }
    }

    void checkIds(const std::string& path, const std::string& text) {
      const auto id = Note::parse(text).field("id");
      if (!id) {
        return;
      }
      for (const auto& [other, expected] : m_files) {
        if (other == path || Note::parse(disk(other).value_or("")).field("id") != id) {
          continue;
        }
        // Only copies may still carry the id of a changed note; among copies of a lost original either may keep it.
        check(expected.copy, "a changed note shares its id with " + other + ": " + path);
      }
    }

    void addTokens(const std::string& path, std::string_view added, std::string_view removed) {
      const auto before = tokenSet(removed);
      const auto after = tokenSet(added);
      auto& tokens = m_files[path].tokens;
      for (const auto& value : before) {
        if (!after.contains(value)) {
          tokens.erase(value);
        }
      }
      for (const auto& value : after) {
        if (!before.contains(value)) {
          tokens.insert(value);
        }
      }
    }

    // What the operation changes, `before` being the note on disk when it started.
    void applyWrite(const Op& op, const std::optional<std::string>& before, const std::string& path) {
      switch (op.kind) {
      case Kind::Save:
        if (!before) {
          // A version held since a recovery still has its doubled lines.
          const bool doubled = tokensIn(op.next).size() != tokenSet(op.next).size();
          m_files[path] = Expected{tokenSet(op.next), false, doubled};
        } else {
          addTokens(path, op.next, op.base);
        }
        break;
      case Kind::Edit:
        if (const auto* change = std::get_if<ChangeLine>(&op.edit)) {
          const Note note = Note::parse(before.value_or(""));
          const auto holds = [&](const std::string& content) {
            return std::ranges::any_of(note.lines(), [&](const Line& line) { return line.content == content; });
          };
          if (holds(change->line.content)) {
            addTokens(path, change->content, change->line.content);
          } else if (!holds(change->content)) {
            addTokens(path, change->content, "");
          }
        } else if (const auto* add = std::get_if<AddLine>(&op.edit)) {
          addTokens(path, add->content, "");
        }
        break;
      case Kind::Create:
        m_files[path] = Expected{tokenSet(op.next), false, false};
        break;
      case Kind::Remove:
      case Kind::Restore:
      case Kind::Move: {
        const Expected expected = m_files[op.path];
        m_files.erase(op.path);
        m_files[path] = expected;
        break;
      }
      }
    }

    void checkFailure(const Op& op, const Outcome& outcome, const std::optional<std::string>& before) {
      if (!outcome.failure) {
        return;
      }
      if (*outcome.failure == Failure::LineNotFound) {
        check(op.kind == Kind::Edit && std::holds_alternative<CheckLine>(op.edit), "only a check can miss its line");
        return;
      }
      check(*outcome.failure == Failure::Missing && !before, "unexpected failure " + std::to_string(int(*outcome.failure)));
    }

    Outcome perform(Store& store, const Op& op) {
      const auto before = op.kind == Kind::Create ? std::nullopt : disk(op.path);
      const Outcome outcome = run(store, op);
      checkFailure(op, outcome, before);
      reindex(op.path);
      if (outcome.failure) {
        return outcome;
      }
      applyWrite(op, before, outcome.path);
      reindex(outcome.path);
      const auto after = disk(outcome.path);
      check(after.has_value(), "the written note is missing: " + outcome.path);
      if (op.kind == Kind::Save || op.kind == Kind::Edit || op.kind == Kind::Create) {
        check(*after == outcome.text, "the returned text differs from the file: " + outcome.path);
      }
      if (before != after) {
        if (op.kind == Kind::Save && !before) {
          markOtherHoldersAsCopies(outcome.path, *after);
        }
        checkIds(outcome.path, *after);
      }
      return outcome;
    }

    Op createOp() {
      std::string text = record("# " + token()) + "\n\n";
      for (std::size_t i = pick(4); i > 0; --i) {
        text += newLine() + "\n";
      }
      Op op;
      op.kind = Kind::Create;
      op.notebook = notebook();
      op.next = std::move(text);
      return op;
    }

    void create() {
      if (m_files.size() < 8) {
        perform(m_store, createOp());
      }
    }

    void open() {
      if (const auto path = somePath()) {
        const auto document = m_store.load(*path);
        check(document.has_value(), "cannot load " + *path);
        m_open.push_back({*path, document->text});
        if (m_open.size() > 4) {
          m_open.erase(m_open.begin());
        }
      }
    }

    std::string appTyping(const std::string& base) {
      Note note = Note::parse(base);
      const std::size_t count = note.lines().size();
      switch (pick(6)) {
      case 0:
      case 1:
        check(note.addLine(pick(count + 1), newLine()), "add refused");
        break;
      case 2:
        if (count > 0) {
          const std::size_t at = pick(count);
          const bool heading = note.lines()[at].content.starts_with("# ");
          check(note.setContent(at, heading ? record("# " + token()) : newLine()), "change refused");
        }
        break;
      case 3:
        if (count > 1) {
          const std::size_t at = 1 + pick(count - 1);
          std::string text{note.frontMatter()};
          for (std::size_t i = 0; i < count; ++i) {
            if (i != at) {
              text += note.lines()[i].content + note.lines()[i].ending;
            }
          }
          return text;
        }
        break;
      case 4:
        for (std::size_t i = 0; i < count; ++i) {
          if (note.lines()[i].kind == LineKind::Check) {
            check(note.setDone(i, !note.lines()[i].done), "check refused");
            break;
          }
        }
        break;
      default:
        check(note.setDesktop(pick(2) == 0 ? "cream" : "dark"), "paper refused");
        break;
      }
      return note.text();
    }

    std::optional<Op> saveOp() {
      if (m_open.empty()) {
        return std::nullopt;
      }
      const std::size_t at = pick(m_open.size());
      Op op;
      op.kind = Kind::Save;
      op.path = m_open[at].path;
      op.base = m_open[at].base;
      op.next = pick(8) == 0 ? op.base : appTyping(op.base);
      // A save into .deleted is not something the app does.
      if (op.path.starts_with(".deleted/")) {
        return std::nullopt;
      }
      return op;
    }

    void rebase(const std::string& path, const std::string& base, const std::string& next) {
      for (auto& document : m_open) {
        if (document.path == path && document.base == base) {
          document.base = next;
        }
      }
    }

    void appSave() {
      if (const auto op = saveOp()) {
        const Outcome outcome = perform(m_store, *op);
        if (!outcome.failure) {
          rebase(op->path, op->base, outcome.text);
        }
      }
    }

    void snapshotCard() {
      if (const auto path = somePath()) {
        m_cards.push_back({*path, *disk(*path)});
        if (m_cards.size() > 4) {
          m_cards.erase(m_cards.begin());
        }
      }
    }

    std::optional<Op> editOp() {
      if (m_cards.empty()) {
        return std::nullopt;
      }
      const auto& card = m_cards[pick(m_cards.size())];
      const Note note = Note::parse(card.base);
      Op op;
      op.kind = Kind::Edit;
      op.path = card.path;
      if (note.lines().empty()) {
        op.edit = AddLine{std::nullopt, newLine()};
        return op;
      }
      const std::size_t at = pick(note.lines().size());
      const Line& line = note.lines()[at];
      if (pick(3) == 0) {
        op.edit = AddLine{LineRef{line.content, at}, newLine()};
      } else if (line.kind == LineKind::Check && pick(2) == 0) {
        op.edit = CheckLine{LineRef{line.content, at}, !line.done};
      } else if (!line.content.empty()) {
        op.edit = ChangeLine{LineRef{line.content, at}, newLine()};
      } else {
        op.edit = AddLine{std::nullopt, newLine()};
      }
      return op;
    }

    void cardEdit() {
      if (const auto op = editOp()) {
        perform(m_store, *op);
      }
    }

    // What another editor writes over `text`: a line added, changed or removed, or CRLF endings.
    std::string rewritten(const std::string& text) {
      Note note = Note::parse(text);
      const std::size_t count = note.lines().size();
      const std::size_t choice = pick(5);
      if (choice == 0 || count < 2) {
        check(note.addLine(pick(count + 1), newLine()), "outside add refused");
        return note.text();
      }
      const std::size_t at = 1 + pick(count - 1);
      std::string out{note.frontMatter()};
      for (std::size_t i = 0; i < count; ++i) {
        const Line& line = note.lines()[i];
        if (choice == 1 && i == at) {
          continue;
        }
        out += choice == 2 && i == at ? newLine() : line.content;
        out += choice == 3 && !line.ending.empty() ? "\r\n" : line.ending;
      }
      return out;
    }

    void outsideWrite(const std::string& path, const std::string& text) {
      if (pick(2) == 0) {
        spit(m_root / path, text);
      } else {
        const fs::path temporary = m_root / (path + ".swp");
        spit(temporary, text);
        fs::rename(temporary, m_root / path);
      }
    }

    void outsideRewrite() {
      if (const auto path = somePath()) {
        const std::string before = *disk(*path);
        const std::string after = rewritten(before);
        outsideWrite(*path, after);
        addTokens(*path, after, before);
        reindex(*path);
      }
    }

    std::string outsideName() {
      const std::string folder = notebook();
      const std::string name = "o" + std::to_string(++m_token) + ".md";
      if (folder.empty()) {
        return name;
      }
      fs::create_directories(m_root / folder);
      return folder + "/" + name;
    }

    void outsideRename() {
      recover();
      const auto path = somePath();
      if (!path || m_files[*path].copy) {
        return;
      }
      const std::string to = outsideName();
      fs::rename(m_root / *path, m_root / to);
      const Expected expected = m_files[*path];
      m_files.erase(*path);
      m_files[to] = expected;
      reindex(*path);
      reindex(to);
    }

    void outsideCopy() {
      recover();
      const auto path = somePath();
      if (!path || m_files.size() >= 10) {
        return;
      }
      const fs::path source = *path;
      const std::string to =
          (source.parent_path() / (source.stem().string() + " copy " + std::to_string(++m_token) + ".md")).string();
      fs::copy_file(m_root / source, m_root / to);
      Expected expected = m_files[*path];
      expected.copy = true;
      m_files[to] = expected;
      reindex(to);
    }

    void outsideDelete() {
      recover();
      if (const auto path = somePath()) {
        fs::remove(m_root / *path);
        m_files.erase(*path);
        reindex(*path);
      }
    }

    void followTitle() {
      const auto path = somePath();
      if (!path || m_files[*path].copy) {
        return;
      }
      const auto result = m_store.followTitle(*path);
      check(result.has_value(), "cannot follow the title of " + *path);
      const Expected expected = m_files[*path];
      m_files.erase(*path);
      m_files[result->string()] = expected;
      reindex(*path);
      reindex(result->string());
    }

    std::optional<Op> relocationOp(Kind kind) {
      const auto path = somePath(kind == Kind::Restore);
      if (!path) {
        return std::nullopt;
      }
      Op op;
      op.kind = kind;
      op.path = *path;
      op.notebook = notebook();
      return op;
    }

    void removeOrRestore() {
      if (const auto op = relocationOp(pick(2) == 0 ? Kind::Remove : Kind::Restore)) {
        perform(m_store, *op);
      }
    }

    void moveNote() {
      if (const auto op = relocationOp(Kind::Move)) {
        perform(m_store, *op);
      }
    }

    void deleteForever() {
      recover();
      if (const auto path = somePath(true)) {
        check(m_store.deleteForever(*path).has_value(), "cannot delete " + *path);
        m_files.erase(*path);
        reindex(*path);
      }
    }

    std::optional<Op> someWriteOp() {
      switch (pick(3)) {
      case 0:
        return editOp();
      case 1:
        if (auto op = saveOp(); op && disk(op->path) && op->next != op->base) {
          return op;
        }
        return std::nullopt;
      default:
        break;
      }
      return saveOp();
    }

    // Another editor saves between the compare and the publish.
    void racedWrite() {
      const auto op = someWriteOp();
      if (!op || !disk(op->path)) {
        return;
      }
      const std::string before = *disk(op->path);
      const std::string other = rewritten(before);
      bool raced = false;
      Store store = makeStore(m_root, m_index, [&](Step step, const fs::path&) {
        if (step == Step::Staged && !raced) {
          raced = true;
          outsideWrite(op->path, other);
        }
      });
      const Outcome outcome = run(store, *op);
      checkFailure(*op, outcome, before);
      if (raced) {
        addTokens(op->path, other, before);
      }
      if (!outcome.failure) {
        applyWrite(*op, before, outcome.path);
        check(disk(outcome.path) == outcome.text, "raced: the returned text differs from the file");
        if (op->kind == Kind::Save) {
          rebase(op->path, op->base, outcome.text);
        }
      }
      reindex(op->path);
    }

    std::optional<Op> crashOp() {
      switch (pick(8)) {
      case 0:
        return m_files.size() < 8 ? std::optional(createOp()) : std::nullopt;
      case 1:
        return relocationOp(Kind::Remove);
      case 2:
        return relocationOp(Kind::Restore);
      case 3:
        return relocationOp(Kind::Move);
      default:
        return someWriteOp();
      }
    }

    void crashedWrite() {
      const auto op = crashOp();
      if (!op) {
        return;
      }
      recover();
      const bool relocation = op->kind == Kind::Remove || op->kind == Kind::Restore || op->kind == Kind::Move;
      const Snapshot before = notesUnder(m_root);
      const std::optional<std::string> source = before.contains(op->path) ? std::optional(before.at(op->path))
                                                                        : std::nullopt;

      const fs::path reference = m_base / "reference";
      fs::remove_all(reference);
      fs::copy(m_root, reference, fs::copy_options::recursive);
      Index referenceIndex(reference, m_base / "cache" / "reference");
      referenceIndex.refresh(m_never);
      Store referenceStore = makeStore(reference, referenceIndex);
      const Outcome wanted = run(referenceStore, *op);
      const Snapshot after = notesUnder(reference);

      const bool race = !relocation && source && pick(2) == 0;
      const std::string other = race ? rewritten(*source) : std::string();
      const fs::path marker = m_base / "raced";
      fs::remove(marker);
      const std::size_t crashAt = pick(race ? 9 : 5);

      const pid_t child = fork();
      check(child >= 0, "fork failed");
      if (child == 0) {
        std::size_t steps = 0;
        bool raced = false;
        Store store = makeStore(m_root, m_index, [&](Step step, const fs::path&) {
          if (race && step == Step::Staged && !raced) {
            raced = true;
            spit(marker, "");
            outsideWrite(op->path, other);
          }
          if (steps++ == crashAt) {
            _exit(7);
          }
        });
        run(store, *op);
        _exit(0);
      }
      int status = 0;
      check(waitpid(child, &status, 0) == child && WIFEXITED(status), "the writer process died");
      check(WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 7, "the writer process failed");
      const bool raced = fs::exists(marker);
      const Snapshot now = notesUnder(m_root);

      if (!raced && !relocation && op->kind != Kind::Create) {
        for (const auto& [path, text] : now) {
          const bool old = before.contains(path) && before.at(path) == text;
          const bool whole = after.contains(path) && withoutStamps(after.at(path)) == withoutStamps(text);
          check(old || whole, "neither the old nor the new version: " + path);
        }
        for (const auto& [path, text] : before) {
          check(now.contains(path), "a note vanished: " + path);
        }
      }

      if (raced) {
        addTokens(op->path, other, *source);
        m_files[op->path].recovered = true;
      }
      if (relocation) {
        if (!wanted.failure && !now.contains(op->path)) {
          const std::string to = wanted.path;
          check(now.contains(to), "a relocated note is at neither path: " + op->path);
          applyWrite(*op, source, to);
        }
      } else if (op->kind == Kind::Create) {
        for (const auto& [path, text] : now) {
          if (!before.contains(path)) {
            check(tokenSet(text) == tokenSet(op->next), "a new note is partial: " + path);
            applyWrite(*op, std::nullopt, path);
          }
        }
      } else if (!wanted.failure && now.contains(wanted.path)) {
        const std::string& text = now.at(wanted.path);
        const bool landed = raced ? changeLanded(*op, *source, text)
                                  : !source || withoutStamps(text) != withoutStamps(*source);
        if (landed) {
          applyWrite(*op, source, wanted.path);
        }
      }

      // The process that held these versions is gone.
      std::erase_if(m_open, [&](const Document& document) { return document.path == op->path; });
      m_index.refresh(m_never);
      if (pick(2) == 0) {
        recover();
      }
    }

    static bool changeLanded(const Op& op, const std::string& source, const std::string& text) {
      std::string wanted;
      std::string dropped;
      if (op.kind == Kind::Save) {
        wanted = op.next;
        dropped = op.base;
      } else if (const auto* change = std::get_if<ChangeLine>(&op.edit)) {
        wanted = change->content;
      } else if (const auto* add = std::get_if<AddLine>(&op.edit)) {
        wanted = add->content;
      } else {
        return false;
      }
      const auto had = tokenSet(dropped);
      const auto held = tokenSet(source);
      const auto have = tokenSet(text);
      for (const auto& value : tokenSet(wanted)) {
        if (!had.contains(value) && !held.contains(value)) {
          return have.contains(value);
        }
      }
      const auto kept = tokenSet(wanted);
      for (const auto& value : had) {
        if (!kept.contains(value) && held.contains(value)) {
          return !have.contains(value);
        }
      }
      return false;
    }

    void recover() {
      check(m_store.recover().has_value(), "recovery failed");
      check(swapsByFolder(m_root).empty(), "recovery left a displaced version");
      m_index.refresh(m_never);
    }

    void verify() {
      const Snapshot notes = notesUnder(m_root);
      const auto swaps = swapsByFolder(m_root);
      for (const auto& [path, expected] : m_files) {
        check(notes.contains(path), "a note is missing: " + path);
      }
      for (const auto& [path, text] : notes) {
        check(m_files.contains(path), "a note nobody made: " + path);
        const Expected& expected = m_files.at(path);
        const auto pending = swaps.find(folderOf(path));
        const auto held = tokenSet(pending == swaps.end() ? text : text + "\n" + pending->second);
        for (const auto& value : expected.tokens) {
          check(held.contains(value), "lost line " + value + " of " + path + "\n" + text);
        }

        const Note note = Note::parse(text);
        std::string rebuilt{note.frontMatter()};
        for (const Line& line : note.lines()) {
          rebuilt += line.content + line.ending;
          check(line.content.empty() || m_lines.contains(unchecked(line.content)), "a torn line: " + line.content);
        }
        check(note.text() == text && rebuilt == text, "parse then write changed " + path);
        if (!expected.recovered) {
          const auto all = tokensIn(text);
          for (const auto& value : all) {
            check(all.count(value) == 1, "line " + value + " is twice in " + path + "\n" + text);
          }
        }
      }
      verifyIndex();
    }

    void verifyIndex() {
      Index rebuilt(m_root, m_base / "cache" / "rebuilt");
      rebuilt.refresh(m_never);
      check(m_index.rows() == rebuilt.rows(), "the rows differ from a rebuild");
      check(m_index.deleted() == rebuilt.deleted(), "the deleted rows differ from a rebuild");
      check(m_index.listing() == rebuilt.listing(), "the listed lines differ from a rebuild");
      check(m_index.search("t1", m_never) == rebuilt.search("t1", m_never), "the search differs from a rebuild");
      if (pick(16) == 0) {
        check(m_index.save(), "cannot save the index");
        Index warm(m_root, m_base / "cache" / "index");
        check(warm.load(), "cannot load the index");
        check(warm.rows() == rebuilt.rows() && warm.listing() == rebuilt.listing(), "the cache differs");
      }
    }

    struct Document {
      std::string path;
      std::string base;
    };

    fs::path m_base;
    fs::path m_root;
    std::mt19937_64 m_rng;
    std::atomic<bool> m_never = false;
    Index m_index;
    Store m_store;
    std::map<std::string, Expected> m_files;
    std::set<std::string> m_lines;
    std::vector<Document> m_open;
    std::vector<Document> m_cards;
    std::size_t m_token = 0;
  };

  // What a relative target names, from the folder `folder`, read without the code under test.
  std::string resolved(std::string_view target, const fs::path& folder) {
    const std::string path(target.substr(0, std::min(target.find_first_of("#?"), target.size())));
    char* decoded = g_uri_unescape_string(path.c_str(), nullptr);
    std::string out = (folder / (decoded != nullptr ? decoded : path.c_str())).lexically_normal().generic_string();
    g_free(decoded);
    // A folder is the same folder with a slash after it.
    if (out.ends_with('/')) {
      out.pop_back();
    }
    return out.empty() ? "." : out;
  }

  std::string escaped(const fs::path& path) {
    std::string out;
    for (const auto& part : path) {
      char* one = g_uri_escape_string(part.c_str(), nullptr, FALSE);
      out += (out.empty() ? "" : "/") + std::string(one);
      g_free(one);
    }
    return out;
  }

  // Lines of random targets, written the shortest way, and the same text read back for each target.
  void checkTargets() {
    const std::vector<fs::path> folders = {"", "Work", "Home", "My Book", "Café", ".deleted", ".deleted/Work"};
    const std::vector<std::string> names = {
        ".files", "Work",  "Home", "My Book", "Café", ".deleted", "a b.png", "c(1).pdf", "d#e.md", "f%g.txt", "x.png"
    };
    std::mt19937_64 random(20261224);
    const auto pick = [&](const auto& from) { return from[random() % from.size()]; };
    for (int round = 0; round < 20000; ++round) {
      g_step = round;
      const fs::path from = pick(folders);
      const fs::path to = pick(folders);
      std::string text = "---\nid: [a](../x)\n---\n";
      std::vector<std::string> kept; // lines that must stay byte for byte
      std::vector<std::string> written;
      for (std::size_t line = 1 + random() % 6; line > 0; --line) {
        fs::path file = pick(names);
        for (auto depth = random() % 3; depth > 0; --depth) {
          file /= pick(names);
        }
        if (random() % 8 == 0) {
          file = fs::path("..") / file;
        }
        const fs::path relative = file.lexically_relative(from.empty() ? fs::path(".") : from);
        // `#`, `?` and `%` have their own meaning inside `<>` too.
        const bool angled = random() % 6 == 0 && relative.generic_string().find_first_of("#%?") == std::string::npos;
        const std::string target = angled ? relative.generic_string() : escaped(relative);
        const bool dot = random() % 8 == 0;
        const std::string whole = (dot ? "./" : "") + target + (random() % 8 == 0 ? "#part" : "");
        const std::string bracketed = angled ? "<" + whole + ">" : whole;
        switch (random() % 7) {
        case 0:
          written.push_back("see [a](" + bracketed + ") now");
          break;
        case 1:
          written.push_back("![](" + bracketed + ") ![p](" + bracketed + " \"t\")");
          break;
        case 2:
          written.push_back("- [ ] [b](" + bracketed + ") #key");
          break;
        case 3:
          written.push_back("[id" + std::to_string(line) + "]: " + bracketed);
          written.push_back("as [told][ID" + std::to_string(line) + "]");
          break;
        case 4:
          written.push_back("`[a](" + bracketed + ")` and [w](https://e.org/x) [r](/abs/x) [f](#top) " + escaped(relative));
          kept.push_back(written.back());
          break;
        case 5:
          written.push_back("```");
          written.push_back("[a](" + bracketed + ")");
          kept.push_back(written.back());
          written.push_back("```");
          break;
        default:
          written.push_back("[TODO]: " + escaped(relative));
          kept.push_back(written.back());
          break;
        }
      }
      const std::string eol = random() % 4 == 0 ? "\r\n" : "\n";
      for (const std::string& line : written) {
        text += line + eol;
      }

      const std::string after = rebaseTargets(text, from, to);
      check(rebaseTargets(after, to, from) == text, "a move and the move back change bytes: " + text + "->" + after);
      const Note old = Note::parse(text);
      const Note now = Note::parse(after);
      check(old.frontMatter() == now.frontMatter(), "front matter changed");
      check(old.lines().size() == now.lines().size(), "lines changed");
      for (std::size_t i = 0; i < old.lines().size(); ++i) {
        const std::string& was = old.lines()[i].content;
        const std::string& is = now.lines()[i].content;
        if (std::ranges::contains(kept, was)) {
          check(was == is, "a line that must stay changed: " + was + " -> " + is);
          continue;
        }
        const auto before = links(was);
        const auto moved = links(is);
        check(before.size() == moved.size(), "a link was lost: " + was + " -> " + is);
        for (std::size_t n = 0; n < before.size(); ++n) {
          if (before[n].kind == Link::Kind::Address) {
            continue;
          }
          const auto part = [](const std::string& line, Range range) { return line.substr(range.begin, range.end - range.begin); };
          check(
              resolved(part(was, before[n].target), from) == resolved(part(is, moved[n].target), to),
              "a target names another file: " + was + " from " + from.string() + " -> " + is + " from " + to.string()
          );
        }
      }
    }
  }

  void checkLinks() {
    const auto shown = [](std::string_view line) {
      std::string out;
      for (const Link& link : links(line)) {
        out += "|" + std::string(line.substr(link.words.begin, link.words.end - link.words.begin)) + ">"
            + std::string(line.substr(link.target.begin, link.target.end - link.target.begin));
      }
      return out;
    };
    check(shown("[a b](c%20d.pdf) and ![](<e f.png> \"g\")") == "|a b>c%20d.pdf|>e f.png", "inline links");
    check(shown("[![i](p.png)](https://e.org/(x))") == "|![i](p.png)>https://e.org/(x)|i>p.png", "a picture in a link");
    check(shown("`[a](b)` \\[c](d) [e](f g) [h] (i)").empty(), "code, escapes and broken links");
    check(shown("see https://e.org/a_b?c=1. and (http://f.g/h) <mailto:x@y.z>")
              == "|https://e.org/a_b?c=1>https://e.org/a_b?c=1|http://f.g/h>http://f.g/h|mailto:x@y.z>mailto:x@y.z",
          "bare addresses");
    check(shown("==https://e.org== xhttps://no http:// `http://no`") == "|https://e.org>https://e.org", "address edges");
    check(shown("https://e.org/p[w](a) http://[::1]/")
              == "|https://e.org/p>https://e.org/p|w>a|http://[::1]/>http://[::1]/",
          "a link against an address");
    check(shown("[t]: a/b.md 'x'") == "|t>a/b.md", "a definition");
    check(webAddress("HTTPS://a") && !webAddress("javascript:x") && !webAddress("http:"), "web addresses");
    check(targetPath("a%20b.png#x") == std::optional<fs::path>("a b.png"), "a path");
    check(!targetPath("ftp://x") && !targetPath("#x") && !targetPath("file:///etc/passwd"), "not a path");
    const auto openings = [](int count) {
      std::string line;
      for (int i = 0; i < count; ++i) {
        line += "[a](";
      }
      return line;
    };
    check(links(openings(100000)).empty(), "unclosed links");
    // One long line costs what eight lines of an eighth cost; with the square of the length, up to eight times that.
    // The least processor time of goes in turn, so that other programs and a change of clock speed do not count.
    const auto cost = [](const std::string& line, int times) {
      const std::clock_t start = std::clock();
      for (int i = 0; i < times; ++i) {
        (void)links(line);
      }
      return std::max(std::clock() - start, std::clock_t{1});
    };
    const std::string whole = openings(800);
    const std::string eighth = openings(100);
    std::clock_t one = std::numeric_limits<std::clock_t>::max();
    std::clock_t eight = one;
    for (int go = 0; go < 20; ++go) {
      one = std::min(one, cost(whole, 25));
      eight = std::min(eight, cost(eighth, 200));
    }
    check(one < 3 * eight, "a line of openings takes the square of its length: " + std::to_string(one) + " to " + std::to_string(eight));
  }

} // namespace

TEST_MAIN(notes_model) {
  checkLinks();
  checkTargets();
  const fs::path base = fs::path("/var/tmp/agent/notes-store-run") / ("model-" + std::to_string(getpid()));
  std::uint64_t first = 1;
  std::uint64_t last = 24;
  if (const char* only = std::getenv("NOTES_SEED"); only != nullptr) {
    first = last = std::strtoull(only, nullptr, 10);
  }
  for (g_seed = first; g_seed <= last; ++g_seed) {
    World world(base, g_seed);
    for (g_step = 0; g_step < 120; ++g_step) {
      world.step();
    }
    world.finish();
  }
  fs::remove_all(base);
  std::println("notes model: {} seeds of 120 steps", last - first + 1);
  return 0;
}
