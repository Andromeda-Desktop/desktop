#pragma once

#include "notes/links.h"
#include "notes/note.h"
#include "render/core/renderer.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The Markdown marks of the page's loaded text, what they draw as and what a key does around them. All offsets are
// bytes of that text.
namespace notes::marks {

  using desk::notes::LineKind;
  using desk::notes::Link;
  using desk::notes::Range;
  using desk::notes::When;

  struct Line {
    std::size_t first = 0;
    std::size_t end = 0;  // before the line ending
    std::size_t next = 0; // after it
    LineKind kind = LineKind::Text;
    int level = 0; // heading: the number of #; list: the indent step
    bool code = false;
    bool blank = false; // nothing but spaces
    bool done = false;
    bool key = false;
    std::size_t words = 0;    // after the leading mark
    std::size_t shownEnd = 0; // before the trailing marks
    std::optional<Range> keyMark;  // the tag and the blanks around it
    std::optional<Range> whenMark; // the time; at the line's end with the blanks before it
    std::optional<When> when;
    std::vector<Range> highlights; // the words between `==`
    std::vector<Range> pictures;   // targets; set when the line holds nothing but local pictures
    std::vector<Link> links;       // those drawn as links, none inside another
  };

  // Whether a target that is no web address names a file a click opens.
  using Opens = std::function<bool(std::string_view target)>;

  // The code fence still open after `lines` when `fence` was open before them.
  [[nodiscard]] std::string_view fenceAfter(std::string_view lines, std::string_view fence);

  // `fence`: the fence open where the page starts. `cut`: it starts inside a line. A page that is empty or ends with
  // a line ending has one more, empty, line.
  [[nodiscard]] std::vector<Line>
  parse(std::string_view page, std::string_view fence = {}, bool cut = false, const Opens& opens = {});

  // The index of the line that holds `at`.
  [[nodiscard]] std::size_t lineAt(const std::vector<Line>& lines, std::size_t at);

  // Sizes and rhythm in logical pixels, already at the window's scale.
  struct Look {
    TextSpan body;    // size, weight, tracking and line height of reading text
    TextSpan title;   // `#`
    TextSpan section; // `##` and deeper
    float listLine = 0.0F; // a list item of one row
    float listPad = 0.0F;  // its room above and below; the rows of an item that wraps lie listLine - 2 * listPad apart
    float pictureHeight = 0.0F;
    float pictureWidth = 0.0F;
    float pictureGap = 0.0F;    // between rows of pictures, and above one directly under text
    float beforePicture = 0.0F; // below a section heading
    float afterPicture = 0.0F;  // between pictures and the line after them
    float indent = 0.0F;   // a check mark, and each nesting step
    float bulletIndent = 0.0F; // a bullet mark
    float chipGap = 0.0F;  // between the words and a time at the line's end
    float afterTitle = 0.0F;
    float beforeSection = 0.0F;
    float afterSection = 0.0F;
    // In place of the two above where a list line is the neighbour: its row is taller than its words.
    float afterList = 0.0F;
    float beforeList = 0.0F;
    std::uint32_t doneInk = 0;
    std::uint32_t linkInk = 0;
    std::function<float(const When&)> chipWidth;
    // How high a line's pictures are drawn, at most pictureHeight; that when empty.
    std::function<float(const Line&)> pictureRow;
  };

  [[nodiscard]] TextSpans spans(const std::vector<Line>& lines, const Look& look);

  struct Edit {
    std::size_t first = 0;
    std::size_t last = 0;
    std::string text;
    std::size_t anchor = 0; // the selection after the edit
    std::size_t caret = 0;
  };

  struct Cursor {
    std::size_t anchor = 0;
    std::size_t caret = 0;
  };

  // A time with a word against it is plain text: a change that would put one there (`first` to `last` replaced by
  // `inserted`) keeps a blank between them.
  [[nodiscard]] std::optional<Edit> apart(
      std::string_view page, const std::vector<Line>& lines, std::size_t first, std::size_t last,
      std::string_view inserted
  );

  // What a key does where the plain field would break a mark; nullopt leaves the key to the field.
  [[nodiscard]] std::optional<Edit> typed(std::string_view page, const std::vector<Line>& lines, Cursor at, std::string_view text);
  [[nodiscard]] std::optional<Edit> enter(std::string_view page, const std::vector<Line>& lines, Cursor at);
  [[nodiscard]] std::optional<Edit> backspace(std::string_view page, const std::vector<Line>& lines, Cursor at);
  [[nodiscard]] std::optional<Edit> del(std::string_view page, const std::vector<Line>& lines, Cursor at);

  // What a change of the whole note (`size` bytes starting with `head`, `first` to `last` replaced by `inserted`)
  // becomes: the first words of an empty note are its title, and a title emptied again leaves the note empty.
  [[nodiscard]] std::optional<Edit>
  titled(std::string_view head, std::size_t size, std::size_t first, std::size_t last, std::string_view inserted);

  // The tools. Each changes only the lines the selection touches; nullopt when it does not apply.
  [[nodiscard]] std::optional<Edit> toggleDone(std::string_view page, const std::vector<Line>& lines, std::size_t line, Cursor at);
  [[nodiscard]] std::optional<Edit> toggleKey(std::string_view page, const std::vector<Line>& lines, std::size_t line, Cursor at);
  // LineKind::Check or LineKind::Bullet.
  [[nodiscard]] std::optional<Edit> toggleList(std::string_view page, const std::vector<Line>& lines, Cursor at, LineKind kind);
  [[nodiscard]] std::optional<Edit> toggleHighlight(std::string_view page, const std::vector<Line>& lines, Cursor at);
  // The line's time, written or taken away, as the smallest change of the line; nullopt where the line takes none
  // (code, a row of pictures) or has that already.
  [[nodiscard]] std::optional<Edit>
  setWhen(std::string_view page, const std::vector<Line>& lines, std::size_t line, Cursor at, const std::optional<When>& when);
  // The time `setWhen` would replace.
  [[nodiscard]] std::optional<When> whenOf(std::string_view page, const Line& line);

  // A file as the text names it.
  struct Attached {
    std::string name;
    std::string target; // from the note's folder, percent-encoded
    bool picture = false;
  };

  // `file` for a note in `folder`, both relative to the Notes folder.
  [[nodiscard]] Attached attached(const std::filesystem::path& file, const std::filesystem::path& folder);

  // What files added at byte `column` of the line `content` make of it: links go there, pictures on lines after it,
  // three to a line; an empty line takes the first of them itself. Into a line that ends a code block (`code`) nothing
  // is written: everything goes on lines after it.
  struct Dropped {
    std::string content; // the line's new text
    std::vector<std::string> after;
    std::size_t column = 0;   // where `content` first differs
    std::size_t inserted = 0; // the bytes put into a line that was not empty
  };

  [[nodiscard]] Dropped
  dropped(std::string_view content, std::size_t column, std::span<const Attached> files, bool code = false);

} // namespace notes::marks
