#include "index_db.h"

#include "extract.h"
#include "name_fold.h"
#include "skip_rules.h"

#include <emmintrin.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>
#include <utility>

namespace andromeda::index {

  namespace {
    constexpr const char* kSchema = R"sql(
      CREATE TABLE IF NOT EXISTS files (
        id INTEGER PRIMARY KEY,
        parent INTEGER NOT NULL,
        name TEXT NOT NULL,
        mtime INTEGER NOT NULL,
        size INTEGER NOT NULL,
        is_dir INTEGER NOT NULL,
        UNIQUE (parent, name)
      );
      DROP TABLE IF EXISTS names;
      -- state: 0 being read, 1 done, 2 unreadable, 3 never read (keepNameOnly), 4 to be read again as this program
      -- ended while it was read, 5 being read again
      CREATE TABLE IF NOT EXISTS extracted (id INTEGER PRIMARY KEY, mtime INTEGER NOT NULL, state INTEGER NOT NULL);
      CREATE VIRTUAL TABLE IF NOT EXISTS content USING fts5(body, content='', contentless_delete=1,
                                                            tokenize='unicode61 remove_diacritics 2', prefix='3');
      -- Files whose text is missing or older than the file. The triggers keep it in the transaction that changes them,
      -- so looking for work never reads all files.
      CREATE TABLE IF NOT EXISTS pending (id INTEGER PRIMARY KEY, mtime INTEGER NOT NULL);
      CREATE INDEX IF NOT EXISTS pending_newest ON pending(mtime);
      CREATE TRIGGER IF NOT EXISTS file_added AFTER INSERT ON files
        WHEN new.is_dir = 0 AND extractable(new.name, new.size)
        BEGIN INSERT OR REPLACE INTO pending VALUES (new.id, new.mtime); END;
      CREATE TRIGGER IF NOT EXISTS file_changed AFTER UPDATE OF mtime, size ON files WHEN new.is_dir = 0
        BEGIN
          DELETE FROM pending WHERE id = new.id;
          INSERT INTO pending SELECT new.id, new.mtime WHERE extractable(new.name, new.size)
            AND NOT EXISTS (SELECT 1 FROM extracted WHERE id = new.id AND (mtime = new.mtime OR state = 3));
        END;
      CREATE TRIGGER IF NOT EXISTS file_removed AFTER DELETE ON files
        BEGIN DELETE FROM pending WHERE id = old.id; END;
      CREATE TRIGGER IF NOT EXISTS text_read AFTER INSERT ON extracted
        BEGIN
          DELETE FROM pending WHERE id = new.id;
          INSERT INTO pending SELECT f.id, f.mtime FROM files f WHERE f.id = new.id AND f.mtime != new.mtime
            AND new.state != 3 AND f.is_dir = 0 AND extractable(f.name, f.size);
        END;
      -- One row: the documentRules() the list follows; files with an id up to `unlisted` are not compared with them yet.
      CREATE TABLE IF NOT EXISTS listing (rules INTEGER NOT NULL, unlisted INTEGER NOT NULL);
      -- A sweep lists the folders, about a tenth of the files.
      CREATE INDEX IF NOT EXISTS folders ON files(parent) WHERE is_dir != 0;
    )sql";
    // Raised when the tables or the rules for what is indexed change; an index of another version is built again.
    // Version 5: the triggers call extractable() with a size, which an older program does not have.
    constexpr int kSchemaVersion = 5;
    // Opening an index of this version completes it: it only lacks what kSchema adds.
    constexpr int kUpgradedVersion = 4;
    constexpr const char* kNewestId = "SELECT max(id) FROM files";

