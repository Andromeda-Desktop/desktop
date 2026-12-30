#pragma once

#include <cstdint>
#include <vector>

namespace andromeda::agent {

  struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool operator==(const Rect&) const = default;
  };

  struct Changes {
    std::uint64_t rev = 0;
    // The reader has no usable picture of this window: it never looked, or the size changed since.
    bool whole = false;
    // Covers every change; at most kMaxRects, inside the window. Empty when nothing changed.
    std::vector<Rect> rects;
  };

  // Where one window changed, and when. Each tile holds only its latest change, so a slow reader costs no memory and
  // gets the present state, and any number of readers ask with the `rev` they saw last.
  class ChangeMap {
  public:
    static constexpr int kTile = 32;
    static constexpr std::size_t kMaxRects = 8;

    ChangeMap() = default;
    // Counts on from `rev`, so a reader of an earlier map of this window is told to look at the whole of it.
    explicit ChangeMap(std::uint64_t rev) : m_rev(rev) {}

    // Does nothing when the size is the same.
    void resize(int width, int height);
    void mark(const Rect& area);

    // A new revision for a change outside the tiles.
    std::uint64_t touch() { return ++m_rev; }

    [[nodiscard]] std::uint64_t rev() const { return m_rev; }
    // The revision that gave the window its present size.
    [[nodiscard]] std::uint64_t sizedRev() const { return m_sizedRev; }
    [[nodiscard]] Changes since(std::uint64_t rev) const;

  private:
    int m_width = 0;
    int m_height = 0;
    int m_columns = 0;
    int m_rows = 0;
    std::uint64_t m_rev = 0;
    std::uint64_t m_sizedRev = 0;
    std::vector<std::uint64_t> m_tiles;
  };

} // namespace andromeda::agent
