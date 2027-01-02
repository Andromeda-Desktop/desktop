#pragma once

#include "ui/controls/input.h"
#include "ui/text/document.h"

#include <limits>

namespace desk::text {
  // The bracket of `page` just before `caret` (else the one at it) and its partner, as byte offsets into `page`.
  // The partner is the first one of the same pair, counting nesting, in the page; nullopt when `caret` touches no
  // bracket or the bracket has no partner in `page`. One linear scan from the caret.
  [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> matchBracket(std::string_view page, std::size_t caret);

  // Keep the existing shaped, accessible, text-input-v3 field bounded to a window of the document.
  class DocumentInput final : public Input {
  public:
    DocumentInput(std::shared_ptr<Document> document, Selection view, bool readOnly = false);
    void reveal(Selection view, std::optional<Viewport> restore = {});
    // The caret to `byte`, its row `at` of the view's height below the top, as far as the document's ends allow.
    void revealAt(std::size_t byte, float at) {
      reveal({byte, byte});
      revealCursorAfterLayout(at);
    }
    [[nodiscard]] Viewport viewport() const { return {m_start,verticalScroll()}; }
    [[nodiscard]] std::string selectedText() const override;
    [[nodiscard]] Selection selection() const;
    [[nodiscard]] std::size_t firstByte() const { return m_start; }
    // False once the document changed outside this field: its text and offsets are old until the next reveal().
    [[nodiscard]] bool current() const;
    // From now on a change made elsewhere reaches this field at once: what it shows stays where it is on screen, and
    // its selection and a running composition move with their text.
    void follow();
    // The caret a drag over the field shows, at a document byte; nullopt, or a byte outside the loaded page, for none.
    void setDropCaret(std::optional<std::size_t> byte);
    void setReadOnly(bool readOnly) { m_readOnly = readOnly; }
    void onEdit(std::function<void()> callback) { m_changed = std::move(callback); }
    void onCommand(std::function<bool(std::uint32_t, std::uint32_t)> callback) { m_command = std::move(callback); }
    // What the user typed: one printable ASCII character (`text`), Enter, or Backspace without Ctrl/Alt/Super. A
    // field with spans also asks about Delete, a space and any committed text.
    struct EditKey {
      enum class Kind : std::uint8_t { Text, Enter, Backspace, Delete } kind = Kind::Text;
      std::string text;
    };
    // Replace `range` (document bytes, inside the loaded page) by `text` and leave the selection `after` (document bytes
    // after the replacement). The edit and the keystroke are one undo step.
    struct Replacement {
      Selection range;
      std::string text;
      Selection after;
    };
    // Called with the document and the selection before the key's own effect, outside composition. An answer replaces
    // the key's effect; nullopt (or a range outside the loaded page) leaves the key to the field.
    using EditFilter = std::function<std::optional<Replacement>(const EditKey&, const Snapshot&, Selection)>;
    void setEditFilter(EditFilter filter) { m_filter = std::move(filter); }
    // Asked with every change the field's own text takes (typed, pasted, cut, committed) before the document does:
    // an answer takes its place, in the same undo step.
    using Rewrite = std::function<std::optional<Replacement>(const Snapshot&, Selection range, std::string_view inserted)>;
    void setRewrite(Rewrite rewrite) { m_rewrite = std::move(rewrite); }
    bool history(bool redo);
    bool selectNext();
    void clearMatches() { m_matches.clear(); refreshDecorations(); }
    using Markup = std::function<std::string(std::string_view)>;
    void setMarkup(Markup decorate) { m_markup=std::move(decorate); refreshDecorations(); }
    void refreshMarkup() { refreshDecorations(); }
    // The types and concealed ranges of the loaded page, `first` being its first document byte. The same text and
    // look must answer the same pointer.
    using SpanSource = std::function<std::shared_ptr<const TextSpans>(std::string_view page, std::size_t first)>;
    void setSpans(SpanSource source) { m_spans = std::move(source); refreshDecorations(); }
    // Replaces a range of the loaded page as one undo step of the user's; the view does not move.
    bool apply(const Replacement& edit, Document::Merge merge = Document::Merge::None);
    // A user's edit that would take the document past `bytes` is refused whole, and `refused` is called.
    void setByteLimit(std::size_t bytes, std::function<void()> refused) {
      m_limit = bytes;
      m_refused = std::move(refused);
    }
    // The boxes of a document range's rows, in this field's coordinates; the range is cut to the loaded page.
    [[nodiscard]] std::vector<Underlay> rects(std::size_t first, std::size_t last) const;
    // The document bytes of the rows on screen; nullopt until laid out.
    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> visibleBytes() const {
      const auto rows = visibleRows();
      return rows && value() == m_page ? std::optional(std::pair{m_start + rows->first, m_start + rows->last})
                                       : std::nullopt;
    }
    void onViewport(std::function<void()> callback) { m_viewport=std::move(callback); }
    [[nodiscard]] std::optional<TextCursorStop> visibleAt(std::size_t byte) const {
      return byte<m_start ? std::nullopt : visibleStop(byte-m_start);
    }
    void textInputApplyEdit(const TextInputEdit& edit) override;
    // Document byte offsets of the bracket at or just before the caret and its partner, searched only in the loaded
    // page; nullopt when there is none, a partner lies outside the page, or the caret is not in the page (a window
    // scrolled away, a composing preedit).
    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> matchingBrackets() const;

  private:
    Decoration decorate(std::string_view text) override;
    std::string markup(std::string_view text) const;
    SpanSource m_spans;
    std::vector<Selection> m_matches;
    void viewportChanged() override { if (m_viewport) m_viewport(); }
    void scrolled() override;
    void doLayout(Renderer& renderer) override;
    // Has the next layout shape the next few lines that loadAround() will add on the side the view moves to.
    void prepareAhead(bool down);
    [[nodiscard]] bool missingText() const override;
    [[nodiscard]] ScrollExtent scrollExtent() const override;
    void scrollTo(float offset) override;
    [[nodiscard]] std::size_t pageEnd() const { return m_start + m_page.size(); }
    [[nodiscard]] bool wholeDocument() const;
    // Load a page around the document bytes `first`..`last` with more room on the side the view moves to. The selection
    // stays; a key or an edit returns to it when it lies outside the page.
    void loadAround(std::size_t first, std::size_t last, bool down);
    void loadPage(std::size_t start, std::size_t end, Selection view);
    void pointerSelectionStarted() override { m_anchor.reset(); m_away.reset(); m_matches.clear(); m_before={}; }
    bool extendPastPage(bool forward) override;
    void returnToSelection();
    void followChange();
    // A transaction of this field's own: it places its text and selection itself.
    template <typename Change> auto write(Change change) {
      const bool outer = std::exchange(m_writing, true);
      auto result = change();
      m_writing = outer;
      return result;
    }
    Signal<>::ScopedConnection m_follows;
    bool m_writing = false;
    std::optional<std::size_t> m_anchor;
    std::optional<Selection> m_away;
    Markup m_markup;
    std::function<void()> m_viewport;
    void changed(std::string_view value);
    bool key(std::uint32_t symbol, std::uint32_t modifiers);
    bool filtered(const EditKey& key);
    [[nodiscard]] bool fits(std::size_t removed, std::size_t added);
    std::size_t m_limit = std::numeric_limits<std::size_t>::max();
    std::function<void()> m_refused;
    EditFilter m_filter;
    Rewrite m_rewrite;
    std::shared_ptr<Document> m_document;
    std::uint64_t m_loaded = 0;
    std::size_t m_start = 0;
    std::string m_page;
    std::size_t m_top = 0; // the first byte on screen at the last scroll
    // Document bytes shaped past the page's ends, and the range the next layout shapes.
    std::size_t m_shapedFrom = 0, m_shapedTo = 0;
    std::optional<std::pair<std::size_t, std::size_t>> m_ahead;
    Selection m_before;
    bool m_readOnly;
    std::function<void()> m_changed;
    std::function<bool(std::uint32_t, std::uint32_t)> m_command;
  };
}
