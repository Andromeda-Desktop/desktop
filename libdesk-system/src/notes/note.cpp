#include "notes/note.h"

#include "util/string_utils.h"

#include <algorithm>
#include <format>
#include <glib.h>
#include <utility>

namespace desk::notes {

  namespace {

    constexpr std::string_view kBom = "\xef\xbb\xbf";
    constexpr std::string_view kKeyTag = "#key";

    bool blank(char c) { return c == ' ' || c == '\t'; }
    bool digit(char c) { return c >= '0' && c <= '9'; }
    bool word(char c) { return digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

    std::string_view trimmed(std::string_view text) {
      while (!text.empty() && blank(text.front())) {
        text.remove_prefix(1);
      }
      while (!text.empty() && blank(text.back())) {
        text.remove_suffix(1);
      }
      return text;
    }

    struct RawLine {
      std::string_view content;
      std::string_view ending;
      std::string_view whole;
    };

    RawLine lineAt(std::string_view text, std::size_t start) {
      const std::size_t newline = text.find('\n', start);
      const std::size_t next = newline == std::string_view::npos ? text.size() : newline + 1;
      const std::string_view whole = text.substr(start, next - start);
      std::size_t ending = 0;
      if (newline != std::string_view::npos) {
        ending = newline > start && text[newline - 1] == '\r' ? 2 : 1;
      }
      return {whole.substr(0, whole.size() - ending), whole.substr(whole.size() - ending), whole};
    }

    // The key of a `key: value` line, empty for any other line.
    std::string_view keyOf(std::string_view content) {
      std::size_t end = 0;
      while (end < content.size() && (word(content[end]) || content[end] == '_' || content[end] == '-' || content[end] == '.')) {
        ++end;
      }
      if (end == 0 || content.front() == '-' || end >= content.size() || content[end] != ':') {
        return {};
      }
      if (end + 1 < content.size() && !blank(content[end + 1])) {
        return {};
      }
      return content.substr(0, end);
    }

    bool continuesField(std::string_view content) {
      return !content.empty()
          && (blank(content.front()) || (content.starts_with("- ") && !content.starts_with("- [")) || content == "-");
    }

    struct Marker {
      LineKind kind = LineKind::Text;
      std::size_t words = 0; // where the words start
      std::size_t box = 0;   // the byte between the brackets of a check line
    };

    Marker markerOf(std::string_view content) {
      std::size_t at = 0;
      while (at < content.size() && blank(content[at])) {
        ++at;
      }
      std::size_t hashes = at;
      while (hashes < content.size() && content[hashes] == '#') {
        ++hashes;
      }
      if (hashes > at && hashes - at <= 6 && at == 0 && hashes < content.size() && blank(content[hashes])) {
        return {LineKind::Heading, hashes + 1, 0};
      }
      if (at + 1 >= content.size() || (content[at] != '-' && content[at] != '*' && content[at] != '+')
          || !blank(content[at + 1])) {
        return {LineKind::Text, at, 0};
      }
      const std::size_t box = at + 2;
      if (box + 2 < content.size() && content[box] == '['
          && (content[box + 1] == ' ' || content[box + 1] == 'x' || content[box + 1] == 'X') && content[box + 2] == ']'
          && (box + 3 == content.size() || blank(content[box + 3]))) {
        return {LineKind::Check, std::min(content.size(), box + 4), box + 1};
      }
      return {LineKind::Bullet, at + 2, 0};
    }

    // The `#key` tag at the end of the line.
    std::optional<Range> keyRange(std::string_view content) {
      std::size_t end = content.size();
      while (end > 0 && blank(content[end - 1])) {
        --end;
      }
      if (end < kKeyTag.size() || content.substr(end - kKeyTag.size(), kKeyTag.size()) != kKeyTag) {
        return std::nullopt;
      }
      const std::size_t begin = end - kKeyTag.size();
      if (begin > 0 && !blank(content[begin - 1])) {
        return std::nullopt;
      }
      return Range{begin, end};
    }

    std::optional<int> number(std::string_view text, std::size_t at, std::size_t length) {
      if (at + length > text.size()) {
        return std::nullopt;
      }
      int value = 0;
      for (std::size_t i = at; i < at + length; ++i) {
        if (!digit(text[i])) {
          return std::nullopt;
        }
        value = value * 10 + (text[i] - '0');
      }
      return value;
    }

    std::optional<std::pair<Range, When>> findWhen(std::string_view content) {
      for (std::size_t at = content.find('@'); at != std::string_view::npos; at = content.find('@', at + 1)) {
        if (at > 0 && !blank(content[at - 1]) && content[at - 1] != '(') {
          continue;
        }
        const auto year = number(content, at + 1, 4);
        const auto month = number(content, at + 6, 2);
        const auto day = number(content, at + 9, 2);
        if (!year || !month || !day || content[at + 5] != '-' || content[at + 8] != '-') {
          continue;
        }
        When when{
            std::chrono::year_month_day(
                std::chrono::year(*year), std::chrono::month(static_cast<unsigned>(*month)),
                std::chrono::day(static_cast<unsigned>(*day))
            ),
            std::nullopt
        };
        std::size_t end = at + 11;
        if (!when.date.ok() || (end < content.size() && word(content[end]))) {
          continue;
        }
        const auto hour = number(content, end + 1, 2);
        const auto minute = number(content, end + 4, 2);
        if (hour && minute && content[end] == ' ' && content[end + 3] == ':' && *hour < 24 && *minute < 60
            && (end + 6 >= content.size() || !word(content[end + 6]))) {
          when.time = std::chrono::hours(*hour) + std::chrono::minutes(*minute);
          end += 6;
        }
        return std::pair{Range{at, end}, when};
      }
      return std::nullopt;
    }

    std::string formatWhen(const When& when) {
      std::string out = std::format(
          "@{:04}-{:02}-{:02}", static_cast<int>(when.date.year()), static_cast<unsigned>(when.date.month()),
          static_cast<unsigned>(when.date.day())
      );
      if (when.time) {
        const auto minutes = when.time->count();
        out += std::format(" {:02}:{:02}", minutes / 60, minutes % 60);
      }
      return out;
    }

    std::vector<Range> findHighlights(std::string_view content) {
      std::vector<Range> found;
      bool code = false;
      for (std::size_t i = 0; i + 1 < content.size(); ++i) {
        if (content[i] == '`') {
          code = !code;
          continue;
        }
        if (code || content[i] != '=' || content[i + 1] != '=') {
          continue;
        }
        const std::size_t begin = i + 2;
        if (begin >= content.size() || blank(content[begin]) || content[begin] == '=') {
          ++i;
          continue;
        }
        std::size_t close = content.find("==", begin);
        while (close != std::string_view::npos && blank(content[close - 1])) {
          close = content.find("==", close + 1);
        }
        if (close == std::string_view::npos) {
          break;
        }
        found.push_back({begin, close});
        i = close + 1;
      }
      return found;
    }

    Line parseLine(const RawLine& raw, bool code) {
      Line line;
      line.content = raw.content;
      line.ending = raw.ending;
      line.code = code;
      if (code) {
        return line;
      }
      const Marker marker = markerOf(raw.content);
      line.kind = marker.kind;
      line.done = marker.kind == LineKind::Check && raw.content[marker.box] != ' ';
      line.key = keyRange(raw.content).has_value();
      line.highlights = findHighlights(raw.content);
      if (const auto when = findWhen(raw.content)) {
        line.when = when->second;
      }
      return line;
    }

    std::string_view fenceOf(std::string_view content) {
      const std::string_view text = trimmed(content);
      if (text.starts_with("```")) {
        return "```";
      }
      return text.starts_with("~~~") ? std::string_view("~~~") : std::string_view();
    }

    std::string_view eolOf(std::string_view text) {
      const std::size_t newline = text.find('\n');
      return newline != std::string_view::npos && newline > 0 && text[newline - 1] == '\r' ? "\r\n" : "\n";
    }

    bool oneLine(std::string_view content) {
      return content.find_first_of("\r\n") == std::string_view::npos && editable(content);
    }

    std::string quotedField(std::string_view value) {
      const bool plain = !value.empty() && std::ranges::all_of(value, [](char c) {
        return word(c) || c == '-' || c == '_' || c == '.';
      });
      if (plain) {
        return std::string(value);
      }
      std::string out = "\"";
      for (const char c : value) {
        if (c == '"' || c == '\\') {
          out += '\\';
        }
        out += c;
      }
      out += '"';
      return out;
    }

    std::string unquoted(std::string_view value) {
      value = trimmed(value);
      if (value.size() < 2 || value.front() != value.back() || (value.front() != '"' && value.front() != '\'')) {
        return std::string(value);
      }
      const char quote = value.front();
      value = value.substr(1, value.size() - 2);
      std::string out;
      for (std::size_t i = 0; i < value.size(); ++i) {
        const bool escape = quote == '"' ? value[i] == '\\' : value[i] == '\'';
        if (escape && i + 1 < value.size()) {
          ++i;
        }
        out += value[i];
      }
      return out;
    }

  } // namespace

