#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desk::notes {

  // A larger note is readable; edits are refused.
  inline constexpr std::size_t kMaxEditableBytes = std::size_t{4} * 1024 * 1024;

  enum class LineKind : std::uint8_t { Text, Heading, Check, Bullet };

  // `@2026-12-24 16:00`, or a date alone.
  struct When {
    std::chrono::year_month_day date;
    std::optional<std::chrono::minutes> time;
    bool operator==(const When&) const = default;
  };

  struct Range {
    std::size_t begin = 0;
    std::size_t end = 0;
    bool operator==(const Range&) const = default;
  };

  struct Line {
    LineKind kind = LineKind::Text;
    std::string content; // without the line ending
    std::string ending;  // "\n", "\r\n" or empty
    bool code = false;   // a fence or inside one: no marks
    bool done = false;
    bool key = false;
    std::vector<Range> highlights; // the words between `==`, byte offsets into content
    std::optional<When> when;
  };

  // The words of a line without its list, heading, key, time and highlight marks.
  [[nodiscard]] std::string plainText(const Line& line);

  // The check line that says `words`: one already stays, ticked or not; a bullet's mark becomes the check mark; any other
  // words get it in front. Empty when there is nothing but a mark.
  [[nodiscard]] std::string checkLine(std::string_view words);

  // A front matter entry: its key line and the lines that continue it, endings included. Lines before the first key
  // form an entry with an empty key.
  struct FieldLines {
    std::string_view key;
    std::string_view text;
  };

  struct Sections {
    std::string_view bom;
    std::string_view open; // the `---` line, empty without front matter
    std::vector<FieldLines> fields;
    std::string_view close;
    std::string_view body;
  };

  [[nodiscard]] Sections splitSections(std::string_view text);

  // Valid UTF-8 without NUL, at most kMaxEditableBytes.
  [[nodiscard]] bool editable(std::string_view text);

  class Note {
  public:
    // Takes any bytes and keeps them: text() returns them until an edit succeeds.
    [[nodiscard]] static Note parse(std::string text);

    [[nodiscard]] const std::string& text() const { return m_text; }
    // The byte order mark and the front matter block; the lines are what follows.
    [[nodiscard]] std::string_view frontMatter() const { return std::string_view(m_text).substr(0, m_bodyAt); }
    [[nodiscard]] const std::vector<Line>& lines() const { return m_lines; }
    [[nodiscard]] bool editable() const { return m_editable; }
    // The first `# ` heading, else the first non-empty line, else `fileName`.
    [[nodiscard]] std::string title(std::string_view fileName) const;
    [[nodiscard]] std::optional<std::string> field(std::string_view key) const;

    // Every edit returns false and changes nothing when it does not apply or would damage the note.
    [[nodiscard]] bool setDone(std::size_t line, bool done);
    [[nodiscard]] bool setKey(std::size_t line, bool key);
    [[nodiscard]] bool setWhen(std::size_t line, const std::optional<When>& when);
    [[nodiscard]] bool setContent(std::size_t line, std::string_view content);
    // The new line becomes line `before`; lines().size() appends.
    [[nodiscard]] bool addLine(std::size_t before, std::string_view content);
    [[nodiscard]] bool setField(std::string_view key, const std::optional<std::string>& value);
    // The paper of the desktop card; a note without an id gets one.
    [[nodiscard]] bool setDesktop(const std::optional<std::string>& paper);

  private:
    [[nodiscard]] bool replace(std::string text);
    [[nodiscard]] std::size_t lineStart(std::size_t line) const;

    std::string m_text;
    std::vector<Line> m_lines;
    std::size_t m_bodyAt = 0;
    bool m_editable = true;
  };

} // namespace desk::notes
