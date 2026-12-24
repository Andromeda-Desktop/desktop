#pragma once

#include "render/scene/node.h"
#include "ui/palette.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

class Box;
class Flex;
class FileIcon;
class Glyph;
class Label;
class Renderer;
class ThumbnailService;
struct FileInfo;

// Optional list columns, a bit mask; all off by default.
namespace file_columns {
  inline constexpr std::uint8_t kDimensions = 1;
  inline constexpr std::uint8_t kDuration = 2;
  inline constexpr std::uint8_t kArtist = 4;
} // namespace file_columns

// The name and the columns after it in a line of the list view: a row, or the header over the rows.
inline constexpr std::size_t kListColumns = 7;
// The order and the widths of the columns after the name (and Where), as the user set them.
struct ListColumnLayout {
  enum Column : std::uint8_t { Date, Size, Kind, Dimensions, Duration, Artist };
  static constexpr std::size_t kCount = 6;
  std::array<std::uint8_t, kCount> order{Date, Size, Kind, Dimensions, Duration, Artist};
  std::array<float, kCount> width{}; // by Column, in logical px; 0 = the column's own
  bool operator==(const ListColumnLayout&) const = default;
};
struct ListLine {
  Node* name = nullptr;
  std::array<Node*, kListColumns> columns{}; // Where, Date, Size, Kind, Dimensions, Duration, Artist
};

// Where a line is drawn. While a pane changes its width the line has its last layout already, and its columns are still
// on the way there.
struct ListLinePlaces {
  float name = 0.0F;                         // its width
  std::array<float, kListColumns> lead{};    // from the leading edge of the name
  std::array<float, kListColumns> width{};   // 0 = not shown
  std::array<float, kListColumns> opacity{};
};
[[nodiscard]] ListLinePlaces drawnPlaces(const ListLine& line);
// After each layout of the line: gives the columns that `from` has and the layout dropped their old size and place.
void layoutLeavingColumns(Renderer& renderer, const ListLine& line, const ListLinePlaces& from);
// Draws the line at `left` (1..0) of the way from `from` to its layout; a turn passes `from` by a little (over 1).
void slideColumns(const ListLine& line, const ListLinePlaces& from, float left);

struct FileCellState {
  bool selected = false;
  bool hovered = false;
  bool cursor = false;   // keyboard cursor: focus ring
  bool disabled = false; // picker filter rejects it (D12): 38 %
  bool ghost = false;    // hidden file: 56 %
  bool dropTarget = false; // a drag hovers this folder: accent ring + tint (mockup §22)
  bool inactive = false;   // selection in a column that is not the current one: grey fill_2 (mockup §22)
  bool nameOnly = false;   // columns view: icon and name, no Date/Size/Kind, a chevron on folders
  bool pressed = false;    // icons view: held down (fill_2), as long as nothing stronger shows
  float iconSize = 0.0F;   // icons view icon in logical px (zoom 48-128); 0 = component.grid.icon
  int depth = 0;           // list view: expanded-in-place level, indented 16 per level
  enum class Disclosure : std::uint8_t { None, Leaf, Collapsed, Expanded } disclosure = Disclosure::None; // list view
  std::filesystem::path path; // the item's full path: folder contents and user-folder emblems in its icon
  std::string where; // list view: shown in the Kind column (search results: the parent folder)
  std::string match; // list view: the search text; its first case-folded hit in the name gets the match pill
  bool hideExtension = false; // View Options › File Extensions off: files show their name without the extension
  // List view optional columns (View Options; FILES-UI-SPEC §16): their text, "" while unknown.
  std::string dimensions;
  std::string duration;
  std::string artist;
  std::uint8_t extraColumns = 0; // file_columns bits shown
  std::string folderSize;        // list view: what a folder's files hold, "" while unknown
  std::shared_ptr<const ListColumnLayout> columnLayout; // list view; null = the columns' own order and widths
  std::shared_ptr<const ListLinePlaces> columnsFrom; // list view: set while the pane moves to a new width
  ThumbnailService* thumbnails = nullptr; // image, video and PDF previews; null = drawn art only
  std::optional<ColorSpec> mark; // set: a 4 x 20 r2 bar (split-view folder compare, mockup files-v2.html §16 .cmp)

  bool operator==(const FileCellState&) const = default;
};

// What a cell was last bound to: a cell that would look the same is not bound again.
struct FileCellShown {
  std::shared_ptr<const FileInfo> info;
  FileCellState state;
  float width = 0.0F;
  float height = 0.0F;
  bool light = false; // the theme's selection tint differs

  [[nodiscard]] bool matches(const std::shared_ptr<const FileInfo>& row, const FileCellState& now, float tileWidth,
                             float tileHeight) const;
  void set(std::shared_ptr<const FileInfo> row, FileCellState now, float tileWidth, float tileHeight);
};

// VirtualGridAdapter::itemKey of a row of `location`: the hash of its absolute path, never 0. A row name is a path under
// `location` or an absolute one.
[[nodiscard]] std::uint64_t fileRowKey(const std::filesystem::path& location, const FileInfo& row);
// VirtualGridAdapter::findItems over `rows`.
[[nodiscard]] std::vector<std::optional<std::size_t>> findFileRows(
    const std::vector<std::shared_ptr<const FileInfo>>& rows, const std::filesystem::path& location,
    std::span<const std::uint64_t> keys);

