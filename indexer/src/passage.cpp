#include "passage.h"

#include "extract.h"
#include "extractor.h"
#include "name_fold.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <utility>

namespace andromeda::index {

  namespace {
    bool wide(char c) { return static_cast<unsigned char>(c) >= 0x80; }
    bool wordByte(char c) { return wide(c) || std::isalnum(static_cast<unsigned char>(c)) != 0; }

    // Calls found(word, offset) for each word of text, the way the content query splits its text.
    template <typename Found> void eachWord(std::string_view text, Found found) {
      for (std::size_t at = 0; at < text.size();) {
        if (!wordByte(text[at])) {
          ++at;
          continue;
        }
        const std::size_t start = at;
        while (at < text.size() && wordByte(text[at])) {
          ++at;
        }
        found(text.substr(start, at - start), start);
      }
    }

    // One line around `match`, whole when it is short; the cuts fall on spaces and show as "…".
    std::string cut(std::string_view line, std::size_t match) {
      constexpr std::size_t kLead = 48;
      std::size_t start = 0;
      std::size_t end = line.size();
      if (line.size() > kMaxPassage) {
        if (match > kLead) {
          const std::size_t space = line.find(' ', match - kLead);
          start = space < match ? space + 1 : match;
        }
        if (line.size() - start > kMaxPassage) {
          const std::size_t space = line.rfind(' ', start + kMaxPassage);
          end = space > match && space != std::string_view::npos ? space : start + kMaxPassage;
          while (end > start && (static_cast<unsigned char>(line[end]) & 0xC0) == 0x80) {
            --end; // never inside a character
          }
        }
      }
      std::string out = start > 0 ? "…" : "";
      for (const char c : line.substr(start, end - start)) {
        const bool space = static_cast<unsigned char>(c) <= ' ' || c == 0x7F;
        if (!space) {
          out += c;
        } else if (!out.empty() && out.back() != ' ') {
          out += ' ';
        }
      }
      while (out.ends_with(' ')) {
        out.pop_back();
      }
      return end < line.size() ? out + "…" : out;
    }
  } // namespace

  std::string passage(std::string_view text, std::string_view words) {
    std::vector<std::string> wanted;
    eachWord(words, [&](std::string_view word, std::size_t) { wanted.push_back(foldName(word)); });
    if (wanted.empty()) {
      return {};
    }
    std::size_t best = 0;
    std::string_view bestLine;
    std::size_t bestAt = 0;
    std::vector<bool> has(wanted.size());
    while (!text.empty() && best < wanted.size()) {
      const std::size_t end = text.find_first_of("\n\r\f\v");
      const std::string_view line = text.substr(0, end);
      text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
      std::ranges::fill(has, false);
      std::size_t first = std::string_view::npos;
      eachWord(line, [&](std::string_view word, std::size_t at) {
        const std::string folded = foldName(word);
        for (std::size_t i = 0; i < wanted.size(); ++i) {
          // Typographic quotes and dashes stay on a word here; the index splits there.
          if (folded == wanted[i]
              || (i + 1 == wanted.size() && folded.starts_with(wanted[i]))
              || (std::ranges::any_of(word, wide) && folded.contains(wanted[i]))) {
            has[i] = true;
            first = std::min(first, at);
          }
        }
      });
      if (const auto count = static_cast<std::size_t>(std::ranges::count(has, true)); count > best) {
        best = count;
        bestLine = line;
        bestAt = first;
      }
    }
    return best > 0 ? cut(bestLine, bestAt) : std::string();
  }

  PassageReader::PassageReader() : m_ready(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)), m_thread([this] { run(); }) {}

  PassageReader::~PassageReader() {
    {
      const std::lock_guard lock(m_mutex);
      m_stop = true;
    }
    m_wake.notify_one();
    m_thread.join();
  }

  void PassageReader::ask(std::uint64_t ticket, std::string path, std::string words) {
    {
      const std::lock_guard lock(m_mutex);
      m_requests.push_back({.ticket = ticket, .path = std::move(path), .words = std::move(words)});
    }
    m_wake.notify_one();
  }

  std::vector<PassageReader::Answer> PassageReader::take() {
    eventfd_t count = 0;
    (void)eventfd_read(m_ready.get(), &count);
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_answers, {});
  }

  void PassageReader::run() {
    while (true) {
      Request request;
      {
        std::unique_lock lock(m_mutex);
        m_wake.wait(lock, [this] { return m_stop || !m_requests.empty(); });
        if (m_stop) {
          return;
        }
        request = std::move(m_requests.front());
        m_requests.pop_front();
      }
      const DocumentKind kind = documentKind(request.path);
      std::optional<std::string> text;
      if (needsHelper(kind)) {
        Extractor extractor;
        if (extractor.ok()) {
          text = extractor.extract(kind, request.path).value_or(std::nullopt);
        }
      } else if (kind == DocumentKind::Text) {
        text = extractPlain(request.path);
      }
      {
        const std::lock_guard lock(m_mutex);
        m_answers.push_back({.ticket = request.ticket, .text = passage(text.value_or(""), request.words)});
      }
      (void)eventfd_write(m_ready.get(), 1);
    }
  }

} // namespace andromeda::index
