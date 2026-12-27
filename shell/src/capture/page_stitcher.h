#pragma once

#include "compositors/screencopy_capture.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <variant>
#include <vector>

// Stitches overlapping vertical captures of one fixed-size area into a growing page.
// Not thread safe: the caller owns synchronization.
namespace page_stitcher {

  inline constexpr int kMaxRows = 32767;
  inline constexpr std::int64_t kMaxPixels = 400'000'000;
  inline constexpr int kBlockRows = 128;
  inline constexpr int kSignatureBlocks = 32;

  // What is kept of a row to find it again: a hash of its pixels, and the sum of the bytes in each of up to
  // kSignatureBlocks runs of columns.
  struct RowSignature {
    std::uint64_t hash = 0;
    std::array<std::uint32_t, kSignatureBlocks> sums{};
  };

  struct Limits {
    int maxRows = kMaxRows;
    std::int64_t maxPixels = kMaxPixels;
  };

  struct Started {
    bool operator==(const Started&) const = default;
  };
  // The view has not moved.
  struct Same {
    // It shows something new all the same, more than a cursor or a scrollbar thumb, that joined nothing.
    bool changed = false;
    bool operator==(const Same&) const = default;
  };
  enum class Edge : std::uint8_t { End, Start };
  struct Grew {
    int rows = 0;
    Edge at = Edge::End;
    bool operator==(const Grew&) const = default;
  };
  // `offset` is the body row where the visible scrolling region begins in the page.
  struct Seen {
    int offset = 0;
    bool operator==(const Seen&) const = default;
  };
  struct Lost {
    bool operator==(const Lost&) const = default;
  };
  struct Full {
    bool operator==(const Full&) const = default;
  };

  using Outcome = std::variant<Started, Same, Grew, Seen, Lost, Full>;

  // The page is a fixed head, a body that scrolls and a fixed foot.
  class PageStitcher {
  public:
    explicit PageStitcher(Limits limits = {}) : m_limits(limits) {}

    // Only Started, Grew and Seen change the page.
    [[nodiscard]] Outcome add(const ScreencopyImage& frame);

    [[nodiscard]] bool empty() const noexcept { return m_width == 0; }
    [[nodiscard]] int width() const noexcept { return m_width; }
    [[nodiscard]] int height() const noexcept { return m_headRows + m_bodyRows + m_footRows; }
    [[nodiscard]] int headRows() const noexcept { return m_headRows; }
    [[nodiscard]] int bodyRows() const noexcept { return m_bodyRows; }
    [[nodiscard]] int footRows() const noexcept { return m_footRows; }
    [[nodiscard]] std::size_t blockCount() const noexcept { return m_blocks.size(); }

    // Zero-copy view of page row `y` (4 * width bytes); valid until the next add().
    [[nodiscard]] std::span<const std::uint8_t> row(int y) const noexcept;
    [[nodiscard]] ScreencopyImage image() const;

    void reset();

  private:
    // The picture being added: its rows from the top, and their signatures.
    struct Picture {
      std::vector<const std::uint8_t*> rows;
      std::vector<RowSignature> signatures;
    };

    // Where a matched picture goes.
    struct Placement {
      int dropStart = 0; // body rows at the ends that turned out to lie under a bar
      int dropEnd = 0;
      int skipTop = 0; // view rows above the matched ones
      int rows = 0;    // matched view rows
      int offset = 0;  // body row, after dropping, of the first matched row
      int fixedTop = 0;
      int fixedBottom = 0;
      bool resampled = false;
      std::vector<int> forgiven; // rows that the match does not explain, from the first one written
    };

    struct Block {
      std::vector<std::uint8_t> pixels;
      std::vector<RowSignature> signatures;
    };

    [[nodiscard]] std::uint8_t* bodyRow(int index) noexcept;
    [[nodiscard]] const std::uint8_t* bodyRow(int index) const noexcept;
    [[nodiscard]] RowSignature& bodySignature(int index) noexcept;
    [[nodiscard]] bool fitsLimits(int rows) const noexcept;
    [[nodiscard]] Block newBlock() const;
    [[nodiscard]] Outcome stitch(const Picture& picture);
    // Finds the picture's place between the bars as they are known.
    [[nodiscard]] Outcome match(const Picture& picture);
    [[nodiscard]] Outcome place(const Picture& picture, const Placement& placement);
    void findBars(const Picture& picture);
    // Whether view rows [from, from + count) show what the page holds `shift` rows on from the view's last place: every
    // one that the page has there, and enough of them to tell.
    [[nodiscard]] bool movedWithPage(const Picture& picture, int from, int count, int shift) noexcept;

    void growFront(int rows);
    void growBack(int rows);
    void dropFront(int rows);
    void dropBack(int rows);

    Limits m_limits;
    int m_width = 0;
    int m_height = 0;
    std::size_t m_rowBytes = 0;

    int m_headRows = 0;
    int m_footRows = 0;
    int m_bodyRows = 0;
    // Body row that lies under the top of the view in the last placed picture; outside the body when that row was not
    // taken.
    int m_lastTop = 0;
    // Unused rows before body row 0 in the first block.
    int m_frontGap = 0;
    // The picture before found no place, so where its view lay is not known.
    bool m_lost = false;
    // View rows at the ends under something that showed up after the first picture.
    int m_barTop = 0;
    int m_barBottom = 0;
    // Body rows that the last placed picture added at the ends.
    int m_addedStart = 0;
    int m_addedEnd = 0;
    // View rows at the ends that are as the picture before showed them.
    int m_stayTop = 0;
    int m_stayBottom = 0;
    // Body rows at the ends that pictures added from rows that have stayed in place since.
    int m_doubtStart = 0;
    int m_doubtEnd = 0;

    std::vector<std::uint8_t> m_head;
    std::vector<std::uint8_t> m_foot;
    std::deque<Block> m_blocks;
    std::vector<RowSignature> m_previous; // of the picture before this one, placed or not
  };

} // namespace page_stitcher