  std::string plainText(const Line& line) {
    const std::string_view content = line.content;
    if (line.code) {
      return fenceOf(content).empty() ? std::string(trimmed(content)) : std::string();
    }
    std::vector<Range> cut{{0, markerOf(content).words}};
    if (const auto key = keyRange(content)) {
      cut.push_back(*key);
    }
    if (const auto when = findWhen(content)) {
      cut.push_back(when->first);
    }
    for (const Range& range : line.highlights) {
      cut.push_back({range.begin - 2, range.begin});
      cut.push_back({range.end, range.end + 2});
    }
    std::ranges::sort(cut, {}, &Range::begin);
    std::string out;
    std::size_t at = 0;
    for (const Range& range : cut) {
      if (range.begin > at) {
        out += content.substr(at, range.begin - at);
      }
      at = std::max(at, range.end);
    }
    if (at < content.size()) {
      out += content.substr(at);
    }
    return std::string(trimmed(out));
  }

  std::string checkLine(std::string_view words) {
    // The blank behind makes a mark with nothing after it parse as that mark.
    const Marker marker = markerOf(std::string(words) + ' ');
    const bool marked = marker.kind == LineKind::Check || marker.kind == LineKind::Bullet;
    const std::string_view said = trimmed(marked ? words.substr(std::min(marker.words, words.size())) : words);
    if (said.empty()) {
      return {};
    }
    if (marker.kind == LineKind::Check) {
      return std::string(words);
    }
    const std::string_view indent = marker.kind == LineKind::Bullet ? words.substr(0, marker.words - 2) : "";
    return std::string(indent) + "- [ ] " + std::string(marker.kind == LineKind::Bullet ? said : words);
  }

