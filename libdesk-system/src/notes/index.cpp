#include "notes/index.h"

#include "notes/links.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <glib.h>
#include <memory>
#include <tuple>
#include <utility>

namespace desk::notes {

  namespace {

    constexpr std::string_view kMagic = "ANDNOTES";
    // Bumped when the entry layout or what an entry holds changes.
    constexpr std::uint32_t kVersion = 6;
    // The magic, the version, and the size and checksum of the two parts: what the lists show, then the texts.
    constexpr std::size_t kHeaderSize = kMagic.size() + 5 * sizeof(std::uint64_t);
    constexpr std::size_t kMaxPreviewBytes = 200;
    constexpr std::size_t kBatch = 200;

    bool inDeleted(std::string_view path) {
      return path.starts_with(kDeletedFolder) && path.substr(kDeletedFolder.size()).starts_with('/');
    }

    // Title, id, paper, notebook and day.
    std::array<std::string_view, 5> namesOf(std::string_view names) {
      std::array<std::string_view, 5> out;
      for (std::string_view& field : out) {
        const std::size_t end = std::min(names.find('\0'), names.size());
        field = names.substr(0, end);
        names.remove_prefix(std::min(end + 1, names.size()));
      }
      return out;
    }

    std::chrono::sys_time<std::chrono::nanoseconds> writtenAt(const FileStamp& stamp) {
      return std::chrono::sys_time<std::chrono::nanoseconds>(std::chrono::nanoseconds(stamp.modified));
    }

    std::string utf8(std::string text) {
      if (g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr) != FALSE) {
        return text;
      }
      const std::unique_ptr<gchar, decltype(&g_free)> valid(
          g_utf8_make_valid(text.data(), static_cast<gssize>(text.size())), g_free
      );
      return valid.get();
    }

