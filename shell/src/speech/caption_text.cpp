#include "speech/caption_text.h"

#include <algorithm>
#include <utility>

namespace {

  constexpr std::size_t kRecentBytes = 2048;
  constexpr std::size_t kKeptLines = 8;

  bool space(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

  std::size_t nextCharacter(std::string_view text, std::size_t at) {
    do {
      ++at;
    } while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0U) == 0x80U);
    return at;
  }

} // namespace

bool CaptionText::fits(std::string_view line) const {
  while (!line.empty() && line.back() == ' ') {
    line.remove_suffix(1);
  }
  return m_measure(line) <= m_width;
}

void CaptionText::wrap(std::vector<std::string>& lines, std::string_view text) const {
  if (lines.empty()) {
    lines.emplace_back();
  }
  std::size_t at = 0;
  while (at < text.size()) {
    std::size_t word = at;
    while (word < text.size() && space(text[word])) {
      ++word;
    }
    std::size_t end = word;
    while (end < text.size() && !space(text[end])) {
      ++end;
    }
    const bool spaced = word > at;
    std::string_view rest = text.substr(word, end - word);
    at = end;
    if (rest.empty()) {
      break;
    }
    std::string joined = lines.back();
    if (spaced && !joined.empty()) {
      joined += ' ';
    }
    joined += rest;
    if (fits(joined)) {
      lines.back() = std::move(joined);
      continue;
    }
    if (!lines.back().empty()) {
      lines.emplace_back();
    }
    // A word longer than a line, or a script without spaces, breaks between characters.
    while (!fits(rest)) {
      std::size_t cut = nextCharacter(rest, 0);
      while (cut < rest.size() && fits(rest.substr(0, nextCharacter(rest, cut)))) {
        cut = nextCharacter(rest, cut);
      }
      lines.back() = rest.substr(0, cut);
      rest.remove_prefix(cut);
      if (rest.empty()) {
        break;
      }
      lines.emplace_back();
    }
    if (!rest.empty()) {
      lines.back() = rest;
    }
  }
}

void CaptionText::setWrap(float width, Measure measure, std::size_t lines) {
  m_width = width;
  m_measure = std::move(measure);
  m_count = std::max<std::size_t>(1, lines);
  m_lines.clear();
  m_dropped = 0;
  m_top = 0;
  if (m_measure) {
    wrap(m_lines, m_recent);
  }
}

void CaptionText::append(std::string_view text) {
  m_running.clear();
  m_recent += text;
  if (m_recent.size() > kRecentBytes) {
    const std::size_t cut = m_recent.find(' ', m_recent.size() - kRecentBytes);
    m_recent.erase(0, cut == std::string::npos ? m_recent.size() - kRecentBytes : cut);
  }
  if (!m_measure) {
    return;
  }
  wrap(m_lines, text);
  if (m_lines.size() > kKeptLines) {
    const std::size_t drop = m_lines.size() - kKeptLines;
    m_lines.erase(m_lines.begin(), m_lines.begin() + static_cast<std::ptrdiff_t>(drop));
    m_dropped += drop;
  }
}

void CaptionText::setRunning(std::string text) { m_running = std::move(text); }

void CaptionText::clear() {
  m_recent.clear();
  m_lines.clear();
  m_running.clear();
  m_dropped = 0;
  m_top = 0;
}

std::vector<CaptionText::Line> CaptionText::view() {
  if (!m_measure) {
    return {};
  }
  std::vector<std::string> laid = m_lines;
  if (laid.empty()) {
    laid.emplace_back();
  }
  const std::size_t finals = laid.size();
  const std::size_t fixed = laid.back().size();
  wrap(laid, m_running);
  const std::size_t total = m_dropped + laid.size();
  if (total > m_count) {
    m_top = std::max(m_top, total - m_count);
  }
  m_top = std::clamp(m_top, m_dropped, total - 1);

  std::vector<Line> out;
  for (std::size_t i = m_top - m_dropped; i < laid.size() && out.size() < m_count; ++i) {
    Line line;
    if (i + 1 < finals) {
      line.final = laid[i];
    } else if (i + 1 == finals) {
      line.final = laid[i].substr(0, fixed);
      line.running = laid[i].substr(fixed);
    } else {
      line.running = laid[i];
    }
    if (!line.final.empty() || !line.running.empty()) {
      out.push_back(std::move(line));
    }
  }
  return out;
}
