#include "notes/index.h"

#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <glib.h>
#include <memory>
#include <tuple>
#include <utility>

namespace desk::notes {

  namespace {

    constexpr std::string_view kMagic = "ANDNOTES";
    // Bumped when the entry layout or what an entry holds changes.
    constexpr std::uint32_t kVersion = 2;
    constexpr std::size_t kHeaderSize = 8 + 4 + 8 + 8;
    constexpr std::size_t kMaxPreviewBytes = 200;
    constexpr std::size_t kBatch = 200;

    bool inDeleted(const std::filesystem::path& path) {
      return !path.empty() && *path.begin() == std::filesystem::path(kDeletedFolder);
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
    std::optional<std::pair<std::size_t, std::size_t>> findPicture(std::string_view content, std::string& target) {
      for (std::size_t at = content.find("!["); at != std::string_view::npos; at = content.find("![", at + 1)) {
        const std::size_t middle = content.find("](", at + 2);
        if (middle == std::string_view::npos) {
          break;
        }
        std::size_t end = middle + 2;
        for (int depth = 0; end < content.size() && (content[end] != ')' || depth > 0); ++end) {
          depth += content[end] == '(' ? 1 : content[end] == ')' ? -1 : 0;
        }
        if (end >= content.size()) {
          break;
        }
        target = std::string(content.substr(middle + 2, end - middle - 2));
        return std::pair{at, end + 1};
      }
      return std::nullopt;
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

  std::filesystem::path defaultIndexFile() {
    return std::filesystem::path(xdg::cacheHome()) / "andromeda" / "notes" / "index";
  }

  Index::Index(std::filesystem::path folder, std::filesystem::path cacheFile)
      : m_folder(std::move(folder)), m_cacheFile(std::move(cacheFile)) {}

  Index::Entry Index::makeEntry(const std::filesystem::path& path, const FileData& data) {
    const Note note = Note::parse(data.text);
    Entry entry;
    entry.stamp = data.stamp;
    Row& row = entry.row;
    row.path = path;
    const std::filesystem::path folder = path.parent_path();
    row.notebook = inDeleted(path) ? std::string() : utf8(folder.string());
    row.id = utf8(note.field("id").value_or(""));
    row.paper = utf8(note.field("desktop").value_or(""));
    if (inDeleted(path)) {
      // The notebook it was deleted from.
      if (const auto mark = note.field("deleted"); mark && mark->find(' ') != std::string::npos) {
        row.notebook = utf8(mark->substr(mark->find(' ') + 1));
      } else if (folder != kDeletedFolder) {
        row.notebook = utf8(folder.filename().string());
      }
    }
    const std::string stem = path.stem().string();
    row.title = utf8(note.title(stem));
    row.modified = std::chrono::sys_time<std::chrono::nanoseconds>(std::chrono::nanoseconds(data.stamp.modified));
    row.editable = note.editable();
    row.device = data.stamp.device;
    row.inode = data.stamp.inode;

    bool titleSeen = false;
    for (std::size_t i = 0; i < note.lines().size(); ++i) {
      const Line& line = note.lines()[i];
      std::string words = plainText(line);
      std::string target;
      if (const auto mark = line.code ? std::nullopt : findPicture(line.content, target)) {
        if (row.picture.empty()) {
          row.picture = utf8(target);
        }
        Line rest = line;
        rest.content.erase(mark->first, mark->second - mark->first);
        rest.highlights.clear();
        words = plainText(rest);
      }
      if (line.key) {
        const bool check = line.kind == LineKind::Check;
        ++row.keyPoints;
        row.keyPointsDone += line.done ? 1 : 0;
        entry.keyPoints.push_back({path, row.title, i, line.content, utf8(words), check, line.done, line.when});
      }
      if (words.empty()) {
        continue;
      }
      if (!titleSeen && utf8(words) == row.title) {
        titleSeen = true;
      } else if (row.preview.empty()) {
        row.preview = capped(utf8(words), kMaxPreviewBytes);
      }
    }
    entry.foldedTitle = StringUtils::foldForSearch(row.title);
    const std::string_view body = std::string_view(data.text).substr(note.frontMatter().size());
    entry.foldedText = foldNote(utf8(std::string(body)));
    return entry;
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
    return makeEntry(path, *data);
  }

  bool Index::refresh(const std::atomic<bool>& cancel, const std::function<void(const std::vector<Row>&)>& found) {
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
      std::unordered_map<std::string_view, const FileStamp*> present;
      present.reserve(listed.size());
      for (const auto& [path, stamp] : listed) {
        present.emplace(path, &stamp);
        const auto known = m_entries.find(path);
        if (known == m_entries.end() || known->second.stamp != stamp) {
          stale.push_back(path);
        } else {
          known->second.stamp.device = known->second.row.device = stamp.device;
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
            rows.push_back(entry->row);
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

  bool Index::update(const std::filesystem::path& note) {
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
        known->second.stamp.device = known->second.row.device = stamp->device;
        return false;
      }
    }
    auto entry = stamp ? readEntry(note) : std::nullopt;
    const std::scoped_lock lock(m_mutex);
    if (!entry) {
      return m_entries.erase(path) > 0;
    }
    m_entries.insert_or_assign(path, std::move(*entry));
    return true;
  }

  std::vector<const Index::Entry*> Index::ordered(bool deleted) const {
    std::vector<const Entry*> entries;
    entries.reserve(m_entries.size());
    for (const auto& [path, entry] : m_entries) {
      if (inDeleted(entry.row.path) == deleted) {
        entries.push_back(&entry);
      }
    }
    std::ranges::sort(entries, [](const Entry* a, const Entry* b) {
      return a->row.modified != b->row.modified ? a->row.modified > b->row.modified
                                                : a->row.path.native() < b->row.path.native();
    });
    return entries;
  }

  std::vector<Row> Index::rows() const {
    const std::scoped_lock lock(m_mutex);
    std::vector<Row> rows;
    for (const Entry* entry : ordered(false)) {
      rows.push_back(entry->row);
    }
    return rows;
  }

  std::vector<Row> Index::deleted() const {
    const std::scoped_lock lock(m_mutex);
    std::vector<Row> rows;
    for (const Entry* entry : ordered(true)) {
      rows.push_back(entry->row);
    }
    return rows;
  }

  std::vector<KeyPoint> Index::keyPoints() const {
    const std::scoped_lock lock(m_mutex);
    std::vector<KeyPoint> points;
    for (const Entry* entry : ordered(false)) {
      points.insert(points.end(), entry->keyPoints.begin(), entry->keyPoints.end());
    }
    return points;
  }

  std::optional<std::vector<Row>> Index::search(std::string_view query, const std::atomic<bool>& cancel) const {
    const std::vector<std::string> words = queryWords(query);
    const std::scoped_lock lock(m_mutex);
    std::vector<Row> titled;
    std::vector<Row> others;
    for (const Entry* entry : ordered(false)) {
      if (cancel.load(std::memory_order_relaxed)) {
        return std::nullopt;
      }
      const bool inTitle = std::ranges::all_of(words, [&](const std::string& word) {
        return entry->foldedTitle.contains(word);
      });
      if (inTitle) {
        titled.push_back(entry->row);
      } else if (std::ranges::all_of(words, [&](const std::string& word) {
                   return entry->foldedTitle.contains(word) || entry->foldedText.contains(word);
                 })) {
        others.push_back(entry->row);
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
        if (path == self) {
          indexed = true;
          title = entry.row.title;
        } else if (entry.row.id == id) {
          holders.emplace_back(path, entry.row.title);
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

  bool Index::save() const {
    CacheOut out;
    {
      const std::scoped_lock lock(m_mutex);
      out.text(m_folder.string());
      out.number(m_entries.size());
      for (const auto& [path, entry] : m_entries) {
        const Row& row = entry.row;
        out.text(path);
        out.number(static_cast<std::uint64_t>(entry.stamp.modified));
        out.number(static_cast<std::uint64_t>(entry.stamp.changed));
        out.number(entry.stamp.size);
        out.number(entry.stamp.inode);
        out.number(entry.stamp.device);
        for (const std::string* field : {&row.notebook, &row.id, &row.title, &row.preview, &row.picture, &row.paper}) {
          out.text(*field);
        }
        out.number(row.keyPoints);
        out.number(row.keyPointsDone);
        out.number(row.editable ? 1 : 0);
        out.text(entry.foldedTitle);
        out.text(entry.foldedText);
        for (const KeyPoint& point : entry.keyPoints) {
          out.number(point.index);
          out.text(point.content);
          out.text(point.text);
          out.number(point.check ? 1 : 0);
          out.number(point.done ? 1 : 0);
          out.number(point.when ? 1 : 0);
          if (point.when) {
            out.number(static_cast<std::uint64_t>(std::chrono::sys_days(point.when->date).time_since_epoch().count()));
            out.number(point.when->time ? static_cast<std::uint64_t>(point.when->time->count()) + 1 : 0);
          }
        }
      }
    }
    CacheOut header;
    header.number(kVersion);
    header.number(checksum(out.bytes()));
    const std::string head = std::string(kMagic) + header.bytes();
    // It holds the words of the notes, so it is private.
    return andromeda::writeFileReplacing(m_cacheFile, {head, out.bytes()}, 0600, 0700);
  }

  bool Index::load() {
    const std::scoped_lock lock(m_mutex);
    m_entries.clear();
    std::ifstream stream(m_cacheFile, std::ios::binary | std::ios::ate);
    if (!stream) {
      return false;
    }
    const std::streamoff size = stream.tellg();
    constexpr std::size_t headerSize = kMagic.size() + 2 * sizeof(std::uint64_t);
    if (size < static_cast<std::streamoff>(headerSize)) {
      return false;
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    stream.seekg(0);
    if (!stream.read(bytes.data(), size) || !bytes.starts_with(kMagic)) {
      return false;
    }
    CacheIn header(std::string_view(bytes).substr(kMagic.size(), headerSize - kMagic.size()));
    const std::uint64_t version = header.number();
    const std::uint64_t sum = header.number();
    const std::string_view payload = std::string_view(bytes).substr(headerSize);
    if (version != kVersion || sum != checksum(payload)) {
      return false;
    }

    CacheIn in(payload);
    if (in.text() != m_folder.string()) {
      return false;
    }
    const std::uint64_t count = in.number();
    std::unordered_map<std::string, Entry> entries;
    for (std::uint64_t i = 0; i < count && in.ok(); ++i) {
      Entry entry;
      Row& row = entry.row;
      const std::string path = in.text();
      row.path = path;
      entry.stamp.modified = static_cast<std::int64_t>(in.number());
      entry.stamp.changed = static_cast<std::int64_t>(in.number());
      entry.stamp.size = in.number();
      entry.stamp.inode = in.number();
      entry.stamp.device = in.number();
      row.inode = entry.stamp.inode;
      row.device = entry.stamp.device;
      row.modified = std::chrono::sys_time<std::chrono::nanoseconds>(std::chrono::nanoseconds(entry.stamp.modified));
      for (std::string* field : {&row.notebook, &row.id, &row.title, &row.preview, &row.picture, &row.paper}) {
        *field = in.text();
      }
      row.keyPoints = in.number();
      row.keyPointsDone = in.number();
      row.editable = in.number() != 0;
      entry.foldedTitle = in.text();
      entry.foldedText = in.text();
      for (std::size_t n = 0; n < row.keyPoints && in.ok(); ++n) {
        KeyPoint point;
        point.path = row.path;
        point.title = row.title;
        point.index = in.number();
        point.content = in.text();
        point.text = in.text();
        point.check = in.number() != 0;
        point.done = in.number() != 0;
        if (in.number() != 0) {
          When when;
          when.date = std::chrono::sys_days(std::chrono::days(static_cast<std::int64_t>(in.number())));
          if (const std::uint64_t minutes = in.number(); minutes != 0) {
            when.time = std::chrono::minutes(minutes - 1);
          }
          point.when = when;
        }
        entry.keyPoints.push_back(std::move(point));
      }
      entries.emplace(path, std::move(entry));
    }
    if (!in.ok() || !in.done()) {
      return false;
    }
    m_entries = std::move(entries);
    return true;
  }

} // namespace desk::notes
