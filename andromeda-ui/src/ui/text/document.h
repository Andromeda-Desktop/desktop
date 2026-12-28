#pragma once

#include "core/signal.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desk::text {
  struct Viewport {
    std::size_t first = 0;
    float scroll = 0;
    bool operator==(const Viewport&) const = default;
  };
  struct Piece;
  struct Selection {
    std::size_t anchor = 0;
    std::size_t caret = 0;
    [[nodiscard]] std::size_t start() const { return std::min(anchor, caret); }
    [[nodiscard]] std::size_t end() const { return std::max(anchor, caret); }
    bool operator==(const Selection&) const = default;
  };

  // Immutable UTF-8 text. Views keep byte positions; AT-SPI addresses Unicode characters.
  class Snapshot {
  public:
    explicit Snapshot(std::string utf8 = {});
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t lines() const;
    [[nodiscard]] std::size_t lineAt(std::size_t byte) const;
    [[nodiscard]] std::size_t lineStart(std::size_t line) const;
    [[nodiscard]] std::size_t characterAt(std::size_t byte) const;
    [[nodiscard]] std::size_t byteAt(std::size_t character) const;
    [[nodiscard]] bool boundary(std::size_t byte) const;
    [[nodiscard]] std::string read(std::size_t start = 0, std::size_t count = std::string::npos) const;
    bool operator==(const Snapshot&) const = default;

  private:
    friend class Document;
    std::shared_ptr<const Piece> m_root;
  };

  class Document {
  public:
    explicit Document(std::string utf8 = {}) : m_text(std::move(utf8)) {}
    explicit Document(Snapshot snapshot) : m_text(std::move(snapshot)) {}
    [[nodiscard]] const Snapshot& text() const { return m_text; }
    [[nodiscard]] std::uint64_t revision() const { return m_revision; }
    // Keystroke edits that continue the previous one (typing at its end, deleting beside it, within a second)
    // join its undo step; every other edit starts a new step. Join adds to the step of the last replace() whatever
    // the range, and drops that step when the text is back as before it.
    enum class Merge : std::uint8_t { None, Typing, Deleting, Join };
    bool replace(Selection range, std::string_view utf8, Selection& view, Merge merge = Merge::None);
    bool replaceMany(std::vector<Selection>& ranges, std::string_view utf8, Selection& view);
    struct Replacement {
      Selection range;
      std::string text;
    };
    // Somebody else's change to the text, at sorted, disjoint ranges. It is no undo step: the history moves over it, so
    // that undo and redo act on the user's own edits alone. A step whose edit it overlaps cannot be told apart from it
    // and goes, with all behind it; a change at many places lets older steps go as well, which bounds its cost. Text
    // touching a step's edit stays outside it; where the edit removed text, the outside text stands behind what comes
    // back. False when no range changes or a range or text is not valid.
    bool adopt(std::vector<Replacement> changes);
    // Project a second view's byte positions across exactly the last transaction (including undo).
    [[nodiscard]] Selection rebase(Selection previous) const;
    // Called after each transaction, while rebase() still speaks of it.
    [[nodiscard]] Signal<>::ScopedConnection observe(std::function<void()> changed) {
      return m_observers.connect(std::move(changed));
    }
    bool undo(Selection& view);
    bool redo(Selection& view);

  private:
    struct Change { Selection before, after; };
    struct Entry {
      Snapshot text;
      Selection view;
      std::vector<Change> changes;
    };
    struct Place {
      Selection range;
      Snapshot text;
    };
    // `places` are in the text next to history.back(); `near` names each change's range in that text, `far` in the
    // step's own. `room` is what is left to move, in places times steps.
    static void carry(std::deque<Entry>& history, std::vector<Place> places, Selection Change::*near,
                      Selection Change::*far, std::size_t& room);
    static bool carry(Entry& step, std::vector<Place>& places, Selection Change::*near, Selection Change::*far);
    // The last transaction alone, old range to new range, even when it joined an earlier undo step.
    std::vector<Change> m_last;
    Merge m_merge = Merge::None;
    bool m_joinable = false; // the last transaction is the top undo step
    std::size_t m_tail = 0;
    std::chrono::steady_clock::time_point m_stamp;
    bool restore(std::deque<Entry>& source, std::deque<Entry>& target, Selection& view);

    Snapshot m_text;
    std::deque<Entry> m_undo, m_redo;
    std::uint64_t m_revision = 0;
    Signal<> m_observers;
  };
}
