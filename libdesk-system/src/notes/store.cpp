#include "notes/store.h"

#include "core/log.h"
#include "notes/folder.h"
#include "notes/links.h"
#include "notes/merge.h"
#include "notes/note.h"
#include "protocols/posix_publish_sync.h"
#include "protocols/xdg_dirs.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <format>
#include <glib.h>
#include <memory>
#include <span>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace desk::notes {

  namespace {

    constexpr Logger kLog("notes");
    constexpr std::string_view kPartPrefix = ".part-";
    // `.swap-<name>-<expected>-<written>-<unique>`, digests of the note's name and of two versions.
    constexpr std::string_view kSwapPrefix = ".swap-";
    constexpr std::size_t kDigestLength = 16;
    // Bytes of a file name from a title; leaves room for ` 10000.md` below the 255 of the filesystem.
    constexpr std::size_t kMaxStemBytes = 180;
    constexpr int kMaxAttempts = 16;
    constexpr int kMaxSameName = 10000;

    struct Context {
      const std::filesystem::path& root;
      const Store::CopyCheck& isCopy;
      const Store::StepHook& hook;

      void step(Step step, const std::filesystem::path& note) const {
        if (hook) {
          hook(step, note);
        }
      }
    };

    struct Target {
      std::filesystem::path folder;
      std::string name;
      bool deleted = false;
    };

    std::optional<Target> resolve(const std::filesystem::path& note) {
      if (note.empty() || note.is_absolute()) {
        return std::nullopt;
      }
      std::vector<std::string> parts;
      for (const auto& part : note) {
        parts.push_back(part.string());
      }
      const bool deleted = parts.front() == kDeletedFolder;
      const std::size_t first = deleted ? 1 : 0;
      if (parts.size() <= first || parts.size() - first > 2) {
        return std::nullopt;
      }
      for (std::size_t i = first; i < parts.size(); ++i) {
        if (parts[i].empty() || parts[i].front() == '.' || parts[i].find('\0') != std::string::npos) {
          return std::nullopt;
        }
      }
      if (!isNoteName(parts.back())) {
        return std::nullopt;
      }
      return Target{note.parent_path(), parts.back(), deleted};
    }

    // An existing notebook keeps its name; anything that is not one folder name is made into one.
    std::string notebookName(std::string_view raw) {
      const bool usable = !raw.empty() && raw.size() <= 255 && raw.front() != '.'
          && std::ranges::none_of(raw, [](char c) { return c == '/' || (c >= 0 && c < 0x20) || c == 0x7f; });
      return raw.empty() || usable ? std::string(raw) : safeFileName(raw);
    }

    std::string digest(std::string_view text) {
      const std::unique_ptr<gchar, decltype(&g_free)> hash(
          g_compute_checksum_for_data(G_CHECKSUM_SHA256, reinterpret_cast<const guchar*>(text.data()), text.size()),
          g_free
      );
      return std::string(hash.get(), kDigestLength);
    }

    void discard(const Folder& folder, const std::string& name) { (void)::unlinkat(folder.fd(), name.c_str(), 0); }

    // Moves a file to `<stem>.md`, or `<stem> 2.md` and so on when the name is taken; the new name.
    std::expected<std::string, Failure>
    moveNew(const Folder& from, const std::string& name, const Folder& to, const std::string& stem) {
      const std::string base = stem.size() > kMaxStemBytes ? safeFileName(stem) : stem;
      for (int number = 1; number <= kMaxSameName; ++number) {
        std::string target = number == 1 ? base + ".md" : std::format("{} {}.md", base, number);
        const int error = renameNew(from, name, to, target);
        if (error == 0) {
          from.sync();
          to.sync();
          return target;
        }
        if (error != EEXIST) {
          return std::unexpected(error == ENOENT ? Failure::Missing : Failure::Io);
        }
      }
      return std::unexpected(Failure::Io);
    }

    // What a rewrite would drop with the old file: user attributes (the tags Files sets) and access lists.
    bool copyAttributes(const Folder& folder, const std::string& from, int to) {
      const Fd source{::openat(folder.fd(), from.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
      if (!source) {
        // Gone or replaced meanwhile: the swap finds that out.
        return errno == ENOENT || errno == ELOOP;
      }
      const ssize_t length = ::flistxattr(source.get(), nullptr, 0);
      if (length <= 0) {
        return length == 0 || errno == ENOTSUP;
      }
      std::string names(static_cast<std::size_t>(length), '\0');
      const ssize_t listed = ::flistxattr(source.get(), names.data(), names.size());
      if (listed < 0) {
        return false;
      }
      std::string value;
      for (std::size_t at = 0; at < static_cast<std::size_t>(listed);) {
        const char* name = names.c_str() + at;
        const std::string_view key = name;
        at += key.size() + 1;
        if (!key.starts_with("user.") && !key.starts_with("system.posix_acl_")) {
          continue;
        }
        const ssize_t size = ::fgetxattr(source.get(), name, nullptr, 0);
        if (size < 0) {
          if (errno == ENODATA) {
            continue;
          }
          return false;
        }
        value.resize(static_cast<std::size_t>(size));
        const ssize_t read = ::fgetxattr(source.get(), name, value.data(), value.size());
        if (read < 0 || ::fsetxattr(to, name, value.data(), static_cast<std::size_t>(read), 0) != 0) {
          return false;
        }
      }
      return true;
    }

    // What the new file takes over from the note it replaces.
    struct Replaced {
      const std::string& name;
      unsigned mode = 0;
    };

    // A synced file holding `text`, not yet under any note's name.
    std::expected<std::string, Failure> writePart(
        const Context& context, const Folder& folder, const std::filesystem::path& note, std::string_view text,
        const std::optional<Replaced>& replaced
    ) {
      std::string part = std::string(kPartPrefix) + StringUtils::generateUuid();
      const Fd file{::openat(
          folder.fd(), part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, replaced ? replaced->mode : 0666U
      )};
      if (!file) {
        return std::unexpected(Failure::Io);
      }
      context.step(Step::PartCreated, note);
      // A rewritten note keeps its mode whatever the umask says.
      bool ok = !replaced
          || (::fchmod(file.get(), replaced->mode) == 0 && copyAttributes(folder, replaced->name, file.get()));
      for (std::size_t done = 0; ok && done < text.size();) {
        const ssize_t count = ::write(file.get(), text.data() + done, text.size() - done);
        if (count > 0) {
          done += static_cast<std::size_t>(count);
        } else {
          ok = count < 0 && errno == EINTR;
        }
      }
      if (!ok || !andromeda::syncPublicationFd(file.get(), context.root / note)) {
        discard(folder, part);
        return std::unexpected(Failure::Io);
      }
      context.step(Step::PartWritten, note);
      return part;
    }

    void giveOwnId(const Context& context, const std::filesystem::path& path, std::string& text) {
      Note note = Note::parse(text);
      const auto id = note.field("id");
      if (id && context.isCopy(path, *id) && note.setField("id", StringUtils::generateUuid())) {
        text = note.text();
      }
    }

    // Writes `next`, an edit of `base`, to a note of a locked folder and returns what the file then holds. A version
    // another program put there in the meantime stays on disk until it is merged into the note.
    std::expected<std::string, Failure> publish(
        const Context& context, const Folder& folder, const std::string& name, std::string base, std::string next
    ) {
      const std::filesystem::path note = folder.relative() / name;
      std::vector<std::string> displaced;
      const auto finished = [&](std::string text) {
        for (const std::string& swap : displaced) {
          discard(folder, swap);
        }
        folder.sync();
        return text;
      };

      for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        const auto current = folder.read(name);
        if (!current && current.error() != Failure::Missing) {
          return std::unexpected(current.error());
        }
        std::string result;
        if (!current) {
          if (next == base) {
            return std::unexpected(Failure::Missing);
          }
          result = next;
        } else if (current->text == base) {
          result = next;
        } else {
          if (next != base && !editable(current->text)) {
            return std::unexpected(Failure::Refused);
          }
          result = merge(base, next, current->text);
        }
        if (current && result == current->text) {
          return finished(std::move(result));
        }
        giveOwnId(context, note, result);

        const auto part = writePart(
            context, folder, note, result, current ? std::optional(Replaced{name, current->mode}) : std::nullopt
        );
        if (!part) {
          return std::unexpected(part.error());
        }
        if (!current) {
          context.step(Step::Staged, note);
          const int error = renameNew(folder, *part, folder, name);
          if (error == 0) {
            context.step(Step::Published, note);
            return finished(std::move(result));
          }
          discard(folder, *part);
          if (error != EEXIST) {
            return std::unexpected(Failure::Io);
          }
          continue;
        }

        const std::string swap = std::format(
            "{}{}-{}-{}-{}", kSwapPrefix, digest(name), digest(current->text), digest(result),
            StringUtils::generateUuid()
        );
        if (::renameat(folder.fd(), part->c_str(), folder.fd(), swap.c_str()) != 0) {
          discard(folder, *part);
          return std::unexpected(Failure::Io);
        }
        context.step(Step::Staged, note);
        if (!andromeda::exchangeExistingFiles(folder.pathOf(swap), folder.pathOf(name))) {
          const int error = errno;
          if (error == ENOENT) {
            discard(folder, swap);
            continue;
          }
          if (withoutFlag(error)) {
            // No atomic swap here: compare once more, then replace.
            const auto again = folder.read(name);
            if (!again || again->text != current->text) {
              discard(folder, swap);
              continue;
            }
            if (::renameat(folder.fd(), swap.c_str(), folder.fd(), name.c_str()) == 0) {
              context.step(Step::Published, note);
              return finished(std::move(result));
            }
          }
          discard(folder, swap);
          return std::unexpected(Failure::Io);
        }
        folder.sync();
        context.step(Step::Published, note);

        const auto old = folder.read(swap);
        if (old && old->text == current->text) {
          discard(folder, swap);
          return finished(std::move(result));
        }
        if (!old || !editable(old->text)) {
          // It cannot be merged: put it back, and drop ours only if that is what came out.
          if (andromeda::exchangeExistingFiles(folder.pathOf(swap), folder.pathOf(name))) {
            if (const auto ours = folder.read(swap); ours && ours->text == result) {
              discard(folder, swap);
            }
          }
          return std::unexpected(old ? Failure::Refused : old.error());
        }
        displaced.push_back(swap);
        next = merge(current->text, result, old->text);
        base = std::move(result);
      }
      return std::unexpected(Failure::Busy);
    }

    bool isLeftover(std::string_view name) { return name.starts_with(kPartPrefix) || name.starts_with(kSwapPrefix); }

    // Under the folder lock no writer is at work, so every part and swap file is what a crash left.
    std::expected<void, Failure> recoverFolder(const Context& context, const Folder& folder) {
      const std::vector<FolderEntry> entries = folder.entries();
      for (const FolderEntry& entry : entries) {
        if (entry.folder || !isLeftover(entry.name)) {
          continue;
        }
        if (entry.name.starts_with(kPartPrefix)) {
          discard(folder, entry.name);
          continue;
        }
        const std::size_t nameAt = kSwapPrefix.size();
        const std::size_t expectedAt = nameAt + kDigestLength + 1;
        const std::size_t writtenAt = expectedAt + kDigestLength + 1;
        if (entry.name.size() < writtenAt + kDigestLength) {
          continue;
        }
        const auto held = folder.read(entry.name);
        if (!held) {
          // It stays for a later try: one unreadable leftover must not stop every write in the folder.
          kLog.warn("cannot read {}", (context.root / folder.relative() / entry.name).string());
          continue;
        }
        const std::string content = digest(held->text);
        const std::string_view swap = entry.name;
        // The swap never happened, or gave back the version the writer expected.
        if (content == swap.substr(expectedAt, kDigestLength) || content == swap.substr(writtenAt, kDigestLength)) {
          discard(folder, entry.name);
          continue;
        }

        const auto note = std::ranges::find_if(entries, [&](const FolderEntry& candidate) {
          return !candidate.folder && isNoteName(candidate.name)
              && digest(candidate.name) == swap.substr(nameAt, kDigestLength);
        });
        if (note != entries.end()) {
          const auto current = folder.read(note->name);
          if (current && editable(current->text) && editable(held->text)) {
            const auto written =
                publish(context, folder, note->name, current->text, combine(current->text, held->text));
            if (!written) {
              return std::unexpected(written.error());
            }
            discard(folder, entry.name);
            continue;
          }
        }
        // There is no note to merge it into: it becomes a note of its own.
        const std::string stem = safeFileName(Note::parse(held->text).title("Recovered"));
        if (const auto moved = moveNew(folder, entry.name, folder, stem); !moved) {
          return std::unexpected(moved.error());
        }
      }
      return {};
    }

    struct Held {
      Folder folder;
      Fd lock;
    };

    // Opens and locks a folder, finishing what a crash left in it.
    std::expected<Held, Failure> hold(const Context& context, const std::filesystem::path& relative, bool create) {
      auto folder = Folder::open(context.root, relative, create);
      if (!folder) {
        return std::unexpected(folder.error());
      }
      auto lock = lockFolder(*folder);
      if (!lock) {
        return std::unexpected(lock.error());
      }
      if (const auto recovered = recoverFolder(context, *folder); !recovered) {
        return std::unexpected(recovered.error());
      }
      return Held{std::move(*folder), std::move(*lock)};
    }

    // Two different folders, locked in one order by every writer.
    std::expected<std::pair<Held, Held>, Failure>
    holdBoth(const Context& context, const std::filesystem::path& source, const std::filesystem::path& target) {
      const bool sourceFirst = source.native() < target.native();
      auto first = hold(context, sourceFirst ? source : target, !sourceFirst);
      if (!first) {
        return std::unexpected(first.error());
      }
      auto second = hold(context, sourceFirst ? target : source, sourceFirst);
      if (!second) {
        return std::unexpected(second.error());
      }
      if (sourceFirst) {
        return std::pair{std::move(*first), std::move(*second)};
      }
      return std::pair{std::move(*second), std::move(*first)};
    }

    std::optional<std::size_t> findLine(const Note& note, const LineRef& ref) {
      std::optional<std::size_t> best;
      const auto distance = [&](std::size_t at) { return at > ref.index ? at - ref.index : ref.index - at; };
      for (std::size_t i = 0; i < note.lines().size(); ++i) {
        if (note.lines()[i].content == ref.content && (!best || distance(i) < distance(*best))) {
          best = i;
        }
      }
      return best;
    }

    std::expected<void, Failure> applyEdit(Note& note, const CheckLine& edit) {
      if (const auto at = findLine(note, edit.line)) {
        if (note.lines()[*at].kind != LineKind::Check) {
          return std::unexpected(Failure::LineNotFound);
        }
        return note.setDone(*at, edit.done) ? std::expected<void, Failure>() : std::unexpected(Failure::Refused);
      }
      // Already in the wanted state: another writer got there first.
      Note wanted = Note::parse(edit.line.content);
      if (!wanted.lines().empty() && wanted.setDone(0, edit.done)
          && findLine(note, {wanted.lines().front().content, edit.line.index})) {
        return {};
      }
      return std::unexpected(Failure::LineNotFound);
    }

    std::expected<void, Failure> applyEdit(Note& note, const ChangeLine& edit) {
      bool applied = false;
      if (const auto at = findLine(note, edit.line)) {
        applied = note.setContent(*at, edit.content);
      } else if (findLine(note, {edit.content, edit.line.index})) {
        applied = true;
      } else {
        // The line was changed meanwhile: keep both, ours after theirs.
        applied = note.addLine(std::min(edit.line.index + 1, note.lines().size()), edit.content);
      }
      return applied ? std::expected<void, Failure>() : std::unexpected(Failure::Refused);
    }

    std::expected<void, Failure> applyEdit(Note& note, const AddLine& edit) {
      std::size_t before = note.lines().size();
      if (edit.after) {
        const auto at = findLine(note, *edit.after);
        before = std::min(at.value_or(edit.after->index) + 1, note.lines().size());
      }
      return note.addLine(before, edit.content) ? std::expected<void, Failure>() : std::unexpected(Failure::Refused);
    }

    // Where the check list the note ends with takes one more line; its end when it ends with something else.
    std::size_t checkListEnd(const Note& note) {
      const std::vector<Line>& lines = note.lines();
      const auto blank = [](const Line& line) { return line.content.find_first_not_of(" \t") == std::string::npos; };
      std::size_t end = lines.size();
      while (end > 0 && blank(lines[end - 1])) {
        --end;
      }
      std::size_t at = end;
      // The indented lines under an item belong to it.
      while (at > 0 && lines[at - 1].kind == LineKind::Text && !blank(lines[at - 1])
             && (lines[at - 1].content.front() == ' ' || lines[at - 1].content.front() == '\t')) {
        --at;
      }
      return at > 0 && lines[at - 1].kind == LineKind::Check ? end : lines.size();
    }

    std::expected<void, Failure> applyEdit(Note& note, const AppendLines& edit) {
      for (const std::string& line : edit.lines) {
        const Note one = Note::parse(line);
        const bool check = !one.lines().empty() && one.lines().front().kind == LineKind::Check;
        if (!note.addLine(check ? checkListEnd(note) : note.lines().size(), line)) {
          return std::unexpected(Failure::Refused);
        }
      }
      return {};
    }

    std::expected<void, Failure> applyEdit(Note& note, const RetimeLine& edit) {
      const auto at = findLine(note, edit.line);
      if (!at) {
        return std::unexpected(Failure::LineNotFound);
      }
      return note.setWhen(*at, edit.when) ? std::expected<void, Failure>() : std::unexpected(Failure::Refused);
    }

    std::string nowStamp() {
      return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
    }

    std::string stemOf(const std::string& name) { return name.substr(0, name.size() - 3); }

    // A note about to change its folder, with relative targets that still name the same files; one that cannot be
    // rewritten keeps its bytes.
    std::string retargeted(std::string text, const std::filesystem::path& from, const std::filesystem::path& to) {
      return editable(text) ? rebaseTargets(text, from, to) : text;
    }

    // `stem` is `wanted`, or `wanted` with the number a taken name gets.
    bool namedAfter(std::string_view stem, std::string_view wanted) {
      if (stem == wanted) {
        return true;
      }
      if (stem.size() <= wanted.size() + 1 || !stem.starts_with(wanted) || stem[wanted.size()] != ' ') {
        return false;
      }
      const std::string_view number = stem.substr(wanted.size() + 1);
      return std::ranges::all_of(number, [](char c) { return c >= '0' && c <= '9'; });
    }

  } // namespace

  bool isNotePath(const std::filesystem::path& note) {
    const auto target = resolve(note);
    return target && !target->deleted;
  }

  std::expected<std::string, Failure> editText(std::string text, std::span<const LineEdit> edits) {
    Note note = Note::parse(std::move(text));
    if (!note.editable()) {
      return std::unexpected(Failure::Refused);
    }
    for (const LineEdit& edit : edits) {
      if (const auto applied = std::visit([&](const auto& one) { return applyEdit(note, one); }, edit); !applied) {
        return std::unexpected(applied.error());
      }
    }
    return note.text();
  }

  std::string safeFileName(std::string_view title) {
    std::string name;
    for (std::size_t at = 0; at < title.size();) {
      const gunichar c = g_utf8_get_char_validated(title.data() + at, static_cast<gssize>(title.size() - at));
      if (c == 0 || c == static_cast<gunichar>(-1) || c == static_cast<gunichar>(-2)) {
        ++at;
        continue;
      }
      const std::size_t length = static_cast<std::size_t>(g_unichar_to_utf8(c, nullptr));
      if (c == '\t' || c == '\n') {
        name += ' ';
      } else if (c == '/') {
        name += '-';
      } else if (g_unichar_iscntrl(c) == FALSE) {
        name += title.substr(at, length);
      }
      at += length;
    }
    const std::size_t start = name.find_first_not_of(". ");
    name.erase(0, std::min(start, name.size()));
    if (name.size() > kMaxStemBytes) {
      std::size_t cut = kMaxStemBytes;
      while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0U) == 0x80U) {
        --cut;
      }
      name.resize(cut);
    }
    while (!name.empty() && name.back() == ' ') {
      name.pop_back();
    }
    return name.empty() ? "Untitled" : name;
  }

  std::filesystem::path defaultNotesFolder() {
    const char* documents = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
    return (documents != nullptr ? std::filesystem::path(documents) : std::filesystem::path(xdg::home()) / "Documents")
        / "Notes";
  }

  Store::Store(std::filesystem::path folder, CopyCheck isCopy, StepHook hook)
      : m_folder(std::move(folder)), m_isCopy(std::move(isCopy)), m_hook(std::move(hook)) {}

  std::expected<Document, Failure> Store::create(std::string_view notebook, std::string_view text) {
    const Context context{m_folder, m_isCopy, m_hook};
    Note note = Note::parse(std::string(text));
    if (!note.setField("id", StringUtils::generateUuid())
        || (!note.field("created") && !note.setField("created", nowStamp()))) {
      return std::unexpected(Failure::Refused);
    }
    const auto held = hold(context, notebookName(notebook), true);
    if (!held) {
      return std::unexpected(held.error());
    }
    const std::string stem = safeFileName(note.title(""));
    const std::filesystem::path wanted = held->folder.relative() / (stem + ".md");
    const auto part = writePart(context, held->folder, wanted, note.text(), std::nullopt);
    if (!part) {
      return std::unexpected(part.error());
    }
    context.step(Step::Staged, wanted);
    const auto name = moveNew(held->folder, *part, held->folder, stem);
    if (!name) {
      discard(held->folder, *part);
      return std::unexpected(name.error());
    }
    const std::filesystem::path path = held->folder.relative() / *name;
    context.step(Step::Published, path);
    return Document{path, note.text()};
  }

  std::expected<Document, Failure> Store::load(const std::filesystem::path& note) const {
    const auto target = resolve(note);
    if (!target) {
      return std::unexpected(Failure::Outside);
    }
    const auto folder = Folder::open(m_folder, target->folder, false);
    if (!folder) {
      return std::unexpected(folder.error());
    }
    auto data = folder->read(target->name);
    if (!data) {
      return std::unexpected(data.error());
    }
    return Document{note, std::move(data->text)};
  }

  std::expected<Document, Failure>
  Store::save(const std::filesystem::path& note, std::string_view base, std::string_view next) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target) {
      return std::unexpected(Failure::Outside);
    }
    const bool edited = next != base;
    if (edited && (!editable(base) || !editable(next))) {
      return std::unexpected(Failure::Refused);
    }
    const auto held = hold(context, target->folder, edited);
    if (!held) {
      return std::unexpected(held.error());
    }
    auto text = publish(context, held->folder, target->name, std::string(base), std::string(next));
    if (!text) {
      return std::unexpected(text.error());
    }
    return Document{note, std::move(*text)};
  }

  std::expected<Document, Failure> Store::edit(const std::filesystem::path& note, const LineEdit& edit) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target) {
      return std::unexpected(Failure::Outside);
    }
    const auto held = hold(context, target->folder, false);
    if (!held) {
      return std::unexpected(held.error());
    }
    auto current = held->folder.read(target->name);
    if (!current) {
      return std::unexpected(current.error());
    }
    Note changed = Note::parse(current->text);
    if (!changed.editable()) {
      return std::unexpected(Failure::Refused);
    }
    if (const auto applied = std::visit([&](const auto& one) { return applyEdit(changed, one); }, edit); !applied) {
      return std::unexpected(applied.error());
    }
    auto text = publish(context, held->folder, target->name, std::move(current->text), changed.text());
    if (!text) {
      return std::unexpected(text.error());
    }
    return Document{note, std::move(*text)};
  }

  std::expected<std::filesystem::path, Failure> Store::followTitle(const std::filesystem::path& note) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target || target->deleted) {
      return std::unexpected(Failure::Outside);
    }
    const auto held = hold(context, target->folder, false);
    if (!held) {
      return std::unexpected(held.error());
    }
    auto data = held->folder.read(target->name);
    if (!data) {
      return std::unexpected(data.error());
    }
    const Note parsed = Note::parse(std::move(data->text));
    const std::string stem = stemOf(target->name);
    const std::string title = parsed.editable() ? parsed.title(stem) : stem;
    if (title == stem || namedAfter(stem, safeFileName(title))) {
      return note;
    }
    context.step(Step::Moving, note);
    const auto name = moveNew(held->folder, target->name, held->folder, safeFileName(title));
    if (!name) {
      return std::unexpected(name.error());
    }
    return target->folder / *name;
  }

  std::expected<std::filesystem::path, Failure>
  Store::move(const std::filesystem::path& note, std::string_view notebook) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target || target->deleted) {
      return std::unexpected(Failure::Outside);
    }
    const std::filesystem::path destination = notebookName(notebook);
    if (destination == target->folder) {
      return note;
    }
    const auto held = holdBoth(context, target->folder, destination);
    if (!held) {
      return std::unexpected(held.error());
    }
    const auto current = held->first.folder.read(target->name);
    if (!current) {
      return std::unexpected(current.error());
    }
    const std::string rewritten = retargeted(current->text, target->folder, destination);
    if (rewritten != current->text) {
      if (const auto written = publish(context, held->first.folder, target->name, current->text, rewritten); !written) {
        return std::unexpected(written.error());
      }
    }
    context.step(Step::Moving, note);
    const auto name = moveNew(held->first.folder, target->name, held->second.folder, stemOf(target->name));
    if (!name) {
      return std::unexpected(name.error());
    }
    return destination / *name;
  }

  std::expected<std::filesystem::path, Failure> Store::remove(const std::filesystem::path& note) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target || target->deleted) {
      return std::unexpected(Failure::Outside);
    }
    const auto document = load(note);
    if (!document) {
      return std::unexpected(document.error());
    }
    const std::string mark = nowStamp() + " " + target->folder.string();
    // A note that cannot be rewritten remembers its notebook in the folder it is moved to instead.
    const bool markable = Note::parse(document->text).setField("deleted", mark);
    const std::filesystem::path destination =
        markable ? std::filesystem::path(kDeletedFolder) : std::filesystem::path(kDeletedFolder) / target->folder;
    const auto held = holdBoth(context, target->folder, destination);
    if (!held) {
      return std::unexpected(held.error());
    }
    const auto current = held->first.folder.read(target->name);
    if (!current) {
      return std::unexpected(current.error());
    }
    Note marked = Note::parse(current->text);
    const bool set = markable && marked.setField("deleted", mark);
    const std::string rewritten = retargeted(set ? marked.text() : current->text, target->folder, destination);
    if (rewritten != current->text) {
      if (const auto written = publish(context, held->first.folder, target->name, current->text, rewritten); !written) {
        return std::unexpected(written.error());
      }
    }
    context.step(Step::Moving, note);
    const auto name = moveNew(held->first.folder, target->name, held->second.folder, stemOf(target->name));
    if (!name) {
      return std::unexpected(name.error());
    }
    return destination / *name;
  }

  std::expected<std::filesystem::path, Failure> Store::restore(const std::filesystem::path& note) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target || !target->deleted) {
      return std::unexpected(Failure::Outside);
    }
    const auto document = load(note);
    if (!document) {
      return std::unexpected(document.error());
    }
    std::string notebook = target->folder == kDeletedFolder ? std::string() : target->folder.filename().string();
    if (const auto mark = Note::parse(document->text).field("deleted")) {
      const std::size_t space = mark->find(' ');
      notebook = space == std::string::npos ? std::string() : mark->substr(space + 1);
    }
    const std::filesystem::path destination = notebookName(notebook);
    const auto held = holdBoth(context, target->folder, destination);
    if (!held) {
      return std::unexpected(held.error());
    }
    context.step(Step::Moving, note);
    const Folder& folder = held->second.folder;
    const auto name = moveNew(held->first.folder, target->name, folder, stemOf(target->name));
    if (!name) {
      return std::unexpected(name.error());
    }
    const auto current = folder.read(*name);
    if (!current) {
      return std::unexpected(current.error());
    }
    Note unmarked = Note::parse(current->text);
    const bool cleared = unmarked.field("deleted") && unmarked.setField("deleted", std::nullopt);
    const std::string rewritten = retargeted(cleared ? unmarked.text() : current->text, target->folder, destination);
    if (rewritten != current->text) {
      if (const auto written = publish(context, folder, *name, current->text, rewritten); !written) {
        return std::unexpected(written.error());
      }
    }
    return destination / *name;
  }

  std::expected<void, Failure> Store::deleteForever(const std::filesystem::path& note) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target || !target->deleted) {
      return std::unexpected(Failure::Outside);
    }
    const auto held = hold(context, target->folder, false);
    if (!held) {
      return std::unexpected(held.error());
    }
    if (::unlinkat(held->folder.fd(), target->name.c_str(), 0) != 0) {
      return std::unexpected(errno == ENOENT ? Failure::Missing : Failure::Io);
    }
    held->folder.sync();
    return {};
  }

  std::expected<bool, Failure> Store::discardEmpty(const std::filesystem::path& note, std::string_view made) {
    const Context context{m_folder, m_isCopy, m_hook};
    const auto target = resolve(note);
    if (!target || target->deleted) {
      return std::unexpected(Failure::Outside);
    }
    const auto held = hold(context, target->folder, false);
    if (!held) {
      return std::unexpected(held.error());
    }
    const auto current = held->folder.read(target->name);
    if (!current) {
      return std::unexpected(current.error());
    }
    const std::string_view body = splitSections(current->text).body;
    if (current->text != made || body.find_first_not_of(" \t\r\n") != std::string_view::npos) {
      return false;
    }
    if (::unlinkat(held->folder.fd(), target->name.c_str(), 0) != 0) {
      return std::unexpected(errno == ENOENT ? Failure::Missing : Failure::Io);
    }
    held->folder.sync();
    return true;
  }

  std::expected<void, Failure> Store::recover() {
    const Context context{m_folder, m_isCopy, m_hook};
    for (const std::filesystem::path& relative : noteFolders(m_folder)) {
      const auto folder = Folder::open(m_folder, relative, false);
      if (!folder) {
        continue;
      }
      const auto entries = folder->entries();
      if (std::ranges::none_of(entries, [](const FolderEntry& entry) { return isLeftover(entry.name); })) {
        continue;
      }
      if (const auto held = hold(context, relative, false); !held) {
        return std::unexpected(held.error());
      }
    }
    return {};
  }

} // namespace desk::notes
