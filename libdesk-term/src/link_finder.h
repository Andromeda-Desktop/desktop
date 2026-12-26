#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace term {

  struct LinkRow {
    std::span<const char32_t> cells; // one codepoint per column, 0 for the spacer after a wide character
    bool wraps = false;              // the terminal wrapped this row's line onto the next row
  };

  struct RowSpan {
    int row = 0;   // index into the rows given to findLink
    int start = 0; // columns [start, end)
    int end = 0;
    bool operator==(const RowSpan&) const = default;
  };

  struct RowLink {
    std::vector<RowSpan> spans; // in text order, one per row the link covers
    std::string uri;
  };

  // The link under column col of rows[row]: an http(s)/file URL, or a path to an existing file or directory with an
  // optional position suffix (:line, :line:col, :line-line, #Lline...) that is absolute, ~/, or relative to cwd.
  // A line the terminal wrapped is one line. A path that ends a line filled to within a few columns of its end
  // continues with the first word of the next line when the joined path exists: programs such as Codex and Claude
  // Code wrap their own output, so a long path arrives as separate lines.
  [[nodiscard]] std::optional<RowLink> findLink(std::span<const LinkRow> rows, int row, int col, const std::string& cwd);

  // Every link in the rows, in text order. A bare name of a file, as `ls` prints, is left out: only a URL, a path with a
  // folder in it, or a name with a position ("main.cpp:12") counts. `cwd` itself, which prompts print, is left out too.
  [[nodiscard]] std::vector<RowLink> findLinks(std::span<const LinkRow> rows, const std::string& cwd);

  // Where a link a program marked leads, when its text does not say so: the host of a web address, the name of a file.
  // Empty when the text tells the truth. `path` is the local file of a file:// URI, else empty.
  [[nodiscard]] std::string linkHint(std::string_view uri, std::string_view path, std::u32string_view text);

  // The letters that open `count` links by keyboard: "A", "S", "D"... from the middle row of a keyboard outwards; two
  // each when there are more links than letters. At most 26 x 26.
  [[nodiscard]] std::vector<std::string> linkLetters(std::size_t count);

  // file:// URI of a local absolute path, percent-escaped.
  [[nodiscard]] std::string fileUri(const std::string& path);

} // namespace term