  Sections splitSections(std::string_view text) {
    Sections sections;
    if (text.starts_with(kBom)) {
      sections.bom = text.substr(0, kBom.size());
    }
    const std::size_t start = sections.bom.size();
    sections.body = text.substr(start);
    const RawLine open = lineAt(text, start);
    if (open.content != "---" || open.ending.empty()) {
      return sections;
    }
    std::vector<FieldLines> fields;
    bool keyed = false;
    for (std::size_t at = start + open.whole.size(); at < text.size();) {
      const RawLine line = lineAt(text, at);
      if (line.content == "---" || line.content == "...") {
        sections.open = open.whole;
        sections.fields = std::move(fields);
        sections.close = line.whole;
        sections.body = text.substr(at + line.whole.size());
        return sections;
      }
      const std::string_view key = keyOf(line.content);
      const bool comment = line.content.starts_with('#');
      if (key.empty() && !comment && !trimmed(line.content).empty() && !(keyed && continuesField(line.content))) {
        return sections;
      }
      keyed = keyed || !key.empty();
      if (!key.empty() || fields.empty()) {
        fields.push_back({key, line.whole});
      } else {
        fields.back().text = {fields.back().text.data(), fields.back().text.size() + line.whole.size()};
      }
      at += line.whole.size();
    }
    return sections;
  }

  bool editable(std::string_view text) {
    return text.size() <= kMaxEditableBytes
        && (text.empty() || g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr) != FALSE);
  }

  Note Note::parse(std::string text) {
    Note note;
    note.m_text = std::move(text);
    note.m_editable = notes::editable(note.m_text);
    const std::string_view view = note.m_text;
    note.m_bodyAt = view.size() - splitSections(view).body.size();
    std::string_view fence;
    for (std::size_t at = note.m_bodyAt; at < view.size();) {
      const RawLine raw = lineAt(view, at);
      const std::string_view mark = fenceOf(raw.content);
      note.m_lines.push_back(parseLine(raw, !fence.empty() || !mark.empty()));
      if (fence.empty()) {
        fence = mark;
      } else if (mark == fence) {
        fence = {};
      }
      at += raw.whole.size();
    }
    return note;
  }

  std::string Note::title(std::string_view fileName) const {
    for (const Line& line : m_lines) {
      if (line.kind == LineKind::Heading && line.content.starts_with("# ")) {
        if (std::string text = plainText(line); !text.empty()) {
          return text;
        }
      }
    }
    for (const Line& line : m_lines) {
      if (std::string text = plainText(line); !text.empty()) {
        return text;
      }
    }
    return std::string(fileName);
  }

  std::optional<std::string> Note::field(std::string_view key) const {
    for (const FieldLines& entry : splitSections(m_text).fields) {
      if (entry.key == key) {
        const RawLine line = lineAt(entry.text, 0);
        return unquoted(line.content.substr(key.size() + 1));
      }
    }
    return std::nullopt;
  }

  bool Note::replace(std::string text) {
    if (!notes::editable(text)) {
      return false;
    }
    *this = parse(std::move(text));
    return true;
  }

  std::size_t Note::lineStart(std::size_t line) const {
    std::size_t at = m_bodyAt;
    for (std::size_t i = 0; i < line; ++i) {
      at += m_lines[i].content.size() + m_lines[i].ending.size();
    }
    return at;
  }

