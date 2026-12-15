#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <variant>
#include <vector>

namespace viewer {

  struct FileId {
    std::uint64_t device;
    std::uint64_t inode;
    // The version of the file's content; a change means an open tab is stale.
    std::int64_t size = 0;
    std::int64_t mtimeNs = 0;
    bool operator==(const FileId&) const = default;
    [[nodiscard]] bool sameFile(const FileId& other) const { return device == other.device && inode == other.inode; }
    static std::optional<FileId> read(const std::filesystem::path& path);
  };

  using DocumentGroup = std::vector<std::filesystem::path>;
  // Individual document rows, then the launch's photos in selection order.
  [[nodiscard]] std::vector<DocumentGroup> groupPaths(
      const DocumentGroup& paths, const std::function<bool(const std::filesystem::path&)>& isPhoto);

  namespace tab_event {
    // Adds `id` after the focused tab and focuses it.
    struct Open {
      std::uint64_t id;
    };
    // Removes `id`; focus moves to another pane of its split, else to the tab before it.
    struct Close {
      std::uint64_t id;
    };
    // Focuses `id`; a split member shows its whole split.
    struct Focus {
      std::uint64_t id;
    };
    // Puts `joining` beside `target` (before it when `before`) in target's split, and focuses it.
    struct Join {
      std::uint64_t target;
      std::uint64_t joining;
      bool before = false;
    };
    struct Leave {
      std::uint64_t id;
    };
  } // namespace tab_event

  using TabEvent = std::variant<tab_event::Open, tab_event::Close, tab_event::Focus, tab_event::Join, tab_event::Leave>;

  inline constexpr std::size_t kMaxPanes = 4;

  // The documents of one window: their order, the focused one and the splits.
  // Invariants: ids are distinct; focused() is set exactly when tabs() is not empty; a split holds 2..kMaxPanes tabs in
  // layout order; a tab is in at most one split.
  class TabSet {
  public:
    // False when the event does not apply (an unknown id, a full split, a member joining again); nothing changes.
    bool apply(const TabEvent& event);
    [[nodiscard]] std::optional<std::uint64_t> findFile(
        FileId file, const std::function<std::optional<FileId>(std::uint64_t)>& identity) const;

    [[nodiscard]] const std::vector<std::uint64_t>& tabs() const { return m_tabs; }
    [[nodiscard]] std::optional<std::uint64_t> focused() const { return m_focused; }
    [[nodiscard]] const std::vector<std::vector<std::uint64_t>>& splits() const { return m_splits; }
    [[nodiscard]] const std::vector<std::uint64_t>* splitOf(std::uint64_t id) const;
    // The panes on screen in layout order: the focused tab's split, or the focused tab alone.
    [[nodiscard]] std::vector<std::uint64_t> visible() const;
    [[nodiscard]] bool contains(std::uint64_t id) const;
    [[nodiscard]] std::size_t rowStart(std::size_t first, std::size_t count) const;

  private:
    void removeFromSplit(std::uint64_t id);

    std::vector<std::uint64_t> m_tabs;
    std::optional<std::uint64_t> m_focused;
    std::vector<std::vector<std::uint64_t>> m_splits;
  };

} // namespace viewer
