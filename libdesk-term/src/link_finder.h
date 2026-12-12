#pragma once

#include <optional>
#include <span>
#include <string>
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

  // file:// URI of a local absolute path, percent-escaped.
  [[nodiscard]] std::string fileUri(const std::string& path);

} // namespace term