  bool Note::setContent(std::size_t line, std::string_view content) {
    if (!m_editable || line >= m_lines.size() || !oneLine(content)) {
      return false;
    }
    std::string text = m_text;
    text.replace(lineStart(line), m_lines[line].content.size(), content);
    return replace(std::move(text));
  }

  bool Note::setDone(std::size_t line, bool done) {
    if (line >= m_lines.size() || m_lines[line].kind != LineKind::Check) {
      return false;
    }
    if (m_lines[line].done == done) {
      return m_editable;
    }
    std::string content = m_lines[line].content;
    content[markerOf(content).box] = done ? 'x' : ' ';
    return setContent(line, content);
  }

  bool Note::setKey(std::size_t line, bool key) {
    if (!m_editable || line >= m_lines.size() || m_lines[line].code) {
      return false;
    }
    if (m_lines[line].key == key) {
      return true;
    }
    std::string content = m_lines[line].content;
    if (key) {
      std::size_t end = content.size();
      while (end > 0 && blank(content[end - 1])) {
        --end;
      }
      if (end <= markerOf(content).words) {
        return false;
      }
      content.insert(end, std::string(" ") + std::string(kKeyTag));
    } else {
      const Range tag = keyRange(content).value_or(Range{});
      std::size_t begin = tag.begin;
      if (begin > 0 && blank(content[begin - 1])) {
        --begin;
      }
      content.erase(begin, tag.end - begin);
    }
    return setContent(line, content);
  }

  bool Note::setWhen(std::size_t line, const std::optional<When>& when) {
    if (!m_editable || line >= m_lines.size() || m_lines[line].code || (when && !when->date.ok())) {
      return false;
    }
    std::string content = m_lines[line].content;
    if (const auto found = findWhen(content)) {
      std::size_t begin = found->first.begin;
      const std::size_t end = found->first.end;
      if (when) {
        content.replace(begin, end - begin, formatWhen(*when));
      } else {
        if (begin > 0 && blank(content[begin - 1])) {
          --begin;
        }
        content.erase(begin, end - begin);
      }
    } else if (when) {
      const auto key = keyRange(content);
      std::size_t at = key ? key->begin : content.size();
      while (at > 0 && blank(content[at - 1])) {
        --at;
      }
      content.insert(at, (at > 0 ? " " : "") + formatWhen(*when));
    }
    return setContent(line, content);
  }

  bool Note::addLine(std::size_t before, std::string_view content) {
    if (!m_editable || before > m_lines.size() || !oneLine(content)) {
      return false;
    }
    const std::string_view eol = eolOf(m_text);
    std::string text = m_text;
    if (before < m_lines.size()) {
      text.insert(lineStart(before), std::string(content) + std::string(eol));
    } else if (!text.empty() && text != kBom && !text.ends_with('\n')) {
      // A file without a final newline stays without one.
      text += eol;
      text += content;
    } else {
      text += content;
      text += eol;
    }
    return replace(std::move(text));
  }

  bool Note::setField(std::string_view key, const std::optional<std::string>& value) {
    if (!m_editable || keyOf(std::string(key) + ":") != key || (value && !oneLine(*value))) {
      return false;
    }
    const Sections sections = splitSections(m_text);
    const std::string_view eol = eolOf(m_text);
    const std::string added = value ? std::string(key) + ": " + quotedField(*value) + std::string(eol) : std::string();

    std::string fields;
    bool found = false;
    for (const FieldLines& entry : sections.fields) {
      if (entry.key != key || found) {
        fields += entry.text;
        continue;
      }
      found = true;
      fields += added;
      // Comments and blank lines under the key belong to the file, not to the value.
      for (std::size_t at = lineAt(entry.text, 0).whole.size(); at < entry.text.size();) {
        const RawLine line = lineAt(entry.text, at);
        if (!continuesField(line.content)) {
          fields += line.whole;
        }
        at += line.whole.size();
      }
    }
    if (!found) {
      if (!value) {
        return true;
      }
      fields += added;
    }

    std::string text{sections.bom};
    if (fields.find_first_not_of(" \t\r\n") != std::string::npos) {
      text += sections.open.empty() ? "---" + std::string(eol) : std::string(sections.open);
      text += fields;
      text += sections.close.empty() ? "---" + std::string(eol) : std::string(sections.close);
    }
    text += sections.body;
    return replace(std::move(text));
  }

  bool Note::setDesktop(const std::optional<std::string>& paper) {
    Note next = *this;
    if (paper && !next.field("id") && !next.setField("id", StringUtils::generateUuid())) {
      return false;
    }
    if (!next.setField("desktop", paper)) {
      return false;
    }
    *this = std::move(next);
    return true;
  }

} // namespace desk::notes
