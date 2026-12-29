#include "shell/shelf/first_page.h"

#include "core/blocking_pool.h"
#include "core/files/file_info.h"
#include "core/files/media_info.h"
#include "time/time_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <fcntl.h>
#include <gio/gio.h>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    static_assert(std::endian::native == std::endian::little, "WAV files are little endian");
    constexpr std::size_t kTextBytes = 1024; // more than a cover can print
    constexpr int kLines = 12;
    constexpr int kColumns = 48;
    constexpr int kChunks = 32;
    constexpr std::size_t kSoundWindow = 2048; // bytes read for one level

    struct File {
      int fd = -1;
      off_t size = 0;
      explicit File(const fs::path& path) {
        // Never waits on a pipe or a device that took a file's place, and never makes one the shell's terminal.
        fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
        struct stat info {};
        if (fd >= 0 && (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode))) {
          ::close(fd);
          fd = -1;
        }
        size = info.st_size;
      }
      ~File() {
        if (fd >= 0) ::close(fd);
      }
      File(const File&) = delete;
      File& operator=(const File&) = delete;
      [[nodiscard]] std::string read(off_t offset, std::size_t bytes) const {
        std::string out(bytes, '\0');
        const auto got = ::pread(fd, out.data(), bytes, offset);
        out.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
        return out;
      }
    };

    bool secret(std::string_view name) {
      constexpr std::array endings{".pem", ".key", ".p12", ".pfx", ".kdbx", ".asc", ".gpg", ".age", ".ovpn", ".jks", ".env", ".netrc"};
      constexpr std::array words{"password", "passwd", "secret", "credential", "token", "private", "recovery", "wallet", "id_rsa", "id_ed25519"};
      const auto lower = StringUtils::toLower(std::string(name));
      return lower.starts_with('.') || std::ranges::any_of(endings, [&](std::string_view end) { return lower.ends_with(end); }) ||
             std::ranges::any_of(words, [&](std::string_view word) { return lower.contains(word); });
    }

    bool isText(const ContentType& type) {
      return type.starts_with("text/") || g_content_type_is_a(type.c_str(), "text/plain") || type == "application/json" ||
             type == "application/sql" || type == "application/javascript" || type == "application/x-shellscript" ||
             type == "application/toml" || type == "application/yaml" || type == "application/xml";
    }
    bool isSound(const ContentType& type) { return type.starts_with("audio/"); }
    bool isMarkdown(const ContentType& type) { return type == "text/markdown"; }

    // Characters that draw nothing or turn the text around them.
    bool unprintable(gunichar c) {
      const auto type = g_unichar_type(c);
      return type == G_UNICODE_CONTROL || type == G_UNICODE_FORMAT || type == G_UNICODE_PRIVATE_USE ||
             type == G_UNICODE_SURROGATE || type == G_UNICODE_UNASSIGNED || type == G_UNICODE_LINE_SEPARATOR ||
             type == G_UNICODE_PARAGRAPH_SEPARATOR;
    }

    // Marks at the start of a Markdown line, and the emphasis around words.
    std::string withoutMarks(std::string line) {
      const auto start = line.find_first_not_of(" #>*-");
      if (start == std::string::npos) return {};
      line.erase(0, start);
      std::erase_if(line, [](char c) { return c == '*' || c == '`'; });
      return line;
    }

    std::string printable(std::string bytes, bool cut, bool markdown) {
      if (bytes.starts_with("\xEF\xBB\xBF")) bytes.erase(0, 3);
      const gchar* valid = nullptr;
      if (bytes.contains('\0')) return {};
      if (!g_utf8_validate(bytes.data(), static_cast<gssize>(bytes.size()), &valid)) {
        // Only the last character, cut by the read, may be broken.
        const auto good = static_cast<std::size_t>(valid - bytes.data());
        if (!cut || bytes.size() - good > 3) return {};
        bytes.resize(good);
      }
      std::string out, line;
      int lines = 0, column = 0;
      const auto endLine = [&] {
        if (markdown) line = withoutMarks(std::move(line));
        const bool blank = line.find_first_not_of(' ') == std::string::npos;
        if (!blank) {
          if (!out.empty()) out += '\n';
          out += line;
          ++lines;
        }
        line.clear();
        column = 0;
      };
      for (const char* at = bytes.data(); at < bytes.data() + bytes.size() && lines < kLines; at = g_utf8_next_char(at)) {
        const gunichar c = g_utf8_get_char(at);
        if (c == '\n') endLine();
        else if (column >= kColumns || (c != '\t' && unprintable(c))) continue;
        else {
          if (c == '\t') line += "  ";
          else line.append(at, g_utf8_next_char(at));
          ++column;
        }
      }
      if (lines < kLines) endLine();
      return out;
    }

    template <typename T> T number(const std::string& bytes, std::size_t offset) {
      T value{};
      if (offset + sizeof(T) <= bytes.size()) std::copy_n(bytes.data() + offset, sizeof(T), reinterpret_cast<char*>(&value));
      return value;
    }

    // The loudest sample in a few evenly spaced places of a PCM WAV file, against the loudest of them all.
    std::array<float, FirstPage::kLevels> wavLevels(const File& file) {
      std::array<float, FirstPage::kLevels> levels{};
      const auto head = file.read(0, 12);
      if (head.size() < 12 || !head.starts_with("RIFF") || head.substr(8) != "WAVE") return levels;
      int bits = 0;
      off_t at = 12;
      for (int i = 0; i < kChunks && at + 8 <= file.size; ++i) {
        const auto chunk = file.read(at, 32);
        const auto size = static_cast<off_t>(number<std::uint32_t>(chunk, 4));
        if (chunk.starts_with("fmt ")) {
          const auto format = number<std::uint16_t>(chunk, 8);
          bits = format == 1 || format == 0xFFFE ? number<std::uint16_t>(chunk, 22) : 0;
        } else if (chunk.starts_with("data")) {
          const off_t start = at + 8;
          const off_t length = std::min(size, file.size - start);
          const auto bytes = static_cast<std::size_t>(bits / 8);
          if ((bits != 16 && bits != 24 && bits != 32) || length < static_cast<off_t>(kSoundWindow)) return levels;
          for (std::size_t level = 0; level < levels.size(); ++level) {
            const auto step = (length - static_cast<off_t>(kSoundWindow)) / static_cast<off_t>(levels.size());
            auto offset = step * static_cast<off_t>(level);
            offset -= offset % (12 * static_cast<off_t>(bytes)); // a whole sample for one to four channels
            const auto window = file.read(start + offset, kSoundWindow);
            for (std::size_t byte = 0; byte + bytes <= window.size(); byte += bytes) {
              // The two highest bytes carry all that a bar shows.
              const auto sample = static_cast<float>(number<std::int16_t>(window, byte + bytes - 2));
              levels[level] = std::max(levels[level], std::abs(sample));
            }
          }
          const float loudest = *std::ranges::max_element(levels);
          if (loudest > 0.0F) for (auto& level : levels) level /= loudest;
          return levels;
        }
        at += 8 + size + (size & 1);
      }
      return levels;
    }
  }

  bool hasFirstPage(const FileInfo& info) {
    return !info.isDir && info.kind != FileKind::Other && !secret(info.displayName()) &&
           (isText(info.contentType) || isSound(info.contentType));
  }

  FirstPage readFirstPage(const fs::path& path, const FileInfo& info) {
    FirstPage page;
    if (!hasFirstPage(info)) return page;
    const File file(path);
    if (file.fd < 0) return page;
    if (isSound(info.contentType)) {
      page.kind = FirstPage::Kind::Sound;
      page.levels = wavLevels(file);
      if (const auto seconds = readMediaInfo(path).seconds; seconds && std::isfinite(*seconds) && *seconds > 0.0) {
        page.duration = formatDuration(*seconds);
      }
      return page;
    }
    const bool markdown = isMarkdown(info.contentType);
    page.text = printable(file.read(0, kTextBytes), file.size > static_cast<off_t>(kTextBytes), markdown);
    if (!page.text.empty()) {
      page.kind = markdown || info.contentType == "text/plain" ? FirstPage::Kind::Prose : FirstPage::Kind::Code;
    }
    return page;
  }

  const FirstPage* FirstPages::get(const fs::path& path, const FileInfo& info) {
    if (!hasFirstPage(info)) return nullptr;
    auto key = path.string() + '\0' + std::to_string(info.mtimeNs) + ':' + std::to_string(info.size);
    if (const auto known = m_byKey.find(key); known != m_byKey.end()) {
      m_entries.splice(m_entries.begin(), m_entries, known->second);
      const auto& page = m_entries.front().page;
      return page && page->kind != FirstPage::Kind::None ? &*page : nullptr;
    }
    m_entries.push_front({.key = key, .page = std::nullopt});
    m_byKey.emplace(key, m_entries.begin());
    if (m_entries.size() > kKept) {
      m_byKey.erase(m_entries.back().key);
      m_entries.pop_back();
    }
    BlockingPool::instance().run<FirstPage>(
        m_alive, [path, info] { return readFirstPage(path, info); }, [this, key = std::move(key)](FirstPage page) {
          const auto entry = m_byKey.find(key);
          if (entry == m_byKey.end()) return;
          entry->second->page = std::move(page);
          m_ready();
        });
    return nullptr;
  }

  void FirstPages::clear() {
    m_byKey.clear();
    m_entries.clear();
  }
}