    std::string capped(std::string text, std::size_t limit) {
      if (text.size() > limit) {
        std::size_t cut = limit;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0U) == 0x80U) {
          --cut;
        }
        text.resize(cut);
      }
      return text;
    }

    // The target of the first `![alt](target)` of a line, and where the whole mark is.
    std::optional<Range> findPicture(std::string_view content, std::string& target) {
      if (!content.contains("![")) {
        return std::nullopt;
      }
      const std::vector<Link> found = links(content);
      const auto picture = std::ranges::find(found, Link::Kind::Picture, &Link::kind);
      if (picture == found.end()) {
        return std::nullopt;
      }
      target = std::string(content.substr(picture->target.begin, picture->target.end - picture->target.begin));
      return picture->whole;
    }

    // StringUtils::foldForSearch word by word: GLib composes in time quadratic in the length, and ASCII only needs
    // lowercasing. Nothing composes across the space or newline a word starts with.
    std::string foldNote(std::string_view text) {
      std::string out;
      out.reserve(text.size());
      for (std::size_t at = 0; at < text.size();) {
        const auto wide = std::ranges::find_if(text.substr(at), [](char c) {
          return static_cast<unsigned char>(c) >= 0x80U;
        });
        const auto first = static_cast<std::size_t>(wide - text.substr(at).begin()) + at;
        std::size_t begin = text.size();
        std::size_t end = text.size();
        if (first < text.size()) {
          const std::size_t space = text.find_last_of(" \n", first);
          begin = space == std::string_view::npos || space < at ? at : space;
          end = std::min(text.find_first_of(" \n", first), text.size());
        }
        out += StringUtils::toLower(text.substr(at, begin - at));
        out += StringUtils::foldForSearch(text.substr(begin, end - begin));
        at = end;
      }
      return out;
    }

    std::vector<std::string> queryWords(std::string_view query) {
      std::vector<std::string> words;
      const std::string folded = StringUtils::foldForSearch(query);
      for (std::size_t at = 0; at < folded.size();) {
        const std::size_t start = folded.find_first_not_of(" \t\r\n", at);
        if (start == std::string::npos) {
          break;
        }
        const std::size_t end = std::min(folded.find_first_of(" \t\r\n", start), folded.size());
        words.push_back(folded.substr(start, end - start));
        at = end;
      }
      return words;
    }

    class CacheOut {
    public:
      void number(std::uint64_t value) {
        char bytes[sizeof value];
        std::memcpy(bytes, &value, sizeof value);
        m_bytes.append(bytes, sizeof value);
      }
      void text(std::string_view value) {
        number(value.size());
        m_bytes += value;
      }
      [[nodiscard]] const std::string& bytes() const { return m_bytes; }

    private:
      std::string m_bytes;
    };

    // Every read is bounds checked; after one fails the rest give zeros and ok() is false.
    class CacheIn {
    public:
      explicit CacheIn(std::string_view bytes) : m_bytes(bytes) {}

      std::uint64_t number() {
        std::uint64_t value = 0;
        if (const std::string_view raw = take(sizeof value); raw.size() == sizeof value) {
          std::memcpy(&value, raw.data(), sizeof value);
        }
        return value;
      }
      std::string text() { return std::string(take(number())); }
      [[nodiscard]] bool ok() const { return m_ok; }
      [[nodiscard]] bool done() const { return m_bytes.empty(); }

    private:
      std::string_view take(std::uint64_t count) {
        if (!m_ok || count > m_bytes.size()) {
          m_ok = false;
          return {};
        }
        const std::string_view out = m_bytes.substr(0, count);
        m_bytes.remove_prefix(count);
        return out;
      }

      std::string_view m_bytes;
      bool m_ok = true;
    };

    std::uint64_t checksum(std::string_view bytes) { return std::hash<std::string_view>{}(bytes); }

  } // namespace

  std::string wordsOf(const Line& line, std::string* picture) {
    std::string target;
    const auto mark = line.code ? std::nullopt : findPicture(line.content, target);
    if (!mark) {
      return utf8(plainText(line));
    }
    if (picture != nullptr) {
      *picture = utf8(std::move(target));
    }
    Line rest = line;
    rest.content.erase(mark->begin, mark->end - mark->begin);
    rest.highlights.clear();
    return utf8(plainText(rest));
  }

  std::optional<LocalTime> openTime(const Line& line) {
    if (line.done || !line.when || !line.when->time || !line.when->date.ok()) {
      return std::nullopt;
    }
    return std::chrono::local_days{line.when->date} + *line.when->time;
  }

  std::filesystem::path defaultIndexFile() {
    return std::filesystem::path(xdg::cacheHome()) / "andromeda" / "notes" / "index";
  }

  Index::Index(std::filesystem::path folder, std::filesystem::path cacheFile, Holds holds)
      : m_folder(std::move(folder)), m_cacheFile(std::move(cacheFile)), m_holds(holds) {}

  Index::Entry Index::makeEntry(const std::filesystem::path& path, const FileData& data, Holds holds) {
    const Note note = Note::parse(data.text);
    Entry entry;
    entry.stamp = data.stamp;
    entry.editable = note.editable();
    const bool deleted = inDeleted(path.native());
    const std::filesystem::path folder = path.parent_path();
    std::string notebook = deleted ? std::string() : utf8(folder.string());
    if (deleted) {
      // The notebook it was deleted from.
      if (const auto mark = note.field("deleted"); mark && mark->find(' ') != std::string::npos) {
        notebook = utf8(mark->substr(mark->find(' ') + 1));
      } else if (folder != kDeletedFolder) {
        notebook = utf8(folder.filename().string());
      }
    }
    const std::string title = utf8(note.title(path.stem().string()));
    std::string day = utf8(note.field("day").value_or(""));
    if (!day.empty()) {
      // A note that does not say when it was made counts as the newest.
      day += " " + utf8(note.field("created").value_or("~"));
    }
    for (std::string name :
         {title, utf8(note.field("id").value_or("")), utf8(note.field("desktop").value_or("")), notebook, day}) {
      std::erase(name, '\0');
      entry.names += name;
      entry.names += '\0';
    }
    entry.names.shrink_to_fit();
    if (holds == Holds::Text) {
      entry.words = std::make_unique<Words>();
    }

    bool titleSeen = false;
    for (std::size_t i = 0; i < note.lines().size(); ++i) {
      const Line& line = note.lines()[i];
      if (const auto at = openTime(line); at && !deleted) {
        entry.timed.push_back(*at);
      }
      if (line.key) {
        ++entry.keyPoints;
        entry.keyPointsDone += line.done ? 1U : 0U;
      }
      if (entry.words == nullptr) {
        continue;
      }
      std::string picture;
      const std::string words = wordsOf(line, &picture);
      if (entry.words->picture.empty()) {
        entry.words->picture = std::move(picture);
      }
      if (line.key || (line.when && line.when->date.ok())) {
        const bool check = line.kind == LineKind::Check;
        entry.words->lines.push_back({i, line.content, words, line.key, check, line.done, line.when});
      }
      if (words.empty()) {
        continue;
      }
      if (!titleSeen && words == title) {
        titleSeen = true;
      } else if (entry.words->preview.empty()) {
        entry.words->preview = capped(words, kMaxPreviewBytes);
      }
    }
    std::ranges::sort(entry.timed);
    entry.timed.shrink_to_fit();
    if (entry.words != nullptr) {
      entry.words->foldedTitle = StringUtils::foldForSearch(title);
      const std::string_view body = std::string_view(data.text).substr(note.frontMatter().size());
      entry.words->foldedText = foldNote(utf8(std::string(body)));
    }
    return entry;
  }

  Row Index::rowOf(const std::string& path, const Entry& entry) {
    const auto [title, id, paper, notebook, day] = namesOf(entry.names);
    Row row;
    row.path = path;
    row.notebook = notebook;
    row.id = id;
    row.title = title;
    row.paper = paper;
    if (entry.words != nullptr) {
      row.preview = entry.words->preview;
      row.picture = entry.words->picture;
    }
    row.modified = writtenAt(entry.stamp);
    row.keyPoints = entry.keyPoints;
    row.keyPointsDone = entry.keyPointsDone;
    row.editable = entry.editable;
    row.device = entry.stamp.device;
    row.inode = entry.stamp.inode;
    return row;
  }

  void Index::addAppeared(
      const std::string& path, const Entry& entry, const Entry* before, std::vector<TimedLine>& appeared
  ) {
    static const std::vector<LocalTime> none;
    std::vector<LocalTime> added;
    std::ranges::set_difference(entry.timed, before != nullptr ? before->timed : none, std::back_inserter(added));
    for (const LocalTime at : added) {
      appeared.push_back({path, at, writtenAt(entry.stamp)});
    }
  }

  std::optional<Index::Entry> Index::readEntry(const std::filesystem::path& path) const {
    const auto folder = Folder::open(m_folder, path.parent_path(), false);
    if (!folder) {
      return std::nullopt;
    }
    const auto data = folder->read(path.filename().string());
    if (!data) {
      return std::nullopt;
    }
    return makeEntry(path, *data, m_holds);
  }

  bool Index::refresh(
      const std::atomic<bool>& cancel, const std::function<void(const std::vector<Row>&)>& found,
      std::vector<TimedLine>* appeared
  ) {
    std::vector<std::pair<std::string, FileStamp>> listed;
    for (const std::filesystem::path& relative : noteFolders(m_folder)) {
      if (cancel.load(std::memory_order_relaxed)) {
        return false;
      }
      const auto folder = Folder::open(m_folder, relative, false);
      if (!folder) {
        continue;
      }
      for (const FolderEntry& entry : folder->entries()) {
        if (entry.folder || !isNoteName(entry.name)) {
          continue;
        }
        if (const auto stamp = folder->stamp(entry.name)) {
          listed.emplace_back((relative / entry.name).string(), *stamp);
        }
      }
    }

    bool changed = false;
    std::vector<std::string> stale;
    {
      const std::scoped_lock lock(m_mutex);
      readCachedText();
      std::unordered_map<std::string_view, const FileStamp*> present;
      present.reserve(listed.size());
      for (const auto& [path, stamp] : listed) {
        present.emplace(path, &stamp);
        const auto known = m_entries.find(path);
        if (known == m_entries.end() || known->second.stamp != stamp) {
          stale.push_back(path);
        } else {
          known->second.stamp.device = stamp.device;
        }
      }
      changed = std::erase_if(m_entries, [&](const auto& entry) { return !present.contains(entry.first); }) > 0;
    }

    for (std::size_t start = 0; start < stale.size(); start += kBatch) {
      std::vector<std::pair<std::string, std::optional<Entry>>> batch;
      for (std::size_t i = start; i < std::min(stale.size(), start + kBatch); ++i) {
        if (cancel.load(std::memory_order_relaxed)) {
          return changed;
        }
        batch.emplace_back(stale[i], readEntry(stale[i]));
      }
      std::vector<Row> rows;
      {
        const std::scoped_lock lock(m_mutex);
        for (auto& [path, entry] : batch) {
          if (!entry) {
            changed = m_entries.erase(path) > 0 || changed;
            continue;
          }
          changed = true;
          if (found && !inDeleted(path)) {
            rows.push_back(rowOf(path, *entry));
          }
          const auto known = m_entries.find(path);
          if (appeared != nullptr) {
            addAppeared(path, *entry, known != m_entries.end() ? &known->second : nullptr, *appeared);
          }
          m_entries.insert_or_assign(path, std::move(*entry));
        }
      }
      if (!rows.empty()) {
        found(rows);
      }
    }
    return changed;
  }

  bool Index::update(const std::filesystem::path& note, std::vector<TimedLine>* appeared) {
    const std::string path = note.string();
    if (!isNoteName(note.filename().string())) {
      return false;
    }
    std::optional<FileStamp> stamp;
    if (const auto folder = Folder::open(m_folder, note.parent_path(), false)) {
      if (const auto found = folder->stamp(note.filename().string())) {
        stamp = *found;
      }
    }
    {
      const std::scoped_lock lock(m_mutex);
      const auto known = m_entries.find(path);
      if (stamp && known != m_entries.end() && known->second.stamp == *stamp) {
        known->second.stamp.device = stamp->device;
        return false;
      }
    }
    auto entry = stamp ? readEntry(note) : std::nullopt;
    const std::scoped_lock lock(m_mutex);
    if (!entry) {
      return m_entries.erase(path) > 0;
    }
    const auto known = m_entries.find(path);
    if (appeared != nullptr) {
      addAppeared(path, *entry, known != m_entries.end() ? &known->second : nullptr, *appeared);
    }
    m_entries.insert_or_assign(path, std::move(*entry));
    return true;
  }

  std::vector<const Index::Item*> Index::ordered(bool deleted) const {
    std::vector<const Item*> items;
    items.reserve(m_entries.size());
    for (const Item& item : m_entries) {
      if (inDeleted(item.first) == deleted) {
        items.push_back(&item);
      }
    }
    std::ranges::sort(items, [](const Item* a, const Item* b) {
      return a->second.stamp.modified != b->second.stamp.modified ? a->second.stamp.modified > b->second.stamp.modified
                                                                 : a->first < b->first;
    });
    return items;
  }

  std::vector<Row> Index::rows() const {
    const std::scoped_lock lock(m_mutex);
    std::vector<Row> rows;
    for (const Item* item : ordered(false)) {
      rows.push_back(rowOf(item->first, item->second));
    }
    return rows;
  }

  std::vector<Row> Index::deleted() const {
    const std::scoped_lock lock(m_mutex);
    std::vector<Row> rows;
    for (const Item* item : ordered(true)) {
      rows.push_back(rowOf(item->first, item->second));
    }
    return rows;
  }

  Listing Index::listing() const {
    const std::scoped_lock lock(m_mutex);
    const std::vector<const Item*> items = ordered(false);
    std::size_t lines = 0;
    for (const Item* item : items) {
      lines += item->second.words != nullptr ? item->second.words->lines.size() : 0;
    }
    Listing out;
    out.rows.reserve(items.size());
    out.notes.reserve(items.size());
    out.lines.reserve(lines);
    for (const Item* item : items) {
      if (item->second.words != nullptr && !item->second.words->lines.empty()) {
        const std::vector<ListedLine>& own = item->second.words->lines;
        out.notes.push_back({out.rows.size(), out.lines.size(), own.size()});
        out.lines.insert(out.lines.end(), own.begin(), own.end());
      }
      out.rows.push_back(rowOf(item->first, item->second));
    }
    return out;
  }

  std::vector<ListedLine> Index::keyPoints(const std::filesystem::path& note) const {
    std::vector<ListedLine> points;
    const auto take = [&points](const Entry& entry) {
      std::ranges::copy_if(entry.words->lines, std::back_inserter(points), &ListedLine::key);
    };
    if (m_holds == Holds::Text) {
      const std::scoped_lock lock(m_mutex);
      if (const auto known = m_entries.find(note.string()); known != m_entries.end()) {
        take(known->second);
      }
      return points;
    }
    const auto folder = Folder::open(m_folder, note.parent_path(), false);
    if (!folder) {
      return points;
    }
    if (const auto data = folder->read(note.filename().string())) {
      take(makeEntry(note, *data, Holds::Text));
    }
    return points;
  }

  std::vector<TimedLine> Index::timed(LocalTime from, LocalTime to) const {
    std::vector<TimedLine> out;
    {
      const std::scoped_lock lock(m_mutex);
      for (const auto& [path, entry] : m_entries) {
        for (auto at = std::ranges::lower_bound(entry.timed, from); at != entry.timed.end() && *at <= to; ++at) {
          out.push_back({path, *at, writtenAt(entry.stamp)});
        }
      }
    }
    std::ranges::sort(out, [](const TimedLine& a, const TimedLine& b) {
      return a.at != b.at ? a.at < b.at : a.path.native() < b.path.native();
    });
    return out;
  }

  std::optional<LocalTime> Index::nextTimed(LocalTime from) const {
    const std::scoped_lock lock(m_mutex);
    std::optional<LocalTime> next;
    for (const auto& [path, entry] : m_entries) {
      const auto at = std::ranges::lower_bound(entry.timed, from);
      if (at != entry.timed.end() && (!next || *at < *next)) {
        next = *at;
      }
    }
    return next;
  }

  std::optional<std::vector<Row>> Index::search(std::string_view query, const std::atomic<bool>& cancel) const {
    const std::vector<std::string> words = queryWords(query);
    const std::scoped_lock lock(m_mutex);
    readCachedText();
    std::vector<Row> titled;
    std::vector<Row> others;
    for (const Item* item : ordered(false)) {
      if (cancel.load(std::memory_order_relaxed)) {
        return std::nullopt;
      }
      const Words* text = item->second.words.get();
      if (text == nullptr) {
        continue;
      }
      const bool inTitle = std::ranges::all_of(words, [&](const std::string& word) {
        return text->foldedTitle.contains(word);
      });
      if (inTitle) {
        titled.push_back(rowOf(item->first, item->second));
      } else if (std::ranges::all_of(words, [&](const std::string& word) {
                   return text->foldedTitle.contains(word) || text->foldedText->contains(word);
                 })) {
        others.push_back(rowOf(item->first, item->second));
      }
    }
    std::ranges::move(others, std::back_inserter(titled));
    return titled;
  }

  bool Index::isCopy(const std::filesystem::path& note, std::string_view id) const {
    const std::string self = note.string();
    std::vector<std::pair<std::string, std::string>> holders; // path, title
    std::string title;
    bool indexed = false;
    {
      const std::scoped_lock lock(m_mutex);
      for (const auto& [path, entry] : m_entries) {
        const auto names = namesOf(entry.names);
        if (path == self) {
          indexed = true;
          title = names[0];
        } else if (names[1] == id) {
          holders.emplace_back(path, names[0]);
        }
      }
    }
    // The original: the file named after its title, else the one with the shortest name, then path. A copy's name is
    // its original's with something added.
    const auto rank = [](const std::string& path, const std::string& heading) {
      const std::filesystem::path file(path);
      return std::tuple(
          file.stem().string() != safeFileName(heading), file.filename().string().size(), path.size(), path
      );
    };
    return std::ranges::any_of(holders, [&](const auto& holder) {
      std::error_code error;
      // An entry for a file that is gone (renamed, not yet seen) holds nothing.
      if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(m_folder / holder.first, error))) {
        return false;
      }
      // A note the index has not seen appeared after the one that holds the id.
      return !indexed || rank(holder.first, holder.second) < rank(self, title);
    });
  }

  CaptureTargets Index::captureTargets(std::chrono::year_month_day day) const {
    const std::string wanted = std::format("{:%F} ", day);
    const Item* last = nullptr;
    const Item* today = nullptr;
    // The older by what it says, then the shorter file name, which a copy's is not.
    const auto age = [](const Item& item) {
      const std::filesystem::path file(item.first);
      return std::tuple(namesOf(item.second.names)[4], file.filename().string().size(), std::string_view(item.first));
    };
    const std::scoped_lock lock(m_mutex);
    for (const Item& item : m_entries) {
      if (inDeleted(item.first) || !item.second.editable) {
        continue;
      }
      if (last == nullptr || std::tie(last->second.stamp.modified, last->first)
                                 < std::tie(item.second.stamp.modified, item.first)) {
        last = &item;
      }
      if (namesOf(item.second.names)[4].starts_with(wanted) && (today == nullptr || age(item) < age(*today))) {
        today = &item;
      }
    }
    const auto named = [](const Item* item) -> std::optional<NoteName> {
      if (item == nullptr) {
        return std::nullopt;
      }
      return NoteName{item->first, std::string(namesOf(item->second.names)[0])};
    };
    return {named(last), named(today)};
  }

  bool Index::save() const {
    if (m_holds != Holds::Text) {
      return false;
    }
    CacheOut out;
    CacheOut texts;
    {
      const std::scoped_lock lock(m_mutex);
      readCachedText();
      out.text(m_folder.string());
      out.number(m_entries.size());
      for (const auto& [path, entry] : m_entries) {
        out.text(path);
        out.number(static_cast<std::uint64_t>(entry.stamp.modified));
        out.number(static_cast<std::uint64_t>(entry.stamp.changed));
        out.number(entry.stamp.size);
        out.number(entry.stamp.inode);
        out.number(entry.stamp.device);
        out.text(entry.names);
        out.number(entry.keyPoints);
        out.number(entry.keyPointsDone);
        out.number(entry.editable ? 1 : 0);
        out.number(entry.timed.size());
        for (const LocalTime at : entry.timed) {
          out.number(static_cast<std::uint64_t>(at.time_since_epoch().count()));
        }
        const Words& words = *entry.words;
        for (const std::string* field : {&words.preview, &words.picture, &words.foldedTitle}) {
          out.text(*field);
        }
        texts.text(*words.foldedText);
        out.number(words.lines.size());
        for (const ListedLine& line : words.lines) {
          out.number(line.index);
          out.text(line.content);
          out.text(line.text);
          out.number(line.key ? 1 : 0);
          out.number(line.check ? 1 : 0);
          out.number(line.done ? 1 : 0);
          out.number(line.when ? 1 : 0);
          if (line.when) {
            out.number(static_cast<std::uint64_t>(std::chrono::sys_days(line.when->date).time_since_epoch().count()));
            out.number(line.when->time ? static_cast<std::uint64_t>(line.when->time->count()) + 1 : 0);
          }
        }
      }
    }
    CacheOut header;
    header.number(kVersion);
    for (const CacheOut* part : {&out, &texts}) {
      header.number(part->bytes().size());
      header.number(checksum(part->bytes()));
    }
    const std::string head = std::string(kMagic) + header.bytes();
    // It holds the words of the notes, so it is private.
    return andromeda::writeFileReplacing(m_cacheFile, {head, out.bytes(), texts.bytes()}, 0600, 0700);
  }

  void Index::readCachedText() const {
    std::optional<CachedText> cached = std::exchange(m_cachedText, std::nullopt);
    if (!cached) {
      return;
    }
    std::string bytes(cached->size, '\0');
    const bool whole = cached->file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))
        && checksum(bytes) == cached->sum;
    CacheIn in(whole ? std::string_view(bytes) : std::string_view());
    for (const std::string& path : cached->paths) {
      std::string text = in.text();
      const auto known = m_entries.find(path);
      // One that was read from its note meanwhile has a newer text.
      if (known == m_entries.end() || known->second.words->foldedText) {
        continue;
      }
      known->second.words->foldedText = std::move(text);
      if (!in.ok()) {
        // No file has this stamp, so refresh() reads the note.
        known->second.stamp = {};
      }
    }
  }

  bool Index::load() {
    const std::scoped_lock lock(m_mutex);
    m_entries.clear();
    m_cachedText.reset();
    if (m_holds != Holds::Text) {
      return false;
    }
    std::ifstream stream(m_cacheFile, std::ios::binary | std::ios::ate);
    if (!stream) {
      return false;
    }
    const std::streamoff size = stream.tellg();
    if (size < static_cast<std::streamoff>(kHeaderSize)) {
      return false;
    }
    const std::uint64_t rest = static_cast<std::uint64_t>(size) - kHeaderSize;
    std::string head(kHeaderSize, '\0');
    stream.seekg(0);
    if (!stream.read(head.data(), kHeaderSize) || !head.starts_with(kMagic)) {
      return false;
    }
    CacheIn header(std::string_view(head).substr(kMagic.size()));
    const std::uint64_t version = header.number();
    const std::uint64_t listSize = header.number();
    const std::uint64_t listSum = header.number();
    CachedText texts;
    texts.size = header.number();
    texts.sum = header.number();
    if (version != kVersion || listSize > rest || texts.size != rest - listSize) {
      return false;
    }
    std::string bytes(listSize, '\0');
    if (!stream.read(bytes.data(), static_cast<std::streamsize>(listSize)) || checksum(bytes) != listSum) {
      return false;
    }

    CacheIn in(bytes);
    if (in.text() != m_folder.string()) {
      return false;
    }
    const std::uint64_t count = in.number();
    std::unordered_map<std::string, Entry> entries;
    for (std::uint64_t i = 0; i < count && in.ok(); ++i) {
      Entry entry;
      entry.words = std::make_unique<Words>();
      Words& words = *entry.words;
      const std::string path = in.text();
      entry.stamp.modified = static_cast<std::int64_t>(in.number());
      entry.stamp.changed = static_cast<std::int64_t>(in.number());
      entry.stamp.size = in.number();
      entry.stamp.inode = in.number();
      entry.stamp.device = in.number();
      entry.names = in.text();
      entry.keyPoints = static_cast<std::uint32_t>(in.number());
      entry.keyPointsDone = static_cast<std::uint32_t>(in.number());
      entry.editable = in.number() != 0;
      const std::uint64_t times = in.number();
      for (std::uint64_t n = 0; n < times && in.ok(); ++n) {
        entry.timed.emplace_back(std::chrono::minutes(static_cast<std::int64_t>(in.number())));
      }
      for (std::string* field : {&words.preview, &words.picture, &words.foldedTitle}) {
        *field = in.text();
      }
      const std::uint64_t lines = in.number();
      for (std::uint64_t n = 0; n < lines && in.ok(); ++n) {
        ListedLine line;
        line.index = in.number();
        line.content = in.text();
        line.text = in.text();
        line.key = in.number() != 0;
        line.check = in.number() != 0;
        line.done = in.number() != 0;
        if (in.number() != 0) {
          When when;
          when.date = std::chrono::sys_days(std::chrono::days(static_cast<std::int64_t>(in.number())));
          if (const std::uint64_t minutes = in.number(); minutes != 0) {
            when.time = std::chrono::minutes(minutes - 1);
          }
          line.when = when;
        }
        words.lines.push_back(std::move(line));
      }
      texts.paths.push_back(path);
      entries.emplace(path, std::move(entry));
    }
    if (!in.ok() || !in.done()) {
      return false;
    }
    m_entries = std::move(entries);
    texts.file = std::move(stream);
    m_cachedText = std::move(texts);
    return true;
  }

} // namespace desk::notes