    std::uint32_t seconds(std::int64_t nanos) {
      return static_cast<std::uint32_t>(std::clamp<std::int64_t>(nanos / 1'000'000'000, 0, UINT32_MAX));
    }

    int schemaVersion(sqlite3* db) {
      sqlite3_stmt* stmt = nullptr;
      sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, nullptr);
      const int version = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : 0;
      sqlite3_finalize(stmt);
      return version;
    }

    void extractableFunction(sqlite3_context* context, int /*argc*/, sqlite3_value** argv) {
      const auto* name = reinterpret_cast<const char*>(sqlite3_value_text(argv[0]));
      const bool fits = sqlite3_value_int64(argv[1]) <= IndexDb::kMaxContentFile;
      sqlite3_result_int(context, fits && name != nullptr && extractable(name) ? 1 : 0);
    }

    // An FTS5 query: every word must appear, the last one as a prefix (it may be half typed).
    std::string contentMatch(std::string_view text) {
      std::vector<std::string> words;
      std::string word;
      for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || static_cast<unsigned char>(c) >= 0x80) {
          word += c;
        } else if (!word.empty()) {
          words.push_back(std::move(word));
          word.clear();
        }
      }
      if (!word.empty()) {
        words.push_back(std::move(word));
      }
      std::string match;
      for (std::size_t i = 0; i < words.size(); ++i) {
        match += (i == 0 ? "\"" : " \"") + words[i] + "\"";
        if (i + 1 == words.size()) {
          match += '*';
        }
      }
      return match;
    }

    std::string trimmed(std::string_view text) {
      while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
      }
      while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
      }
      return std::string(text);
    }

    // First match of a non-empty needle in [at, end). An SSE2 filter on its first and last byte reads about
    // 16 bytes per step; glibc memmem manages about 3 GB/s on short needles.
    const char* findIn(const char* at, const char* end, std::string_view needle) {
      const std::size_t n = needle.size();
      if (n == 1) {
        return static_cast<const char*>(std::memchr(at, needle.front(), static_cast<std::size_t>(end - at)));
      }
      const __m128i first = _mm_set1_epi8(needle.front());
      const __m128i last = _mm_set1_epi8(needle.back());
      for (; end - at >= static_cast<std::ptrdiff_t>(n + 15); at += 16) {
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(at));
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(at + n - 1));
        auto mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi8(a, first), _mm_cmpeq_epi8(b, last))));
        for (; mask != 0; mask &= mask - 1) {
          const char* candidate = at + std::countr_zero(mask);
          if (std::memcmp(candidate + 1, needle.data() + 1, n - 2) == 0) {
            return candidate;
          }
        }
      }
      return static_cast<const char*>(memmem(at, static_cast<std::size_t>(end - at), needle.data(), n));
    }

    // One bit per a-z and 0-9; every other byte shares one of 28 bits by its value.
    constexpr auto kLetterBits = [] {
      std::array<std::uint64_t, 256> bits{};
      for (unsigned c = 0; c < bits.size(); ++c) {
        bits[c] = std::uint64_t{1} << (c >= 'a' && c <= 'z' ? c - 'a' : c >= '0' && c <= '9' ? 26 + c - '0' : 36 + c % 28);
      }
      return bits;
    }();

    std::uint64_t letterBit(char ch) { return kLetterBits[static_cast<unsigned char>(ch)]; }

    // The bytes a word goes on after: letters, digits and all of UTF-8.
    constexpr auto kInWord = [] {
      std::array<bool, 256> in{};
      for (unsigned c = 0; c < in.size(); ++c) {
        in[c] = c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
      }
      return in;
    }();

    std::uint64_t letterMask(std::string_view text) {
      std::uint64_t mask = 0;
      for (const char ch : text) {
        mask |= letterBit(ch);
      }
      return mask;
    }

    // letterMask of the bytes that start a word (see wordStart).
    std::uint64_t startMask(std::string_view text) {
      std::uint64_t mask = 0;
      bool inWord = false;
      for (const char ch : text) {
        mask |= inWord ? 0 : letterBit(ch);
        inWord = kInWord[static_cast<unsigned char>(ch)];
      }
      return mask;
    }

    // First p in [at, end) where a 1-2 byte needle starts a word (p is begin or follows a byte wordStart accepts).
    // An SSE2 pass tests 16 positions per step: the needle's bytes and a separator before them.
    const char* findWordStart(const char* begin, const char* at, const char* end, std::string_view needle) {
      const std::size_t n = needle.size();
      const auto isStart = [&](const char* p) {
        if (p[0] != needle[0] || (n == 2 && (p + 1 >= end || p[1] != needle[1]))) {
          return false;
        }
        const auto c = p == begin ? 0 : static_cast<unsigned char>(p[-1]);
        return c < 0x80 && std::isalnum(c) == 0;
      };
      if (at == begin && at < end && isStart(at)) {
        return at;
      }
      at += at == begin ? 1 : 0;
      const __m128i first = _mm_set1_epi8(needle[0]);
      const __m128i second = _mm_set1_epi8(n == 2 ? needle[1] : 0);
      for (; end - at >= 17; at += 16) {
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(at));
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(at - 1));
        __m128i hit = _mm_cmpeq_epi8(a, first);
        if (n == 2) {
          hit = _mm_and_si128(hit, _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(at + 1)), second));
        }
        const __m128i ascii = _mm_cmpgt_epi8(b, _mm_set1_epi8(-1));
        const __m128i digit = _mm_and_si128(_mm_cmpgt_epi8(b, _mm_set1_epi8('0' - 1)), _mm_cmplt_epi8(b, _mm_set1_epi8('9' + 1)));
        const __m128i lower = _mm_and_si128(_mm_cmpgt_epi8(b, _mm_set1_epi8('a' - 1)), _mm_cmplt_epi8(b, _mm_set1_epi8('z' + 1)));
        const __m128i upper = _mm_and_si128(_mm_cmpgt_epi8(b, _mm_set1_epi8('A' - 1)), _mm_cmplt_epi8(b, _mm_set1_epi8('Z' + 1)));
        const __m128i sep = _mm_andnot_si128(_mm_or_si128(_mm_or_si128(digit, lower), upper), ascii);
        if (const auto mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_and_si128(hit, sep))); mask != 0) {
          return at + std::countr_zero(mask);
        }
      }
      for (; at < end; ++at) {
        if (isStart(at)) {
          return at;
        }
      }
      return nullptr;
    }

    // Name hits: exact, prefix, substring, then words spread over the name and its folders. The same groups follow for
    // files inside a repository, except that its exact names come before substrings elsewhere: a whole name was typed.
    constexpr std::size_t kExactRank = 0;
    constexpr std::size_t kPrefixRank = 1;
    constexpr std::size_t kProjectExactRank = 2;
    constexpr std::size_t kSubstringRank = 3;
    constexpr std::size_t kWordsRank = 4;
    constexpr std::size_t kProjectRanks = 4;
    // Letters-in-order hits rank from here by their span, typo hits after all of them.
    constexpr std::size_t kGappedRank = 9;
    constexpr std::size_t kTypoRank = 1'000'000;
    constexpr std::size_t kMaxWords = 8; // one bit each

    std::vector<std::string_view> wordsOf(std::string_view text) {
      std::vector<std::string_view> words;
      while (!text.empty()) {
        const std::string_view word = text.substr(0, text.find(' '));
        text.remove_prefix(std::min(text.size(), word.size() + 1));
        if (!word.empty()) {
          words.push_back(word);
        }
      }
      return words;
    }

    // Fewest edits (insert, delete, replace, swap of neighbours) that turn a prefix of [at, end) into needle (1-64
    // bytes): Myers' bit-parallel edit distance with Hyyro's swap step, one step per byte, anchored at `at`.
    using ByteBits = std::array<std::uint64_t, 256>; // bit i of [c]: needle[i] == c
    ByteBits byteBits(std::string_view needle) {
      ByteBits eq{};
      for (std::size_t i = 0; i < needle.size(); ++i) {
        eq[static_cast<unsigned char>(needle[i])] |= std::uint64_t{1} << i;
      }
      return eq;
    }

    int editsFrom(const char* at, const char* end, std::string_view needle, const ByteBits& eq) {
      const std::uint64_t high = std::uint64_t{1} << (needle.size() - 1);
      std::uint64_t vp = ~std::uint64_t{0};
      std::uint64_t vn = 0;
      std::uint64_t d0 = 0;
      std::uint64_t lastEq = 0;
      int score = static_cast<int>(needle.size());
      int best = score;
      for (const char* p = at; p < end && *p != '\0'; ++p) {
        const std::uint64_t e = eq[static_cast<unsigned char>(*p)];
        const std::uint64_t swapped = ((~d0 & e) << 1) & lastEq; // Hyyro: a swapped pair costs one edit
        d0 = (((e & vp) + vp) ^ vp) | e | vn | swapped;
        std::uint64_t hp = vn | ~(d0 | vp);
        std::uint64_t hn = vp & d0;
        score += (hp & high) != 0 ? 1 : (hn & high) != 0 ? -1 : 0;
        hp = (hp << 1) | 1; // anchored: skipping the first k bytes costs k edits
        hn <<= 1;
        vp = hn | ~(d0 | hp);
        vn = hp & d0;
        lastEq = e;
        best = std::min(best, score);
      }
      return best;
    }

    // Names are folded, so a letter or digit byte (or any UTF-8 byte) continues a word; anything else ends one.
    bool wordStart(const char* begin, const char* p) {
      const auto c = p == begin ? 0 : static_cast<unsigned char>(p[-1]);
      return c < 0x80 && std::isalnum(c) == 0;
    }

    // Span of the greedy match of needle as a subsequence of name from its first word start that holds needle's first
    // byte; 0 if none. A later start cannot match when the first one fails.
    std::size_t subsequenceSpan(const char* begin, const char* name, std::string_view needle) {
      for (const char* start = name; *start != '\0'; ++start) {
        if (*start != needle.front() || !wordStart(begin, start)) {
          continue;
        }
        std::size_t matched = 1;
        const char* p = start + 1;
        for (; *p != '\0' && matched < needle.size(); ++p) {
          matched += *p == needle[matched] ? 1 : 0;
        }
        return matched == needle.size() ? static_cast<std::size_t>(p - start) : 0;
      }
      return 0;
    }

  } // namespace

  IndexDb::IndexDb(const std::filesystem::path& file, bool bulk) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const char* pragmas = bulk ? "PRAGMA journal_mode = OFF; PRAGMA synchronous = OFF;"
                               : "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;";
    // The timeout comes first: the schema writes below race the other connections (content worker lanes).
    // No mutex: one thread uses a connection.
    constexpr int kFlags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX;
    const bool opened = sqlite3_open_v2(file.c_str(), &m_db, kFlags, nullptr) == SQLITE_OK
        && sqlite3_busy_timeout(m_db, 5000) == SQLITE_OK
        && sqlite3_create_function(m_db, "extractable", 2, SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS, nullptr,
                                   extractableFunction, nullptr, nullptr) == SQLITE_OK;
    // An index from before the umask in main.cpp is closed to others too; a new log takes the mode of its database.
    for (const char* suffix : {"", "-wal", "-shm"}) {
      ::chmod((file.string() + suffix).c_str(), S_IRUSR | S_IWUSR);
    }
    const int version = opened ? schemaVersion(m_db) : 0;
    // A version that must be built again keeps its number, so indexIsCurrent() still sees it.
    const bool stamped = version == 0 || version == kUpgradedVersion;
    const std::string stamp = stamped ? std::format("PRAGMA user_version = {}", kSchemaVersion) : std::string();
    m_changes.fill(static_cast<std::uint64_t>(std::chrono::system_clock::now().time_since_epoch().count()));
    if (!opened || !write(pragmas) || !write(kSchema) || !write(stamp.c_str())) {
      std::fprintf(stderr, "andromeda-index: %s: %s\n", file.c_str(), m_db != nullptr ? sqlite3_errmsg(m_db) : "open failed");
      sqlite3_close(m_db);
      m_db = nullptr;
      return;
    }
    if (number("SELECT rules FROM listing") != documentRules()) {
      run(std::format("BEGIN IMMEDIATE; DELETE FROM listing; "
                      "INSERT INTO listing SELECT {}, ifnull(max(id), 0) FROM files; COMMIT;",
                      documentRules()));
    }
    sqlite3_prepare_v3(
        m_db, "INSERT INTO files(id, parent, name, mtime, size, is_dir) VALUES (?1, ?2, ?3, ?4, ?5, ?6)", -1,
        SQLITE_PREPARE_PERSISTENT, &m_insert, nullptr
    );
    sqlite3_prepare_v3(m_db, "SELECT name, mtime, size, is_dir FROM files WHERE id = ?1", -1, SQLITE_PREPARE_PERSISTENT, &m_row, nullptr);
    sqlite3_prepare_v3(m_db, "SELECT parent, name FROM files WHERE id = ?1", -1, SQLITE_PREPARE_PERSISTENT, &m_parentOf, nullptr);
    sqlite3_prepare_v3(m_db, "SELECT id FROM files WHERE parent = ?1 AND name = ?2", -1, SQLITE_PREPARE_PERSISTENT, &m_child, nullptr);
    sqlite3_prepare_v3(m_db, "SELECT id, name, mtime, size FROM files WHERE parent = ?1 AND name > ?2 AND is_dir = 0 ORDER BY name LIMIT ?3",
                       -1, SQLITE_PREPARE_PERSISTENT, &m_files, nullptr);
  }

  IndexDb::~IndexDb() {
    sqlite3_finalize(m_insert);
    sqlite3_finalize(m_row);
    sqlite3_finalize(m_parentOf);
    sqlite3_finalize(m_child);
    sqlite3_finalize(m_files);
    sqlite3_close(m_db);
  }

  bool IndexDb::run(const std::string& sql) {
    if (write(sql.c_str())) {
      return true;
    }
    if (sqlite3_get_autocommit(m_db) == 0) {
      sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    return false;
  }

  std::int64_t IndexDb::number(const char* sql) const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
    const std::int64_t value = step(stmt) == SQLITE_ROW ? sqlite3_column_int64(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    return value;
  }

  int IndexDb::checked(int result) const {
    const int kind = result & 0xff;
    // A row that is there already is left as it is.
    if (kind == SQLITE_OK || kind == SQLITE_ROW || kind == SQLITE_DONE || kind == SQLITE_CONSTRAINT) {
      return result;
    }
    if (!m_damaged) { // then nearly every call fails
      std::fprintf(stderr, "andromeda-index: %s\n", sqlite3_errmsg(m_db));
    }
    m_damaged = m_damaged || kind == SQLITE_CORRUPT || kind == SQLITE_NOTADB;
    m_lost = true;
    m_failed = m_writing;
    return result;
  }

  int IndexDb::step(sqlite3_stmt* stmt) const { return checked(stmt != nullptr ? sqlite3_step(stmt) : sqlite3_errcode(m_db)); }

  void IndexDb::write(sqlite3_stmt* stmt) {
    if (!m_failed) {
      step(stmt);
    }
  }

  bool IndexDb::write(const char* sql) {
    return !m_failed && checked(sqlite3_exec(m_db, sql, nullptr, nullptr, nullptr)) == SQLITE_OK;
  }

  // IMMEDIATE: a transaction that reads first and writes later fails at once when the content worker wrote in between.
  void IndexDb::begin() {
    m_writing = true;
    write("BEGIN IMMEDIATE");
  }

  bool IndexDb::commit() {
    write("COMMIT");
    m_writing = false;
    if (!std::exchange(m_failed, false)) {
      return true;
    }
    if (sqlite3_get_autocommit(m_db) == 0) {
      sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    // The names in memory are ahead of the rows: the next query reads them again, and so does an app that keeps them.
    m_loaded = false;
    std::ranges::for_each(m_changes, [](std::uint64_t& number) { ++number; });
    return false;
  }

  void IndexDb::insert(std::int64_t id, std::int64_t parent, std::string_view name, std::int64_t mtime, std::int64_t size,
                       EntryType type) {
    sqlite3_bind_int64(m_insert, 1, id);
    sqlite3_bind_int64(m_insert, 2, parent);
    sqlite3_bind_text(m_insert, 3, name.data(), static_cast<int>(name.size()), SQLITE_STATIC);
    sqlite3_bind_int64(m_insert, 4, mtime);
    sqlite3_bind_int64(m_insert, 5, size);
    sqlite3_bind_int(m_insert, 6, static_cast<int>(type));
    write(m_insert);
    sqlite3_reset(m_insert);
  }

  bool IndexDb::finishBulk() {
    write("PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;");
    return !m_lost;
  }

  std::string IndexDb::pathOf(std::int64_t id) const {
    std::vector<std::string> parts;
    while (id != 0) {
      sqlite3_bind_int64(m_parentOf, 1, id);
      if (step(m_parentOf) != SQLITE_ROW) {
        sqlite3_reset(m_parentOf);
        return {};
      }
      id = sqlite3_column_int64(m_parentOf, 0);
      parts.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(m_parentOf, 1)));
      sqlite3_reset(m_parentOf);
    }
    std::string path;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
      path += path.empty() || path.ends_with('/') ? *it : "/" + *it;
    }
    return path;
  }

  std::optional<std::int64_t> IndexDb::idOf(std::string_view path) const {
    // Roots carry their absolute path as name; the longest root that prefixes path wins.
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT id, name FROM files WHERE parent = 0", -1, &stmt, nullptr);
    std::optional<std::int64_t> id;
    std::size_t rootLength = 0;
    while (step(stmt) == SQLITE_ROW) {
      const std::string_view name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
      const bool prefix = path == name || (path.starts_with(name) && (name.ends_with('/') || path[name.size()] == '/'));
      if (prefix && name.size() >= rootLength) {
        id = sqlite3_column_int64(stmt, 0);
        rootLength = name.size();
      }
    }
    sqlite3_finalize(stmt);
    if (!id) {
      return std::nullopt;
    }
    std::string_view rest = path.substr(rootLength);
    while (!rest.empty()) {
      rest.remove_prefix(rest.front() == '/' ? 1 : 0);
      const std::string_view part = rest.substr(0, rest.find('/'));
      rest.remove_prefix(part.size());
      if (part.empty()) {
        continue;
      }
      sqlite3_bind_int64(m_child, 1, *id);
      sqlite3_bind_text(m_child, 2, part.data(), static_cast<int>(part.size()), SQLITE_STATIC);
      const bool found = step(m_child) == SQLITE_ROW;
      id = found ? std::optional(sqlite3_column_int64(m_child, 0)) : std::nullopt;
      sqlite3_reset(m_child);
      if (!found) {
        return std::nullopt;
      }
    }
    return id;
  }

  std::int64_t IndexDb::add(std::int64_t parent, std::string_view name, std::int64_t mtime, std::int64_t size, EntryType type) {
    m_lastId = std::max(m_lastId, number(kNewestId));
    const std::int64_t id = ++m_lastId;
    insert(id, parent, name, mtime, size, type);
    if (m_loaded) {
      appendName(id, parent, name, mtime, type);
      changed(m_entries.size() - 1);
    } else if (!m_failed) {
      changed(fileKind(name, type), foldName(name), parent == 0);
    }
    return id;
  }

  void IndexDb::update(std::int64_t id, std::int64_t mtime, std::int64_t size) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "UPDATE files SET mtime = ?2, size = ?3 WHERE id = ?1 AND (mtime != ?2 OR size != ?3)", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_bind_int64(stmt, 2, mtime);
    sqlite3_bind_int64(stmt, 3, size);
    write(stmt);
    sqlite3_finalize(stmt);
    if (NameEntry* entry = entryOf(id)) {
      entry->mtime = seconds(mtime);
      ++m_changes.at(static_cast<std::size_t>(entry->kind));
    } else if (!m_loaded && !m_failed && sqlite3_changes(m_db) > 0) {
      sqlite3_bind_int64(m_row, 1, id);
      if (step(m_row) == SQLITE_ROW) {
        if (const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(m_row, 0)); name != nullptr) {
          const std::string_view text{name, static_cast<std::size_t>(sqlite3_column_bytes(m_row, 0))};
          ++m_changes.at(static_cast<std::size_t>(fileKind(text, entryTypeOf(sqlite3_column_int(m_row, 3)))));
        }
      }
      sqlite3_reset(m_row);
    }
  }

  void IndexDb::setType(std::int64_t id, EntryType type) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "UPDATE files SET is_dir = ?2 WHERE id = ?1 AND is_dir != ?2", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_bind_int(stmt, 2, static_cast<int>(type));
    write(stmt);
    sqlite3_finalize(stmt);
    if (NameEntry* entry = entryOf(id)) {
      const FileKind kind = fileKind({}, type);
      if (entry->kind == kind) {
        return;
      }
      entry->kind = kind;
      std::ranges::for_each(m_changes, [](std::uint64_t& number) { ++number; }); // what is below it is a project's now
      for (std::size_t i = static_cast<std::size_t>(entry - m_entries.data()) + 1; i < m_entries.size(); ++i) {
        m_entries[i].project = belowRepo(i);
      }
    } else if (!m_loaded && !m_failed && sqlite3_changes(m_db) > 0) {
      std::ranges::for_each(m_changes, [](std::uint64_t& number) { ++number; });
    }
  }

  bool indexIsCurrent(const std::filesystem::path& file, const std::filesystem::path& home) {
    sqlite3* db = nullptr;
    std::string first;
    int version = 0;
    if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK) {
      sqlite3_busy_timeout(db, 5000);
      version = schemaVersion(db);
      sqlite3_stmt* stmt = nullptr;
      sqlite3_prepare_v2(db, "SELECT name FROM files WHERE parent = 0 ORDER BY id LIMIT 1", -1, &stmt, nullptr);
      if (sqlite3_step(stmt) == SQLITE_ROW) {
        first = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
      }
      sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return (version == kSchemaVersion || version == kUpgradedVersion) && first == home.string();
  }

  bool IndexDb::setRoots(const std::vector<std::filesystem::path>& roots) {
    begin();
    std::vector<std::string> held;
    for (const Child& root : children(0)) {
      if (std::ranges::contains(roots, std::filesystem::path(root.name))) {
        held.push_back(root.name);
      } else {
        removeTree(root.id);
      }
    }
    for (const std::filesystem::path& root : roots) {
      if (!std::ranges::contains(held, root.string())) {
        add(0, root.string(), 0, 0, EntryType::Folder);
      }
    }
    return commit();
  }

  bool IndexDb::hasChildren(std::int64_t id) const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT 1 FROM files WHERE parent = ?1 LIMIT 1", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    const bool found = step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
  }

  std::vector<FileRow> IndexDb::newestFiles(std::string_view folder, int limit) const {
    std::vector<FileRow> rows;
    if (folder.empty() || folder.front() != '/' || limit <= 0) return rows;
    const auto parent = idOf(folder);
    if (!parent) return rows;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT name, mtime, size FROM files WHERE parent = ?1 AND is_dir = 0 "
                                "AND name NOT GLOB '.*' ORDER BY mtime DESC, name LIMIT ?2", -1, &stmt, nullptr) != SQLITE_OK)
      return rows;
    sqlite3_bind_int64(stmt, 1, *parent);
    sqlite3_bind_int(stmt, 2, limit);
    while (step(stmt) == SQLITE_ROW) {
      const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
      rows.push_back({.path = (std::filesystem::path(folder) / name).string(), .name = name,
                      .mtime = sqlite3_column_int64(stmt, 1), .size = sqlite3_column_int64(stmt, 2)});
    }
    sqlite3_finalize(stmt);
    return rows;
  }

  std::vector<Child> IndexDb::children(std::int64_t parent) const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT id, name, mtime, size, is_dir FROM files WHERE parent = ?1", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, parent);
    std::vector<Child> out;
    while (step(stmt) == SQLITE_ROW) {
      out.push_back({
          .id = sqlite3_column_int64(stmt, 0),
          .name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
          .mtime = sqlite3_column_int64(stmt, 2),
          .size = sqlite3_column_int64(stmt, 3),
          .isDir = sqlite3_column_int(stmt, 4) != 0,
      });
    }
    sqlite3_finalize(stmt);
    return out;
  }

  std::vector<Child> IndexDb::files(std::int64_t folder, std::string_view after, int limit) const {
    sqlite3_bind_int64(m_files, 1, folder);
    sqlite3_bind_text(m_files, 2, after.data(), static_cast<int>(after.size()), SQLITE_STATIC);
    sqlite3_bind_int(m_files, 3, limit);
    std::vector<Child> out;
    while (step(m_files) == SQLITE_ROW) {
      out.push_back({
          .id = sqlite3_column_int64(m_files, 0),
          .name = reinterpret_cast<const char*>(sqlite3_column_text(m_files, 1)),
          .mtime = sqlite3_column_int64(m_files, 2),
          .size = sqlite3_column_int64(m_files, 3),
          .isDir = false,
      });
    }
    sqlite3_reset(m_files);
    return out;
  }

  std::optional<Child> IndexDb::entry(std::int64_t id) const {
    sqlite3_bind_int64(m_row, 1, id);
    std::optional<Child> out;
    if (step(m_row) == SQLITE_ROW) {
      out = {.id = id,
             .name = reinterpret_cast<const char*>(sqlite3_column_text(m_row, 0)),
             .mtime = sqlite3_column_int64(m_row, 1),
             .size = sqlite3_column_int64(m_row, 2),
             .isDir = sqlite3_column_int(m_row, 3) != 0};
    }
    sqlite3_reset(m_row);
    return out;
  }

  std::vector<Folder> IndexDb::folders() const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(
        m_db,
        "WITH RECURSIVE t(id, path, mtime) AS (SELECT id, name, mtime FROM files WHERE parent = 0 "
        "UNION ALL SELECT f.id, t.path || '/' || f.name, f.mtime FROM files f JOIN t ON f.parent = t.id WHERE f.is_dir != 0) "
        "SELECT id, path, mtime FROM t",
        -1, &stmt, nullptr
    );
    std::vector<Folder> out;
    while (step(stmt) == SQLITE_ROW) {
      out.push_back({
          .id = sqlite3_column_int64(stmt, 0),
          .path = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
          .mtime = sqlite3_column_int64(stmt, 2),
      });
    }
    sqlite3_finalize(stmt);
    return out;
  }

  void IndexDb::removeTree(std::string_view path) {
    if (const auto id = idOf(path)) {
      removeTree(*id);
    }
  }

  void IndexDb::removeTree(std::int64_t id) {
    if (m_failed) {
      return;
    }
    m_lastId = std::max(m_lastId, number(kNewestId));
    // External-content FTS5 needs the old value to delete a row from the index.
    write("CREATE TEMP TABLE IF NOT EXISTS doomed(id INTEGER PRIMARY KEY); DELETE FROM doomed;");
    if (m_failed) {
      return;
    }
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(
        m_db,
        "INSERT INTO doomed WITH RECURSIVE sub(id) AS (SELECT ?1 UNION ALL SELECT f.id FROM files f JOIN sub ON f.parent = sub.id) "
        "SELECT id FROM sub",
        -1, &stmt, nullptr
    );
    sqlite3_bind_int64(stmt, 1, id);
    write(stmt);
    sqlite3_finalize(stmt);
    if (!m_failed) {
      if (m_loaded) {
        sqlite3_prepare_v2(m_db, "SELECT id FROM doomed", -1, &stmt, nullptr);
        while (step(stmt) == SQLITE_ROW) {
          if (NameEntry* entry = entryOf(sqlite3_column_int64(stmt, 0)); entry != nullptr && !entry->removed) {
            changed(static_cast<std::size_t>(entry - m_entries.data()));
            entry->removed = true;
            ++m_removed;
          }
        }
        sqlite3_finalize(stmt);
      } else {
        sqlite3_prepare_v2(m_db, "SELECT f.name, f.is_dir, f.parent FROM doomed d JOIN files f ON f.id = d.id", -1, &stmt, nullptr);
        while (step(stmt) == SQLITE_ROW) {
          if (const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)); name != nullptr) {
            const std::string_view text{name, static_cast<std::size_t>(sqlite3_column_bytes(stmt, 0))};
            changed(fileKind(text, entryTypeOf(sqlite3_column_int(stmt, 1))), foldName(text), sqlite3_column_int64(stmt, 2) == 0);
          }
        }
        sqlite3_finalize(stmt);
      }
    }
    write("DELETE FROM content WHERE rowid IN (SELECT id FROM doomed);"
          "DELETE FROM extracted WHERE id IN (SELECT id FROM doomed);"
          "DELETE FROM files WHERE id IN (SELECT id FROM doomed);");
    // Removed names stay in m_folded as dead space until it is half dead.
    if (!m_failed && m_removed * 2 > m_entries.size()) {
      m_loaded = false;
      loadNames();
    }
  }

  std::size_t IndexDb::fetchNames() const {
    // SQLite's own descriptor: closing another one of the file would drop the locks of every connection in this process.
    const char* file = sqlite3_db_filename(m_db, "main");
    if (file == nullptr || *file == '\0') {
      return 0;
    }
    int fd = -1;
    std::error_code ec;
    for (const auto& open : std::filesystem::directory_iterator("/proc/self/fd", ec)) {
      if (std::filesystem::read_symlink(open.path(), ec) == file) {
        fd = std::atoi(open.path().filename().c_str());
        break;
      }
    }
    const auto pageSize = static_cast<std::size_t>(number("PRAGMA page_size"));
    const auto pageCount = static_cast<std::size_t>(number("PRAGMA page_count"));
    if (fd < 0 || pageSize == 0) {
      return 0;
    }
    std::vector<unsigned char> page(pageSize);
    // The table is a B-tree: a page of kind 5 lists the pages below it, one of kind 13 holds rows (SQLite file format,
    // section 1.6). A page that changed since only costs a wrong guess.
    constexpr unsigned char kInner = 5;
    const auto read = [&](std::uint32_t number) {
      return number > 0 && pread(fd, page.data(), pageSize, static_cast<off_t>((number - 1) * pageSize)) == static_cast<ssize_t>(pageSize)
          && page[0] == kInner;
    };
    const auto at = [&](std::size_t offset, int bytes) {
      std::uint32_t value = 0;
      for (int i = 0; i < bytes; ++i) {
        value = value << 8 | page[(offset + static_cast<std::size_t>(i)) % pageSize];
      }
      return value;
    };
    std::vector<std::uint32_t> pages{static_cast<std::uint32_t>(number("SELECT rootpage FROM sqlite_schema WHERE name = 'files'"))};
    constexpr int kDeepest = 20; // SQLite's own limit; a damaged page may name itself
    for (int depth = 0; depth < kDeepest && !pages.empty() && read(pages.front()); ++depth) {
      std::vector<std::uint32_t> below;
      const auto push = [&](std::uint32_t p) {
        if (p > 0 && p <= pageCount) {
          below.push_back(p);
        }
      };
      for (const std::uint32_t inner : pages) {
        if (below.size() > pageCount) {
          return 0;
        }
        if (!read(inner)) {
          continue;
        }
        const std::uint32_t cells = at(3, 2);
        for (std::uint32_t cell = 0; cell < cells; ++cell) {
          push(at(at(12 + 2 * cell, 2), 4));
        }
        push(at(8, 4)); // the last one stands in the header
      }
      pages = std::move(below);
    }
    if (pages.empty() || pages.front() == 0 || pages.front() > pageCount) {
      return 0;
    }
    // Runs with a page of something else between them are one read.
    std::ranges::sort(pages);
    for (std::size_t first = 0, i = 1; i <= pages.size(); ++i) {
      if (i == pages.size() || pages[i] > pages[i - 1] + 2) {
        posix_fadvise(fd, static_cast<off_t>((pages[first] - 1) * pageSize),
                      static_cast<off_t>((pages[i - 1] - pages[first] + 1) * pageSize), POSIX_FADV_WILLNEED);
        first = i;
      }
    }
    return pages.size();
  }

  void IndexDb::loadNames() const {
    if (m_loaded || m_db == nullptr) {
      return;
    }
    m_folded.clear();
    m_entries.clear();
    m_offsets.clear();
    m_masks.clear();
    m_removed = 0;
    m_programsKnown = false;
    const std::size_t pages = fetchNames();
    sqlite3_stmt* stmt = nullptr;
    // Sizes up front: growth by doubling would leave up to twice the memory in the heap. Counting the names reads as
    // much of the file as the names themselves, so room is made for many long ones: the part no name fills takes no
    // memory.
    constexpr std::size_t kRoomPerName = 48;
    constexpr std::size_t kMostPerPage = 170; // rows of 24 bytes; with more of them the lists grow
    const auto names = std::min(static_cast<std::size_t>(number(kNewestId)), pages * kMostPerPage) + 64;
    m_entries.reserve(names);
    m_offsets.reserve(names);
    m_masks.reserve(names);
    m_folded.reserve(names * kRoomPerName);
    sqlite3_prepare_v2(m_db, "SELECT id, name, mtime, is_dir, parent FROM files ORDER BY id", -1, &stmt, nullptr);
    while (step(stmt) == SQLITE_ROW) {
      const auto* name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
      appendName(sqlite3_column_int64(stmt, 0), sqlite3_column_int64(stmt, 4),
                 {name, static_cast<std::size_t>(sqlite3_column_bytes(stmt, 1))}, sqlite3_column_int64(stmt, 2),
                 entryTypeOf(sqlite3_column_int(stmt, 3)));
    }
    sqlite3_finalize(stmt);
    m_loaded = true;
  }

  bool IndexDb::belowRepo(std::size_t position) const {
    const std::uint32_t parent = m_entries[position].parent;
    return parent != position && (m_entries[parent].project || m_entries[parent].kind == FileKind::Repo);
  }

  void IndexDb::appendName(std::int64_t id, std::int64_t parent, std::string_view name, std::int64_t mtime,
                           EntryType type) const {
    const std::size_t offset = m_folded.size();
    appendFolded(m_folded, name);
    const std::string_view folded = std::string_view(m_folded).substr(offset);
    const std::size_t position = m_entries.size();
    std::size_t above = position;
    if (parent != 0 && !m_entries.empty()) {
      // Entries of one folder mostly follow each other.
      const std::uint32_t last = m_entries.back().parent;
      const auto it = m_entries[last].id == parent
          ? m_entries.begin() + last
          : std::ranges::lower_bound(m_entries, static_cast<std::uint32_t>(parent), {}, &NameEntry::id);
      if (it != m_entries.end() && it->id == parent) {
        above = static_cast<std::size_t>(it - m_entries.begin());
      }
    }
    m_entries.push_back({.id = static_cast<std::uint32_t>(id), .mtime = seconds(mtime),
                         .parent = static_cast<std::uint32_t>(above), .kind = fileKind(name, type), .removed = false,
                         .project = false, .elsewhere = above == position ? position != 0 : m_entries[above].elsewhere});
    m_entries.back().project = belowRepo(position);
    m_offsets.push_back(static_cast<std::uint32_t>(offset));
    m_masks.push_back({.letters = letterMask(folded), .starts = startMask(folded)});
    m_folded += '\0';
  }

  void IndexDb::changed(FileKind kind, std::string_view folded, bool isRoot) {
    ++m_changes.at(static_cast<std::size_t>(kind));
    const bool program = kind == FileKind::Folder || kind == FileKind::Repo ? programFolder(folded) : programFile(folded);
    m_programsKnown = m_programsKnown && !program;
    if (program || isRoot) { // a drive that came or went
      std::ranges::for_each(m_changes, [](std::uint64_t& number) { ++number; });
    }
  }

  void IndexDb::changed(std::size_t position) {
    changed(m_entries[position].kind, m_folded.c_str() + m_offsets[position], m_entries[position].parent == position);
  }

  void IndexDb::setOwnFolders(std::vector<std::string> folders) {
    m_ownFolders = std::move(folders);
    m_programsKnown = false;
  }

  void IndexDb::findProgramFolders() const {
    m_programs.assign(m_entries.size(), false);
    const char* names = m_folded.c_str();
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
      const NameEntry& entry = m_entries[i];
      if (entry.removed || entry.parent == i) {
        continue;
      }
      if (entry.kind == FileKind::Folder || entry.kind == FileKind::Repo) {
        m_programs[i] = m_programs[i] || programFolder(names + m_offsets[i]);
      } else if (!m_programs[entry.parent] && programFile(names + m_offsets[i])) {
        m_programs[entry.parent] = true;
      }
    }
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
      if (m_entries[i].parent == i) {
        m_programs[i] = false; // a drive or the home folder
      }
    }
    for (const std::string& folder : m_ownFolders) {
      if (const auto id = idOf(folder)) {
        if (const NameEntry* entry = entryOf(*id)) {
          m_programs[static_cast<std::size_t>(entry - m_entries.data())] = false;
        }
      }
    }
    m_programsKnown = true;
  }

  bool IndexDb::belowProgram(std::size_t position) const {
    while (m_entries[position].parent != position) {
      position = m_entries[position].parent;
      if (position < m_programs.size() && m_programs[position]) {
        return true;
      }
    }
    return false;
  }

  FilePage IndexDb::filesOf(FileKind kind, std::int64_t after, std::size_t maxBytes) const {
    FilePage page;
    if (m_db == nullptr) {
      return page;
    }
    loadNames();
    if (!m_programsKnown) {
      findProgramFolders();
    }
    std::size_t bytes = 0;
    const auto from = std::ranges::upper_bound(m_entries, after, {}, [](const NameEntry& entry) { return std::int64_t{entry.id}; });
    for (auto i = static_cast<std::size_t>(from - m_entries.begin()); i < m_entries.size(); ++i) {
      const NameEntry& entry = m_entries[i];
      if (entry.kind != kind || entry.removed || entry.project || belowProgram(i)) {
        continue;
      }
      sqlite3_bind_int64(m_row, 1, entry.id);
      if (step(m_row) == SQLITE_ROW && sqlite3_column_int64(m_row, 2) > 0) {
        page.rows.push_back({
            .path = pathOf(entry.id),
            .name = reinterpret_cast<const char*>(sqlite3_column_text(m_row, 0)),
            .mtime = sqlite3_column_int64(m_row, 1),
            .size = sqlite3_column_int64(m_row, 2),
        });
        bytes += page.rows.back().path.size();
      }
      sqlite3_reset(m_row);
      if (bytes >= maxBytes) {
        page.next = entry.id;
        break;
      }
    }
    return page;
  }

  IndexDb::NameEntry* IndexDb::entryOf(std::int64_t id) const {
    if (!m_loaded) {
      return nullptr;
    }
    const auto it = std::ranges::lower_bound(m_entries, static_cast<std::uint32_t>(id), {}, &NameEntry::id);
    return it != m_entries.end() && it->id == id ? &*it : nullptr;
  }

  std::vector<FileRow> IndexDb::queryNames(std::string_view text, int limit, FileKind kind,
                                           std::optional<std::int64_t> under) const {
    const std::string needle = foldName(trimmed(text));
    const bool anyKind = kind == FileKind::Any;
    if ((anyKind && needle.empty()) || m_db == nullptr) {
      return {};
    }
    loadNames();
    std::vector<bool> below; // with `under`: the entries inside that folder
    if (under) {
      const NameEntry* folder = entryOf(*under);
      if (folder == nullptr) {
        return {};
      }
      const auto top = static_cast<std::size_t>(folder - m_entries.data());
      below.resize(m_entries.size());
      for (std::size_t i = top + 1; i < m_entries.size(); ++i) {
        const std::uint32_t parent = m_entries[i].parent;
        below[i] = parent != i && (parent == top || below[parent]);
      }
    }
    const auto wanted = [&](std::size_t i) {
      return !m_entries[i].removed && kindMatches(m_entries[i].kind, kind) && (!under || below[i]);
    };
    struct Hit {
      std::size_t rank;
      std::uint32_t mtime;
      std::int64_t id;
    };
    // Only the best `limit` hits are kept, in a heap whose top is the worst kept: a 1-letter query at 1M names has
    // ~500k hits.
    const auto keep = static_cast<std::size_t>(std::max(limit, 0));
    const auto better = [](const Hit& a, const Hit& b) { return a.rank != b.rank ? a.rank < b.rank : a.mtime > b.mtime; };
    std::vector<Hit> hits;
    hits.reserve(keep);
    const auto offer = [&](const Hit& hit) {
      if (hits.size() < keep) {
        hits.push_back(hit);
        std::ranges::push_heap(hits, better);
      } else if (keep != 0 && better(hit, hits.front())) {
        std::ranges::pop_heap(hits, better);
        hits.back() = hit;
        std::ranges::push_heap(hits, better);
      }
    };
    const auto offerAt = [&](std::size_t i, std::size_t rank) {
      const NameEntry& e = m_entries[i];
      const std::size_t group = !e.project ? rank : rank == kExactRank ? kProjectExactRank : rank + kProjectRanks;
      offer({.rank = 2 * group + (e.elsewhere ? 1 : 0), .mtime = e.mtime, .id = e.id});
    };
    if (needle.empty()) { // the newest entries, wherever they are
      for (std::size_t i = 0; i < m_entries.size(); ++i) {
        if (wanted(i)) {
          offer({.rank = m_entries[i].project ? 1U : 0U, .mtime = m_entries[i].mtime, .id = m_entries[i].id});
        }
      }
    }
    const char* const begin = m_folded.data();
    const char* const end = begin + m_folded.size();
    // Calls hit(position, first match) once for each name that holds `part`. A part of 1-2 letters matches only at
    // word starts: inside words it would match nearly every name.
    const auto eachName = [&](std::string_view part, const auto& hit) {
      auto entry = m_offsets.begin();
      for (const char* at = begin; at < end;) {
        const char* found = part.size() < 3 ? findWordStart(begin, at, end, part) : findIn(at, end, part);
        if (found == nullptr) {
          break;
        }
        const auto offset = static_cast<std::uint32_t>(found - begin);
        // Hits come in offset order and `entry` only moves forward: a near hit is a few steps away, a far one is
        // found by binary search (a walk over sparse hits would read every entry).
        for (int step = 0; step < 8 && entry + 1 != m_offsets.end() && *(entry + 1) <= offset; ++step) {
          ++entry;
        }
        if (entry + 1 != m_offsets.end() && *(entry + 1) <= offset) {
          entry = std::upper_bound(entry, m_offsets.end(), offset) - 1;
        }
        const auto next = entry + 1;
        at = next != m_offsets.end() ? begin + *next : end;
        hit(static_cast<std::size_t>(entry - m_offsets.begin()), found);
      }
    };
    if (!needle.empty()) {
      eachName(needle, [&](std::size_t i, const char* found) {
        if (wanted(i)) {
          offerAt(i, found != begin + m_offsets[i] ? kSubstringRank : (found[needle.size()] == '\0' ? kExactRank : kPrefixRank));
        }
      });
    }
    if (const std::vector<std::string_view> words = wordsOf(needle); words.size() > 1 && words.size() <= kMaxWords) {
      std::vector<std::uint8_t> held(m_entries.size()); // bit w: word w is in the name; after its turn, or above it
      for (std::size_t w = 0; w < words.size(); ++w) {
        eachName(words[w], [&](std::size_t i, const char*) { held[i] |= static_cast<std::uint8_t>(1U << w); });
      }
      const auto all = static_cast<std::uint8_t>((1U << words.size()) - 1);
      for (std::size_t i = 0; i < held.size(); ++i) {
        const std::uint32_t parent = m_entries[i].parent;
        if (parent == i) {
          held[i] = 0; // a root's name is a whole path, which every entry below it would match
          continue;
        }
        const bool own = held[i] != 0;
        held[i] |= held[parent];
        const char* name = begin + m_offsets[i];
        if (own && held[i] == all && wanted(i) && std::string_view(name).find(needle) == std::string_view::npos) {
          offerAt(i, kWordsRank);
        }
      }
    }
    const std::uint64_t letters = letterMask(needle);
    // No hit at all: names with a word that starts with the needle's first byte and from there holds the needle's
    // letters in order ("dwnhelp" -> "download-helper") with at most as many letters between them as the needle has,
    // or begins within 1 edit of it (2 from 9 bytes; a swapped pair is one edit). The masks skip a name with no such
    // word start, or missing more needle letters than the edits allow, without reading it.
    if (needle.size() >= 3 && hits.empty()) {
      const bool typos = needle.size() >= 4 && needle.size() <= 64;
      const int most = !typos ? 0 : needle.size() >= 9 ? 2 : 1;
      const std::size_t window = needle.size() + static_cast<std::size_t>(most);
      const ByteBits eq = byteBits(typos ? needle : std::string_view());
      const std::uint64_t first = letterBit(needle.front());
      for (std::size_t i = 0; i < m_masks.size(); ++i) {
        if ((m_masks[i].starts & first) == 0) {
          continue;
        }
        // At most `most` (0-2) needle letters missing, counted by clearing low bits: popcount is a libcall here.
        std::uint64_t absent = letters & ~m_masks[i].letters;
        for (int k = 0; k < most && absent != 0; ++k) {
          absent &= absent - 1;
        }
        if (absent != 0 || !wanted(i)) {
          continue;
        }
        const bool missing = (letters & ~m_masks[i].letters) != 0;
        const char* name = begin + m_offsets[i];
        const char* nameEnd = i + 1 < m_offsets.size() ? begin + m_offsets[i + 1] - 1 : end - 1;
        std::size_t rank = SIZE_MAX;
        if (!missing) {
          if (const std::size_t span = subsequenceSpan(begin, name, needle); span != 0 && span <= 2 * needle.size()) {
            rank = kGappedRank + span - needle.size();
          }
        }
        for (const char* p = name; typos && rank >= kTypoRank && p < nameEnd; ++p) {
          if (*p == needle.front() && wordStart(begin, p)) {
            if (const int edits = editsFrom(p, std::min(nameEnd, p + window), needle, eq); edits <= most) {
              rank = std::min(rank, kTypoRank + static_cast<std::size_t>(edits));
            }
          }
        }
        if (rank != SIZE_MAX) {
          offerAt(i, rank);
        }
      }
    }
    std::ranges::sort_heap(hits, better);
    std::vector<FileRow> rows;
    for (std::size_t i = 0; i < hits.size(); ++i) {
      sqlite3_bind_int64(m_row, 1, hits[i].id);
      if (step(m_row) == SQLITE_ROW) {
        rows.push_back({
            .path = pathOf(hits[i].id),
            .name = reinterpret_cast<const char*>(sqlite3_column_text(m_row, 0)),
            .mtime = sqlite3_column_int64(m_row, 1),
            .size = sqlite3_column_int64(m_row, 2),
            .type = entryTypeOf(sqlite3_column_int(m_row, 3)),
        });
      }
      sqlite3_reset(m_row);
    }
    return rows;
  }

  bool IndexDb::completeContentTasks(int ids) {
    constexpr const char* kLeft = "SELECT unlisted FROM listing";
    return number(kLeft) > 0
        && run(std::format("BEGIN IMMEDIATE; "
                           "INSERT INTO pending SELECT f.id, f.mtime FROM files f "
                           "WHERE f.id <= (SELECT unlisted FROM listing) AND f.id > (SELECT unlisted FROM listing) - {0} "
                           "AND f.is_dir = 0 AND extractable(f.name, f.size) "
                           "AND NOT EXISTS (SELECT 1 FROM extracted e WHERE e.id = f.id AND (e.mtime = f.mtime OR e.state = 3)) "
                           "AND NOT EXISTS (SELECT 1 FROM pending p WHERE p.id = f.id); "
                           "UPDATE listing SET unlisted = max(unlisted - {0}, 0); COMMIT;",
                           ids))
        && number(kLeft) > 0;
  }

  std::vector<ContentTask> IndexDb::contentTasks(std::int64_t limit, std::int64_t minMtime, const ContentTask* after) const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db,
                       "SELECT id, mtime FROM pending WHERE mtime >= ?2 AND mtime <= ?3 AND (mtime < ?3 OR id < ?4) "
                       "ORDER BY mtime DESC, id DESC LIMIT ?1",
                       -1, &stmt, nullptr);
    constexpr std::int64_t kNewest = std::numeric_limits<std::int64_t>::max();
    sqlite3_bind_int64(stmt, 1, limit);
    sqlite3_bind_int64(stmt, 2, minMtime);
    sqlite3_bind_int64(stmt, 3, after != nullptr ? after->mtime : kNewest);
    sqlite3_bind_int64(stmt, 4, after != nullptr ? after->id : kNewest);
    std::vector<ContentTask> tasks;
    while (step(stmt) == SQLITE_ROW) {
      tasks.push_back({.id = sqlite3_column_int64(stmt, 0), .mtime = sqlite3_column_int64(stmt, 1), .path = {}});
    }
    sqlite3_finalize(stmt);
    for (ContentTask& task : tasks) {
      task.path = pathOf(task.id);
    }
    return tasks;
  }

  bool IndexDb::needsContent(std::int64_t id, std::int64_t mtime) const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT 1 FROM pending WHERE id = ?1 AND mtime = ?2", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_bind_int64(stmt, 2, mtime);
    const bool needed = step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return needed;
  }

  std::optional<ContentTask> IndexDb::contentTask(std::int64_t id) const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT mtime FROM pending WHERE id = ?1", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    std::optional<ContentTask> task;
    if (step(stmt) == SQLITE_ROW) {
      task = {.id = id, .mtime = sqlite3_column_int64(stmt, 0), .path = pathOf(id)};
    }
    sqlite3_finalize(stmt);
    return task;
  }

  void IndexDb::readAgain(std::int64_t id) {
    for (const char* sql : {"DELETE FROM extracted WHERE id = ?1 AND state != 3",
                            "INSERT OR REPLACE INTO pending SELECT id, mtime FROM files WHERE id = ?1 AND is_dir = 0 "
                            "AND extractable(name, size) AND NOT EXISTS (SELECT 1 FROM extracted WHERE id = ?1)"}) {
      sqlite3_stmt* stmt = nullptr;
      sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr);
      sqlite3_bind_int64(stmt, 1, id);
      write(stmt);
      sqlite3_finalize(stmt);
    }
  }

  void IndexDb::keepNameOnly(std::int64_t id) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "INSERT OR REPLACE INTO extracted(id, mtime, state) VALUES (?1, 0, 3)", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    write(stmt);
    sqlite3_finalize(stmt);
  }

  void IndexDb::markExtracting(std::int64_t id, std::int64_t mtime) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db,
                       "INSERT OR REPLACE INTO extracted(id, mtime, state) "
                       "VALUES (?1, ?2, iif(EXISTS (SELECT 1 FROM extracted WHERE id = ?1 AND state = 4), 5, 0))",
                       -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_bind_int64(stmt, 2, mtime);
    write(stmt);
    sqlite3_finalize(stmt);
  }

  bool IndexDb::storeContent(std::int64_t id, std::int64_t mtime, const std::optional<std::string>& text) {
    // IMMEDIATE: the write lock from the start, so the live index cannot remove the file between check and write.
    begin();
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT 1 FROM files WHERE id = ?1", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    const bool exists = step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    if (!exists) {
      return commit();
    }
    sqlite3_prepare_v2(m_db, "DELETE FROM content WHERE rowid = ?1", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    write(stmt);
    sqlite3_finalize(stmt);
    if (text && !text->empty()) {
      sqlite3_prepare_v2(m_db, "INSERT INTO content(rowid, body) VALUES (?1, ?2)", -1, &stmt, nullptr);
      sqlite3_bind_int64(stmt, 1, id);
      sqlite3_bind_text(stmt, 2, text->data(), static_cast<int>(text->size()), SQLITE_STATIC);
      write(stmt);
      sqlite3_finalize(stmt);
    }
    sqlite3_prepare_v2(m_db, "INSERT OR REPLACE INTO extracted(id, mtime, state) VALUES (?1, ?2, ?3)", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_bind_int64(stmt, 2, mtime);
    sqlite3_bind_int(stmt, 3, text ? 1 : 2);
    write(stmt);
    sqlite3_finalize(stmt);
    if (commit()) {
      return true;
    }
    // markExtracting() took the file off the list.
    run(std::format("INSERT OR REPLACE INTO extracted SELECT id, -1, 4 FROM extracted WHERE id = {} AND state IN (0, 5)", id));
    return false;
  }

  void IndexDb::releaseMemory() {
    if (m_db == nullptr || m_writing || sqlite3_get_autocommit(m_db) == 0) {
      return;
    }
    // Swapped with empty ones: `= {}` keeps the capacity of a vector or a string.
    std::string().swap(m_folded);
    std::vector<NameEntry>().swap(m_entries);
    std::vector<std::uint32_t>().swap(m_offsets);
    std::vector<NameMasks>().swap(m_masks);
    std::vector<bool>().swap(m_programs);
    m_programsKnown = false;
    m_removed = 0;
    m_loaded = false;
    sqlite3_db_release_memory(m_db);
  }

  void IndexDb::failInterrupted() {
    // The time -1 is no file's, so the insert puts the file back on the list.
    run("BEGIN IMMEDIATE; UPDATE extracted SET state = 2 WHERE state = 5; "
        "INSERT OR REPLACE INTO extracted SELECT id, -1, 4 FROM extracted WHERE state = 0; COMMIT;");
  }

  std::vector<FileRow> IndexDb::queryContent(std::string_view text, int limit,
                                             const std::vector<std::string>& excludePaths,
                                             std::optional<std::int64_t> under) const {
    constexpr int kScan = 1000; // the best hits looked at for files outside repositories; below `under` all hits
    const std::string match = contentMatch(text);
    if (match.empty() || limit <= 0) {
      return {};
    }
    loadNames();
    const NameEntry* top = under ? entryOf(*under) : nullptr;
    if (under && top == nullptr) {
      return {};
    }
    const auto inside = [&](const NameEntry* entry) {
      while (entry != nullptr && entry != top && entry->parent != static_cast<std::size_t>(entry - m_entries.data())) {
        entry = &m_entries[entry->parent];
      }
      return entry == top;
    };
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db,
                       "SELECT f.id, f.name, f.mtime, f.size FROM content c JOIN files f ON f.id = c.rowid "
                       "JOIN extracted e ON e.id = f.id AND e.mtime = f.mtime AND e.state = 1 "
                       "WHERE content MATCH ?1 ORDER BY rank LIMIT ?2",
                       -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, match.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, under ? -1 : kScan);
    const auto most = static_cast<std::size_t>(limit);
    std::vector<FileRow> rows;
    std::vector<FileRow> inProjects;
    while (rows.size() < most && step(stmt) == SQLITE_ROW) {
      const std::int64_t id = sqlite3_column_int64(stmt, 0);
      const NameEntry* entry = entryOf(id);
      std::vector<FileRow>& list = entry != nullptr && entry->project ? inProjects : rows;
      if (list.size() >= most || (under && !inside(entry))) {
        continue;
      }
      FileRow row{
          .path = pathOf(id),
          .name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
          .mtime = sqlite3_column_int64(stmt, 2),
          .size = sqlite3_column_int64(stmt, 3),
          .type = EntryType::File,
      };
      if (std::ranges::find(excludePaths, row.path) == excludePaths.end()) {
        list.push_back(std::move(row));
      }
    }
    sqlite3_finalize(stmt);
    for (std::size_t i = 0; i < inProjects.size() && rows.size() < most; ++i) {
      rows.push_back(std::move(inProjects[i]));
    }
    return rows;
  }

  bool IndexDb::hasContent(std::string_view path) const {
    const auto id = idOf(path);
    if (!id) {
      return false;
    }
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT 1 FROM extracted WHERE id = ?1 AND state = 1", -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, *id);
    const bool has = step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return has;
  }

  std::int64_t IndexDb::count() const {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT count(*) FROM files", -1, &stmt, nullptr);
    const std::int64_t n = step(stmt) == SQLITE_ROW ? sqlite3_column_int64(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    return n;
  }

} // namespace andromeda::index