// Icons view cell (mockup §1, .icw): 96 x 112 at icon 64; a 72 x 68 plate 4 from the top (hover fill_1, press fill_2,
// selected fill_2), name 500 12/16 two lines 4 below in an accent pill when selected (fill_2 when inactive), middle
// ellipsis on line 2 (D4). Cell size, plate and label width follow the icon size.
class FileIconCell final : public Node {
public:
  FileCellShown shown; // set by the adapter that binds it

  // Cell size for an icon size in logical px (0 = component.grid.icon), scaled.
  [[nodiscard]] static float cellWidth(float iconSize, float scale);
  [[nodiscard]] static float cellHeight(float iconSize, float scale);

  explicit FileIconCell(float scale);
  void bind(Renderer& renderer, const FileInfo& info, float width, float height, FileCellState state);
  [[nodiscard]] Node* nameNode() const noexcept; // the inline rename field covers it

private:
  float m_scale;
  Box* m_plate = nullptr;
  Box* m_mark = nullptr;
  FileIcon* m_icon = nullptr;
  float m_iconSize = 0.0F; // logical px of m_icon
  Box* m_namePill = nullptr;
  Label* m_name = nullptr;
  Box* m_ring = nullptr;
};

// List view row (rulebook 9.7, mockup .trow): 32 high r8, 8 from the pane edge (4 in the columns view), padding 0 8,
// icon 20, Name, Date 112, Size 72 (tabular, right aligned), Kind 112 with 16 before it; 400 13/16.
// Columns drop as the pane narrows: Kind first, then Date (FILES-UX 2.9); Name keeps >= 120.
class FileListRow final : public Node {
public:
  FileCellShown shown; // set by the adapter that binds it

  struct Columns {
    float date = 0.0F; // 0 = hidden
    float size = 0.0F;
    float kind = 0.0F;
    float where = 0.0F; // search results: Where after Name, no Size or Kind (mockup §5)
    float dimensions = 0.0F; // optional columns after Kind, dropped first when the pane narrows
    float duration = 0.0F;
    float artist = 0.0F;
    [[nodiscard]] float at(std::uint8_t column) const noexcept; // a ListColumnLayout::Column
  };
  // `extra` = the file_columns bits the user turned on.
  [[nodiscard]] static Columns columnsFor(float width, float scale, bool where = false, std::uint8_t extra = 0,
                                          const ListColumnLayout* layout = nullptr);
  // The space before a column's text: a column after a right-aligned one keeps clear of it.
  [[nodiscard]] static float leadPad(std::uint8_t column, const Columns& columns, const ListColumnLayout* layout, float scale);
  [[nodiscard]] static float nameMin(float scale);
  // Space between the pane edge and the row's text: row inset + row padding (the header uses it too).
  [[nodiscard]] static float textInset(float scale);
  // The disclosure triangle's x range in a row of this depth (press there toggles the folder).
  [[nodiscard]] static std::pair<float, float> disclosureSpan(int depth, float scale);

  explicit FileListRow(float scale);
  void bind(Renderer& renderer, const FileInfo& info, float width, FileCellState state);
  [[nodiscard]] Node* nameNode() const noexcept;
  // Draws the row `room` px wider than its layout, its columns at `left` of the way from `from` (slideColumns).
  void slide(const ListLinePlaces& from, float left, float room);

private:
  [[nodiscard]] ListLine line() const;

  float m_scale;
  float m_inset = 0.0F;
  Box* m_background = nullptr;
  Flex* m_row = nullptr;
  Flex* m_nameBox = nullptr;
  Flex* m_indent = nullptr;
  Glyph* m_disclosure = nullptr;
  Box* m_mark = nullptr;
  FileIcon* m_icon = nullptr;
  Box* m_match = nullptr;
  Label* m_name = nullptr;
  Flex* m_dateBox = nullptr;
  Label* m_date = nullptr;
  Label* m_size = nullptr;
  Flex* m_kindBox = nullptr;
  Label* m_kind = nullptr;
  Label* m_where = nullptr;
  Flex* m_dimensionsBox = nullptr;
  Label* m_dimensions = nullptr;
  Label* m_duration = nullptr;
  Flex* m_artistBox = nullptr;
  Label* m_artist = nullptr;
  Glyph* m_chevron = nullptr;
  std::array<std::uint8_t, ListColumnLayout::kCount> m_order = ListColumnLayout{}.order; // of the columns in m_row
};

// Group header (View Options › Group By; FILES-UI-SPEC §16): title 600 13/16 label_1, count 500 12/16 label_2 8 after
// it, a hairline at the bottom. `inset` = where the text starts (the rows' text inset, or the grid padding).
class FileGroupHeader final : public Node {
public:
  explicit FileGroupHeader(float scale);
  void bind(Renderer& renderer, const std::string& title, std::size_t count, float width, float height, float inset);
  void slide(float room); // draws the header `room` px wider than its layout

private:
  float m_scale;
  float m_inset = 0.0F;
  Label* m_title = nullptr;
  Label* m_count = nullptr;
  Box* m_rule = nullptr;
};

// The name a cell shows: without its extension when `hideExtension` (files only; a leading dot is not one).
[[nodiscard]] std::string shownFileName(const FileInfo& info, bool hideExtension);
